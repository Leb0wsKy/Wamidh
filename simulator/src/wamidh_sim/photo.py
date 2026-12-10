"""Camera report of a virtual node: what the real node sends after its camera confirms a fire.

The real ESP32-CAM (firmware/wamidh_foret) checks a suspected fire with its camera and the Fire_CV
model, then its verdict and photo reach the backend through the station bridge. A virtual node
does the same when it switches to FIRE: verdict "fire" and a photo from simulator/photos/, signed
with the node's key and posted to POST /api/v1/nodes/{id}/camera.

The photo is NOT taken by the virtual node: it is a picture from the Fire_CV dataset, used so the
demo shows the same popup as the real sensor.
"""

from __future__ import annotations

import base64
import json
import logging
import urllib.error
import urllib.request
from datetime import datetime
from pathlib import Path
from typing import Any

from wamidh_contracts import sign

log = logging.getLogger("photo")
NO_PROXY = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def photos_in(directory: Path) -> list[Path]:
    return sorted(directory.glob("*.jpg")) if directory.is_dir() else []


def camera_report(
    node_id: int, key: bytes, jpeg: bytes | None, now: datetime, cam_prob: float
) -> dict[str, Any]:
    """Signed report, same fields as the bridge sends for the real node."""
    report: dict[str, Any] = {
        "node_id": node_id,
        "ts": now.strftime("%Y-%m-%dT%H:%M:%SZ"),
        "verdict": "fire",
        "cam_prob": round(max(0.0, min(1.0, cam_prob)), 2),
        "cam_tries": 1,
    }
    if jpeg is not None:
        report["jpeg_b64"] = base64.b64encode(jpeg).decode()
    report["sig"] = sign(report, key)
    return report


def post_report(backend_url: str, report: dict[str, Any]) -> bool:
    url = f"{backend_url.rstrip('/')}/api/v1/nodes/{report['node_id']}/camera"
    req = urllib.request.Request(
        url,
        data=json.dumps(report).encode(),
        method="POST",
        headers={"Content-Type": "application/json"},
    )
    try:
        with NO_PROXY.open(req, timeout=10):
            pass
    except (urllib.error.URLError, OSError) as e:
        log.error("node %s: camera report not delivered (%s)", report["node_id"], e)
        return False
    log.warning("node %s: camera confirms the fire, photo sent", report["node_id"])
    return True
