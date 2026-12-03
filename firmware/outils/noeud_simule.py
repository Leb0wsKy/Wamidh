"""Nœud forêt simulé : envoie des messages signés à la station, comme le vrai ESP32.

Utile pour tester la station AVANT de flasher le nœud forêt.
  1. Connecte ton PC au WiFi "WAMIDH-STATION" (mot de passe défini dans secrets.h)
  2. python noeud_simule.py                    -> scénario NORMAL -> ALERT -> FIRE
     python noeud_simule.py --falsifier        -> envoie un message mal signé (doit être rejeté)
     python noeud_simule.py --url http://127.0.0.1:8080/api/telemetry   (station simulée)
     python noeud_simule.py --photo feu.jpg     -> en FIRE : avis caméra "fire" + envoi de la photo
     python noeud_simule.py --photo feu.jpg --camera no_fire   (la caméra ne voit pas de feu)
  3. Définis WAMIDH_NODE_KEY avec la clé configurée dans secrets.h.

Aucune bibliothèque à installer (Python 3.8+).
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import hmac
import json
import os
import random
import time
import urllib.error
import urllib.request
from pathlib import Path

KEY = os.environ.get("WAMIDH_NODE_KEY", "").encode()
if not KEY:
    raise RuntimeError("Définir WAMIDH_NODE_KEY avec la clé configurée dans secrets.h.")

# Ignore le proxy de Windows : sinon la requête vers 192.168.4.1 part vers le proxy et expire.
NO_PROXY = urllib.request.build_opener(urllib.request.ProxyHandler({}))

SCENARIO = [  # (état, durée en s, période d'envoi en s)
    ("NORMAL", 20, 10),
    ("ALERT", 12, 3),
    ("FIRE", 25, 1),
]


def sign(body: bytes) -> str:
    return hmac.new(KEY, body, hashlib.sha256).hexdigest()[:32]  # 16 octets en hexa


def reading(state: str) -> dict:
    t = time.time()
    if state == "NORMAL":
        return dict(gas_ratio=1.0, temp_c=24.0, rh_pct=55.0, flame=False, fire_prob=0.05)
    if state == "ALERT":
        return dict(gas_ratio=0.70, temp_c=33.0, rh_pct=35.0, flame=False, fire_prob=0.55)
    return dict(gas_ratio=0.35, temp_c=round(50 + (t % 6), 1), rh_pct=18.0, flame=True, fire_prob=0.93)


def send(url: str, node_id: int, boot: int, seq: int, state: str, forge: bool = False,
         camera: str | None = None) -> None:
    msg = {"node_id": node_id, "boot": boot, "seq": seq, "uptime_s": seq, "state": state,
           **reading(state), "battery_v": 3.95, "rssi": -55}
    if camera:   # mêmes champs que le vrai nœud (firmware/wamidh_foret/wamidh_wifi.h)
        msg.update(camera=camera, cam_prob=0.96 if camera == "fire" else 0.08,
                   cam_tries=1 if camera == "fire" else 3)
    body = json.dumps(msg, separators=(",", ":")).encode()
    sig = "0" * 32 if forge else sign(body)
    req = urllib.request.Request(url, data=body, method="POST",
                                 headers={"Content-Type": "application/json", "X-Sig": sig})
    try:
        with NO_PROXY.open(req, timeout=3) as r:
            print(f"{state:6} seq={seq:<4} -> {r.status} {r.read().decode()}")
    except urllib.error.HTTPError as e:
        print(f"{state:6} seq={seq:<4} -> {e.code} {e.read().decode()}")
    except OSError as e:
        print(f"{state:6} seq={seq:<4} -> station injoignable ({e})")


def send_photo(url: str, node_id: int, boot: int, path: Path) -> None:
    """Comme wamidhSendImage() : JSON {"node_id","boot","jpeg_b64"} signé, POST /api/image."""
    jpeg = path.read_bytes()
    body = json.dumps({"node_id": node_id, "boot": boot,
                       "jpeg_b64": base64.b64encode(jpeg).decode()}, separators=(",", ":")).encode()
    req = urllib.request.Request(url.replace("/api/telemetry", "/api/image"), data=body,
                                 method="POST",
                                 headers={"Content-Type": "application/json", "X-Sig": sign(body)})
    try:
        with NO_PROXY.open(req, timeout=8) as r:
            print(f"photo {len(jpeg)} octets -> {r.status}")
    except urllib.error.HTTPError as e:
        print(f"photo -> {e.code} {e.read().decode()}")
    except OSError as e:
        print(f"photo -> station injoignable ({e})")


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("--url", default="http://192.168.4.1/api/telemetry")
    p.add_argument("--node", type=int, default=7)
    p.add_argument("--falsifier", action="store_true", help="envoie un message mal signé")
    p.add_argument("--photo", type=Path, help="JPEG envoyé comme photo de la caméra en FIRE")
    p.add_argument("--camera", choices=["fire", "no_fire", "unavailable"], default="fire",
                   help="avis de la caméra joint aux messages FIRE (avec --photo)")
    a = p.parse_args()
    boot, seq = random.getrandbits(32), 0
    if a.falsifier:
        send(a.url, a.node, boot, seq, "FIRE", forge=True)
        return
    for state, duration, every in SCENARIO:
        end = time.time() + duration
        photo_sent = False
        while time.time() < end:
            cam = a.camera if a.photo and state == "FIRE" else None
            send(a.url, a.node, boot, seq, state, camera=cam)
            seq += 1
            if cam and not photo_sent:          # la photo suit le premier message FIRE
                send_photo(a.url, a.node, boot, a.photo)
                photo_sent = True
            time.sleep(every)
    print("Fin du scénario : le nœud se tait -> la station doit le marquer 'probablement brûlé'.")


if __name__ == "__main__":
    main()