"""Pont station ESP32 -> backend Wamidh (le rôle de la « passerelle » du rapport).

    .venv\\Scripts\\python firmware\\outils\\pont_station.py
    .venv\\Scripts\\python firmware\\outils\\pont_station.py --station http://192.168.4.1 --map 1=1

Ce que fait le pont, chaque seconde :
  1. lit l'état de la station ESP32 (GET /api/status, en WiFi) ;
  2. pour chaque nouveau message d'un nœud forêt, construit le message de télémétrie du contrat
     Wamidh (contracts/telemetry.schema.json), le SIGNE avec la clé du nœud du registre
     (config/dev/registry.json) et le publie sur le broker local du backend, exactement comme
     une passerelle de terrain (contracts/mqtt_topics.md) ;
  3. transmet l'avis de la caméra du nœud (camera = fire / no_fire / unavailable) et sa dernière
     photo au backend (POST /api/v1/nodes/{id}/camera), signés avec la même clé : le tableau de
     bord affiche la photo dans la fiche du capteur ;
  4. synchronise la prise en compte dans les deux sens :
       - « Prendre en compte » sur le tableau de bord  -> le buzzer de la station s'arrête ;
       - bouton de la station / interface ESP32        -> l'incident est acquitté sur le tableau de bord ;
       - incident clôturé sur le tableau de bord        -> l'incident de la station est clôturé.

Entre les deux ESP32, la liaison reste du WiFi/HTTP. Le MQTT ne sert qu'à l'intérieur du PC,
entre ce pont et le backend, comme dans l'architecture d'origine du repo.

À lancer avec le Python du repo (.venv) : il utilise wamidh_contracts et paho-mqtt, déjà installés.
"""

from __future__ import annotations

import argparse
import json
import time
import urllib.error
import urllib.request
from datetime import UTC, datetime
from pathlib import Path
from typing import Any

import paho.mqtt.client as mqtt
from wamidh_contracts import node_topic, sign

REPO = Path(__file__).resolve().parents[2]
NO_PROXY = urllib.request.build_opener(urllib.request.ProxyHandler({}))
REPORTED = {"NORMAL", "ALERT", "FIRE"}          # états qu'un nœud envoie (pas OFFLINE / LOST)
OPEN_NOT_ACKED = {"NEW", "STATION_NOTIFIED"}
FINISHED = {"CLOSED", "FALSE_ALARM"}


def http(method: str, url: str, timeout: float = 8) -> Any:
    req = urllib.request.Request(url, method=method, data=b"" if method == "POST" else None)
    with NO_PROXY.open(req, timeout=timeout) as r:
        body = r.read()
    return json.loads(body) if body else None


def post_json(url: str, body: dict[str, Any], timeout: float = 15) -> Any:
    req = urllib.request.Request(url, method="POST", data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json"})
    with NO_PROXY.open(req, timeout=timeout) as r:
        data = r.read()
    return json.loads(data) if data else None


def iso_now() -> str:
    return datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")


class Pont:
    def __init__(self, station: str, backend: str, mapping: dict[int, int], keys: dict[int, bytes],
                 client: mqtt.Client) -> None:
        self.station, self.backend, self.mapping, self.keys, self.mq = station, backend, mapping, keys, client
        self.last_received: dict[int, int] = {}
        self.offset: dict[int, int] = {}
        self.seq: dict[int, int] = {}
        self.prev_status: dict[int, str] = {}
        self.station_ok = self.backend_ok = None
        self.cam_seen: dict[int, tuple[Any, ...]] = {}     # avis caméra vu sur la station
        self.cam_since: dict[int, float] = {}
        self.cam_sent: dict[int, tuple[Any, ...]] = {}     # dernier avis transmis au backend
        self.photo_sent: dict[int, tuple[Any, ...]] = {}   # dernière photo transmise

    # ------------------------------------------------------------ télémétrie
    def forward(self, n: dict[str, Any]) -> None:
        phys = int(n["id"])
        wid = self.mapping.get(phys)
        if wid is None:
            return                                   # nœud non relié à un capteur du registre
        received = int(n["received"])
        if self.last_received.get(phys) == received or n["state"] not in REPORTED:
            return                                   # rien de nouveau, ou nœud muet
        if phys not in self.offset:                  # nouveau départ : seq suit l'horloge
            self.offset[phys] = int(time.time()) % 60000 - received
        elif received < self.last_received[phys]:    # la station a redémarré : on continue la suite
            self.offset[phys] = self.seq[phys] + 1 - received
        self.last_received[phys] = received
        seq = (received + self.offset[phys]) % 65536
        self.seq[phys] = seq

        msg = {
            "node_id": wid,
            "seq": seq,
            "ts": iso_now(),
            "state": n["state"],
            "gas_ratio": max(0.0, min(4.0, float(n["gas_ratio"]))),
            "temp_c": max(-40.0, min(125.0, float(n["temp_c"]))),
            "rh_pct": max(0.0, min(100.0, float(n["rh_pct"]))),
            "flame": bool(n["flame"]),
            "fire_prob": max(0.0, min(1.0, float(n["fire_prob"]))),
            "battery_v": max(0.0, min(5.0, float(n["battery_v"]))),
        }
        msg["sig"] = sign(msg, self.keys[wid])
        self.mq.publish(node_topic(wid, "telemetry"), json.dumps(msg), qos=1)
        print(f"[pont] noeud {phys} -> capteur Wamidh {wid} : {msg['state']:6} "
              f"T={msg['temp_c']} RH={msg['rh_pct']} gaz={msg['gas_ratio']} "
              f"flamme={int(msg['flame'])} p={msg['fire_prob']}")

    # ------------------------------------------------------------ caméra
    CAMERA_DELAY_S = 2.0    # laisse le backend traiter le FIRE (MQTT) avant l'avis de la caméra

    def camera(self, n: dict[str, Any]) -> None:
        """Avis de la caméra + dernière photo -> backend, une fois par changement."""
        phys = int(n["id"])
        wid = self.mapping.get(phys)
        verdict = n.get("camera") or ""
        if wid is None or verdict not in {"fire", "no_fire", "unavailable"}:
            return
        photo = (n.get("photo_id", 0), n.get("photo_bytes"))
        key = (verdict, n.get("cam_tries"), n.get("cam_prob"), photo)
        if self.cam_sent.get(phys) == key:
            return
        if self.cam_seen.get(phys) != key:            # nouveau : on attend un peu
            self.cam_seen[phys] = key
            self.cam_since[phys] = time.time()
        if time.time() - self.cam_since[phys] < self.CAMERA_DELAY_S:
            return

        report: dict[str, Any] = {"node_id": wid, "ts": iso_now(), "verdict": verdict}
        if n.get("cam_prob") is not None:
            report["cam_prob"] = max(0.0, min(1.0, float(n["cam_prob"])))
        if n.get("cam_tries") is not None:
            report["cam_tries"] = int(n["cam_tries"])
        if photo[0] and self.photo_sent.get(phys) != photo:
            got = http("GET", f"{self.station}/api/photo?node={phys}", timeout=15)
            report["jpeg_b64"] = got["jpeg_b64"]
        report["sig"] = sign(report, self.keys[wid])
        post_json(f"{self.backend}/api/v1/nodes/{wid}/camera", report)
        self.cam_sent[phys] = key
        if "jpeg_b64" in report:
            self.photo_sent[phys] = photo
        print(f"[pont] camera du noeud {phys} -> capteur Wamidh {wid} : {verdict}"
              + (f" p={report['cam_prob']:.2f}" if "cam_prob" in report else "")
              + (" + photo" if "jpeg_b64" in report else ""))

    # ------------------------------------------------------------ prise en compte / clôture
    def sync_incidents(self, st: dict[str, Any]) -> None:
        mine = set(self.mapping.values())
        incidents = http("GET", f"{self.backend}/api/v1/incidents")
        ours = [i for i in incidents if mine & set(i["node_ids"])]
        if not ours:
            return
        latest = max(ours, key=lambda i: i["id"])
        cur = latest["status"]
        prev = self.prev_status.get(latest["id"])        # statut vu au tour précédent
        self.prev_status[latest["id"]] = cur
        s_inc = st["incident"]
        if prev is None:
            return  # premier regard sur cet incident : on n'agit que sur un CHANGEMENT de statut

        # station acquittée -> tableau de bord
        if s_inc["active"] and s_inc.get("acked") and cur in OPEN_NOT_ACKED:
            http("POST", f"{self.backend}/api/v1/incidents/{latest['id']}/ack")
            print(f"[pont] station acquittee -> incident {latest['id']} acquitte sur le tableau de bord")
        # tableau de bord vient d'acquitter -> station (coupe le buzzer)
        elif (prev in OPEN_NOT_ACKED and cur not in OPEN_NOT_ACKED
              and s_inc["active"] and not s_inc.get("acked")):
            http("POST", f"{self.station}/api/ack")
            print(f"[pont] incident {latest['id']} acquitte sur le tableau de bord -> buzzer coupe")
        # tableau de bord vient de clôturer -> station
        if prev not in FINISHED and cur in FINISHED and s_inc["active"]:
            http("POST", f"{self.station}/api/close")
            print(f"[pont] incident {latest['id']} clos sur le tableau de bord -> station cloturee")

    # ------------------------------------------------------------ diagnostic
    def diagnostic(self) -> None:
        """Toutes les 15 s : le backend reçoit-il vraiment nos messages ? Dit où ça bloque."""
        if not self.seq:
            return
        try:
            health = http("GET", f"{self.backend}/api/v1/health")
            nodes = {n["id"]: n for n in http("GET", f"{self.backend}/api/v1/nodes")}
        except (urllib.error.URLError, OSError, ValueError) as e:
            print(f"[diag] backend injoignable : {e}")
            return
        if not health.get("mqtt_connected"):
            print("[diag] PROBLEME : le backend n'est PAS connecte au broker MQTT "
                  "(mqtt_connected=false). Il ne recoit rien. Redemarre le backend proprement "
                  "(voir les instructions), Docker 'mqtt-1' doit etre vert.")
            return
        for wid in sorted(set(self.mapping.values())):
            n = nodes.get(wid)
            if n is None:
                print(f"[diag] le capteur {wid} n'existe pas dans le backend")
                continue
            link = n.get("link", {})
            if link.get("rejected", 0) > 0 and link.get("received", 0) == 0:
                print(f"[diag] PROBLEME : le backend REJETTE les messages du capteur {wid} "
                      f"({link['rejected']} rejetes) : la cle de config/dev/registry.json ne "
                      "correspond pas a celle chargee par le backend -> redemarre le backend.")
            elif link.get("received", 0) == 0:
                print(f"[diag] PROBLEME : le backend ne recoit RIEN du capteur {wid} alors que le pont "
                      "publie. Le pont et le backend ne parlent pas au meme broker MQTT "
                      "(un autre programme utilise-t-il le port 1883 ?).")
            else:
                print(f"[diag] OK : capteur {wid} etat {n['state']} dans le backend "
                      f"({link['received']} recus, {link.get('rejected', 0)} rejetes)")

    # ------------------------------------------------------------ boucle
    def tick(self) -> None:
        try:
            st = http("GET", f"{self.station}/api/status")
            if self.station_ok is not True:
                print(f"[pont] station joignable ({self.station})")
            self.station_ok = True
        except (urllib.error.URLError, OSError, ValueError) as e:
            if self.station_ok is not False:
                print(f"[pont] station injoignable ({self.station}) : {e}. Le PC est-il sur le WiFi de la station ?")
            self.station_ok = False
            return
        for n in st["nodes"]:
            self.forward(n)
        try:
            for n in st["nodes"]:
                self.camera(n)
            self.sync_incidents(st)
            if self.backend_ok is not True:
                print(f"[pont] backend joignable ({self.backend})")
            self.backend_ok = True
        except (urllib.error.URLError, OSError, ValueError) as e:
            if self.backend_ok is not False:
                print(f"[pont] backend injoignable ({self.backend}) : {e}. Lance start.bat d'abord.")
            self.backend_ok = False


def parse_map(items: list[str]) -> dict[int, int]:
    out = {}
    for it in items:
        a, b = it.split("=")
        out[int(a)] = int(b)
    return out


def main() -> None:
    p = argparse.ArgumentParser(description="Pont station ESP32 -> backend Wamidh")
    p.add_argument("--station", default="http://192.168.4.1", help="adresse de la station ESP32")
    p.add_argument("--backend", default="http://127.0.0.1:8000")
    p.add_argument("--mqtt-host", default="127.0.0.1")
    p.add_argument("--mqtt-port", type=int, default=1883)
    p.add_argument("--registry", type=Path, default=REPO / "config" / "dev" / "registry.json")
    p.add_argument("--map", nargs="*", default=["1=1"],
                   help="noeud_physique=capteur_wamidh, ex. 1=1 2=7 (le capteur 1 est le site le plus à risque)")
    p.add_argument("--period", type=float, default=1.0)
    a = p.parse_args()

    mapping = parse_map(a.map)
    registry = json.loads(a.registry.read_text(encoding="utf-8"))
    keys = {int(n["node_id"]): bytes.fromhex(n["key_hex"]) for n in registry["nodes"]}
    for phys, wid in mapping.items():
        if wid not in keys:
            raise SystemExit(f"le capteur {wid} n'est pas dans {a.registry} (lance start.bat une fois)")
        site = next(n for n in registry["nodes"] if int(n["node_id"]) == wid)
        print(f"[pont] noeud physique {phys} -> capteur Wamidh {wid} "
              f"(lat {site['lat']:.5f}, lon {site['lon']:.5f})")

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="wamidh-pont-station")
    client.connect(a.mqtt_host, a.mqtt_port)
    client.loop_start()
    print(f"[pont] broker MQTT local {a.mqtt_host}:{a.mqtt_port} OK. Ctrl+C pour arreter.")

    pont = Pont(a.station.rstrip("/"), a.backend.rstrip("/"), mapping, keys, client)
    last_diag = time.time()
    try:
        while True:
            pont.tick()
            if time.time() - last_diag > 15:
                last_diag = time.time()
                pont.diagnostic()
            time.sleep(a.period)
    except KeyboardInterrupt:
        pass
    finally:
        client.loop_stop()
        client.disconnect()


if __name__ == "__main__":
    main()