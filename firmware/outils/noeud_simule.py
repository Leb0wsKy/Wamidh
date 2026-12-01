"""Nœud forêt simulé : envoie des messages signés à la station, comme le vrai ESP32.

Utile pour tester la station AVANT de flasher le nœud forêt.
  1. Connecte ton PC au WiFi "WAMIDH-STATION" (mot de passe défini dans secrets.h)
  2. python noeud_simule.py                    -> scénario NORMAL -> ALERT -> FIRE
     python noeud_simule.py --falsifier        -> envoie un message mal signé (doit être rejeté)
     python noeud_simule.py --url http://127.0.0.1:8080/api/telemetry   (station simulée)
  3. Définis WAMIDH_NODE_KEY avec la clé configurée dans secrets.h.

Aucune bibliothèque à installer (Python 3.8+).
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import os
import random
import time
import urllib.error
import urllib.request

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


def send(url: str, node_id: int, boot: int, seq: int, state: str, forge: bool = False) -> None:
    msg = {"node_id": node_id, "boot": boot, "seq": seq, "uptime_s": seq, "state": state,
           **reading(state), "battery_v": 3.95, "rssi": -55}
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


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("--url", default="http://192.168.4.1/api/telemetry")
    p.add_argument("--node", type=int, default=7)
    p.add_argument("--falsifier", action="store_true", help="envoie un message mal signé")
    a = p.parse_args()
    boot, seq = random.getrandbits(32), 0
    if a.falsifier:
        send(a.url, a.node, boot, seq, "FIRE", forge=True)
        return
    for state, duration, every in SCENARIO:
        end = time.time() + duration
        while time.time() < end:
            send(a.url, a.node, boot, seq, state)
            seq += 1
            time.sleep(every)
    print("Fin du scénario : le nœud se tait -> la station doit le marquer 'probablement brûlé'.")


if __name__ == "__main__":
    main()