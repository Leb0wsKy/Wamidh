"""Station simulée sur PC : même API et même interface que l'ESP32 station.

Sert à travailler l'interface (page.h) ou à tester le nœud forêt sans la station.
  python station_simulee.py            puis ouvrir http://127.0.0.1:8080/
  python noeud_simule.py --url http://127.0.0.1:8080/api/telemetry

La page HTML est lue directement dans ../wamidh_station/page.h : modifie page.h, recharge.
Définis WAMIDH_NODE_KEY avec la clé configurée dans secrets.h.
Aucune bibliothèque à installer (Python 3.8+).
"""

from __future__ import annotations

import hashlib
import hmac
import json
import os
import re
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

KEY = os.environ.get("WAMIDH_NODE_KEY", "").encode()
if not KEY:
    raise RuntimeError("Définir WAMIDH_NODE_KEY pour signer les messages simulés.")
PAGE = Path(__file__).resolve().parent.parent / "wamidh_station" / "page.h"
SILENCE = {"NORMAL": 35, "ALERT": 12, "FIRE": 6}
HIST = 60

lock = threading.Lock()
nodes: dict[int, dict] = {}
incident = {"active": False}
journal: list[dict] = []
rejected_total = 0
next_id = 1


def log(level: int, text: str) -> None:
    journal.insert(0, {"t": time.time(), "level": level, "text": text})
    del journal[25:]
    print(text)


def page() -> bytes:
    m = re.search(r'R"rawliteral\((.*)\)rawliteral"', PAGE.read_text(encoding="utf-8"), re.S)
    return m.group(1).encode() if m else b"page.h introuvable"


def watchdog() -> None:
    while True:
        time.sleep(1)
        with lock:
            for n in nodes.values():
                silent = time.time() - n["seen"]
                if n["state"] in ("NORMAL", "ALERT") and silent > SILENCE[n["state"]]:
                    n["state"] = "OFFLINE"
                    log(1, f"Noeud {n['id']} silencieux : HORS LIGNE")
                elif n["state"] == "FIRE" and silent > SILENCE["FIRE"]:
                    n["state"] = "LOST_PROBABLY_BURNED"
                    log(2, f"Noeud {n['id']} silencieux en FEU : probablement brule")


def telemetry(body: bytes, sig: str) -> tuple[int, dict]:
    global rejected_total, next_id
    expected = hmac.new(KEY, body, hashlib.sha256).hexdigest()[:32]
    if not hmac.compare_digest(expected, sig.lower()):
        rejected_total += 1
        log(1, "Message rejete : signature invalide")
        return 401, {"ok": False, "error": "signature"}
    try:
        m = json.loads(body)
    except (json.JSONDecodeError, UnicodeDecodeError):
        rejected_total += 1
        log(1, "Message rejete : JSON invalide")
        return 400, {"ok": False, "error": "json"}
    if not isinstance(m, dict):
        rejected_total += 1
        return 400, {"ok": False, "error": "json"}

    nid = m.get("node_id")
    if not isinstance(nid, int) or isinstance(nid, bool) or nid <= 0:
        rejected_total += 1
        return 400, {"ok": False, "error": "node_id"}
    boot = m.get("boot")
    seq = m.get("seq")
    if not isinstance(boot, int) or isinstance(boot, bool):
        rejected_total += 1
        return 400, {"ok": False, "error": "boot"}
    if not isinstance(seq, int) or isinstance(seq, bool) or seq < 0:
        rejected_total += 1
        return 400, {"ok": False, "error": "sequence"}

    state = m.get("state", "NORMAL")
    if state not in ("NORMAL", "ALERT", "FIRE"):
        rejected_total += 1
        return 400, {"ok": False, "error": "state"}
    required_numbers = ("gas_ratio", "temp_c", "rh_pct", "fire_prob", "battery_v")
    if any(not isinstance(m.get(k), (int, float)) or isinstance(m.get(k), bool)
           for k in required_numbers):
        rejected_total += 1
        return 400, {"ok": False, "error": "telemetry"}
    if not isinstance(m.get("flame"), bool):
        rejected_total += 1
        return 400, {"ok": False, "error": "telemetry"}

    n = nodes.setdefault(nid, {"id": nid, "boot": None, "last_seq": -1, "state": "NORMAL",
                               "received": 0, "lost": 0, "rejected": 0, "hist": []})
    if n["boot"] != boot:
        n["boot"], n["last_seq"] = boot, -1
    if seq <= n["last_seq"]:
        n["rejected"] += 1
        return 409, {"ok": False, "error": "doublon"}
    if n["last_seq"] >= 0:
        n["lost"] += seq - n["last_seq"] - 1
    n["last_seq"] = seq
    n["received"] += 1
    was = n["state"]
    n.update({k: m[k] for k in ("gas_ratio", "temp_c", "rh_pct", "flame", "fire_prob",
                                "battery_v", "state")})
    n["rssi"] = m.get("rssi", 0)
    n["camera"] = m.get("camera") or ""        # avis de la caméra du nœud (vide = pas consultée)
    n["cam_prob"] = m.get("cam_prob")
    n["cam_tries"] = m.get("cam_tries", 0)
    n["seen"] = time.time()
    n["hist"] = (n["hist"] + [(m["temp_c"], m["fire_prob"], m["gas_ratio"])])[-HIST:]
    if n["state"] != was:
        log(2 if n["state"] == "FIRE" else 1 if n["state"] == "ALERT" else 0,
            f"Noeud {nid} : {was} -> {n['state']}")
        if n["state"] == "FIRE":
            if incident["active"]:
                incident["nodes"] += 1
                log(2, f"Incident {incident['id']} : le feu atteint le noeud {nid}")
            else:
                incident.update(active=True, id=next_id, first_node=nid, nodes=1,
                                opened=time.time(), acked=False)
                next_id += 1
                log(2, f"FEU ! Incident {incident['id']} ouvert par le noeud {nid} - sirene")
    return 200, {"ok": True, "incident": incident.get("id", 0) if incident["active"] else 0,
                 "acked": incident["active"] and incident["acked"]}


def image(body: bytes, sig: str) -> tuple[int, dict]:
    """POST /api/image : photo du nœud, {"node_id","boot","jpeg_b64"} signé comme la télémétrie."""
    global rejected_total
    expected = hmac.new(KEY, body, hashlib.sha256).hexdigest()[:32]
    if not body or len(body) > 60000 or not hmac.compare_digest(expected, sig.lower()):
        rejected_total += 1
        log(1, "Photo rejetee : signature invalide")
        return 401, {"ok": False, "error": "signature"}
    try:
        m = json.loads(body)
    except (json.JSONDecodeError, UnicodeDecodeError):
        return 400, {"ok": False, "error": "json"}
    n = nodes.get(m.get("node_id"))
    if n is None or n["boot"] != m.get("boot"):
        return 409, {"ok": False, "error": "noeud inconnu ou redemarre"}
    n["photo_b64"] = m.get("jpeg_b64", "")
    n["photo_id"] = n.get("photo_id", 0) + 1
    n["photo_t"] = time.time()
    log(2, f"Photo du noeud {n['id']} ({len(n['photo_b64']) * 3 // 4} octets), "
           f"camera : {n.get('camera') or '?'}")
    return 200, {"ok": True}


def status() -> dict:
    now = time.time()
    i = {"active": incident["active"]}
    if incident["active"]:
        i.update(id=incident["id"], first_node=incident["first_node"], nodes=incident["nodes"],
                 since_s=int(now - incident["opened"]), acked=incident["acked"])
        if incident["acked"]:
            i["ack_after_s"] = int(incident["ack_at"] - incident["opened"])
    return {
        "uptime_s": int(now - START), "ssid": "WAMIDH-STATION (simulée)", "clients": 1,
        "rejected_total": rejected_total, "incident": i,
        "nodes": [{
            "id": n["id"], "state": n["state"], "age_s": int(now - n["seen"]),
            **{k: n[k] for k in ("gas_ratio", "temp_c", "rh_pct", "flame", "fire_prob",
                                 "battery_v", "rssi", "received", "lost", "rejected")},
            "hist_t": [h[0] for h in n["hist"]], "hist_p": [h[1] for h in n["hist"]],
            "hist_g": [h[2] for h in n["hist"]],
            "camera": n.get("camera", ""), "cam_tries": n.get("cam_tries", 0),
            **({"cam_prob": n["cam_prob"]} if n.get("cam_prob") is not None else {}),
            "photo_id": n.get("photo_id", 0),
            **({"photo_age_s": int(now - n["photo_t"]),
                "photo_bytes": len(n["photo_b64"]) * 3 // 4} if n.get("photo_id") else {}),
        } for n in nodes.values()],
        "journal": [{"age_s": int(now - j["t"]), "level": j["level"], "text": j["text"]}
                    for j in journal],
    }


class Handler(BaseHTTPRequestHandler):
    def reply(self, code: int, data: bytes, ctype: str = "application/json") -> None:
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self) -> None:  # noqa: N802
        if self.path == "/":
            self.reply(200, page(), "text/html; charset=utf-8")
        elif self.path == "/api/status":
            with lock:
                self.reply(200, json.dumps(status()).encode())
        elif self.path.startswith("/api/photo"):
            q = parse_qs(urlparse(self.path).query)
            with lock:
                n = nodes.get(int(q.get("node", ["0"])[0] or 0))
                if not n or not n.get("photo_id"):
                    self.reply(404, b'{"ok":false,"error":"pas de photo"}')
                    return
                out = {"node_id": n["id"], "photo_id": n["photo_id"], "jpeg_b64": n["photo_b64"]}
            self.reply(200, json.dumps(out).encode())
        else:
            self.reply(404, b"introuvable", "text/plain")

    def do_POST(self) -> None:  # noqa: N802
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        with lock:
            if self.path == "/api/telemetry":
                code, out = telemetry(body, self.headers.get("X-Sig", ""))
                self.reply(code, json.dumps(out).encode())
                return
            if self.path == "/api/image":
                code, out = image(body, self.headers.get("X-Sig", ""))
                self.reply(code, json.dumps(out).encode())
                return
            if self.path == "/api/ack" and incident["active"] and not incident["acked"]:
                incident.update(acked=True, ack_at=time.time())
                log(1, f"Incident {incident['id']} pris en compte (interface web)")
            elif self.path == "/api/close" and incident["active"]:
                incident["active"] = False
                log(0, f"Incident {incident['id']} cloture")
            self.reply(200, json.dumps(status()).encode())

    def log_message(self, *_: object) -> None:
        pass


START = time.time()
if __name__ == "__main__":
    threading.Thread(target=watchdog, daemon=True).start()
    log(0, "Station simulee prete : http://127.0.0.1:8080/")
    ThreadingHTTPServer(("0.0.0.0", 8080), Handler).serve_forever()
