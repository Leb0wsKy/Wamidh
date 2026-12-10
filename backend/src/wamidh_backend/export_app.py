"""Precompute what the Android app needs to run without the laptop (web/app-data/).

python -m wamidh_backend.export_app [--config backend/config/dev.yaml] [--node 1]

The Android app talks to the station ESP32 only. It still shows the full dashboard: the 200
sensors, and for a fire at the real sensor (node 1, wired to the station) the crew routes, the
spread forecast and the resident alert proposal. Those need this backend's Python engines (road
router, spread ensemble, PostGIS zone search), so they are computed here, once, with the real
backend, for a fire at that node, and bundled into the APK:

- nodes, gateways, risk map, stations, crews, alert zones, cell towers: as the API serves them;
- the road route from each crew's station to the node's access point;
- the alert proposal (zones and people within the concern radius);
- spread forecasts at increasing fire durations: the app shows the one matching the time since
  the fire was detected, shifted to that fire's real timestamps.

The real backend runs in memory: no MQTT (no siren command can leave), a throwaway SQLite store
for incidents, and the PostgreSQL store only for reading alert zones (start it first:
`docker compose up -d db`). Wind: OpenWeatherMap now if a key is set, else the configured default.
"""

from __future__ import annotations

import argparse
import json
import os
import tempfile
from datetime import UTC, datetime, timedelta
from pathlib import Path
from typing import Any

import yaml
from fastapi.testclient import TestClient
from wamidh_contracts import node_topic, sign

from wamidh_backend.__main__ import REPO, build_spread, load_roads
from wamidh_backend.app import create_app
from wamidh_backend.core import Core, NodeInfo, iso
from wamidh_backend.db import check_reachable, database_url
from wamidh_backend.store import Store

OUT = REPO / "web" / "app-data"
# Real seconds after detection at which a forecast is saved. With the demo time scale (x60),
# 1 real minute = 60 fire minutes: these cover the first two fire hours, as on the laptop.
FORECAST_OFFSETS_S = [0, 10, 20, 30, 45, 60, 75, 90, 105, 120]


def fire_telemetry(node: NodeInfo, seq: int, ts: datetime) -> bytes:
    """A signed FIRE reading, as the station bridge publishes it for the real node."""
    body = {
        "node_id": node.node_id,
        "seq": seq,
        "ts": iso(ts),
        "state": "FIRE",
        "gas_ratio": 0.3,
        "temp_c": 55.0,
        "rh_pct": 20.0,
        "flame": True,
        "fire_prob": 0.95,
        "battery_v": 3.9,
    }
    return json.dumps({**body, "sig": sign(body, node.key)}).encode()


def write(name: str, data: Any) -> int:
    path = OUT / name
    text = json.dumps(data, ensure_ascii=False, separators=(",", ":"))
    path.write_text(text, encoding="utf-8")
    return len(text.encode())


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    p.add_argument("--config", type=Path, default=REPO / "backend" / "config" / "dev.yaml")
    p.add_argument("--node", type=int, default=1, help="the real sensor (wired to the station)")
    a = p.parse_args()
    cfg = yaml.safe_load(a.config.read_text(encoding="utf-8"))

    registry = json.loads((REPO / cfg["registry"]).read_text(encoding="utf-8"))["nodes"]
    nodes = [
        NodeInfo(
            n["node_id"],
            bytes.fromhex(n["key_hex"]),
            n["lon"],
            n["lat"],
            n.get("risk_percentile"),
            n.get("gateway_id"),
            n.get("access"),
        )
        for n in registry
    ]
    real = next(n for n in nodes if n.node_id == a.node)

    url = database_url(cfg, REPO, os.environ)
    check_reachable(url)
    zones = Store(url)  # read only: alert zones and towers (PostGIS)
    inc_cfg = cfg["incidents"]
    core = Core(
        nodes,
        silent_after_s=cfg["silent_after_s"],
        siren=lambda *_: None,
        join_radius_km=inc_cfg["join_radius_km"],
        join_window=timedelta(minutes=inc_cfg["join_window_min"]),
    )
    stations = cfg.get("stations", [])
    router = load_roads(
        cfg, [(n.lon, n.lat) for n in nodes] + [(s["lon"], s["lat"]) for s in stations]
    )
    weather, spread = build_spread(cfg, nodes, zones)
    if spread is None:
        raise SystemExit("the spread engine is not configured (spread: in the config)")

    # ignore_cleanup_errors: SQLite keeps the throwaway file open on Windows until exit.
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        app = create_app(
            core=core,
            store=Store(f"sqlite:///{Path(tmp) / 'export.db'}"),
            placement_dir=REPO / cfg["placement_dir"],
            mqtt=None,
            crews=cfg.get("crews", []),
            stations=stations,
            coverage_radius_m=cfg.get("coverage_radius_m", 500),
            router=router,
            zones_store=zones,
            weather=weather,
            spread=spread,
        )
        api = TestClient(app)  # no `with`: the background loops (watchdog, refresh) stay off

        def get(path: str) -> Any:
            r = api.get(f"/api/v1{path}")
            r.raise_for_status()
            return r.json()

        OUT.mkdir(parents=True, exist_ok=True)
        sizes: dict[str, int] = {}
        # Static layers, before the fire: every sensor as installed.
        for name, path in [
            ("nodes.json", "/nodes"),
            ("gateways.json", "/gateways"),
            ("risk.json", "/risk-map"),
            ("stations.json", "/stations"),
            ("crews.json", "/crews"),
            ("zones.json", "/zones"),
            ("towers.json", "/towers"),
        ]:
            sizes[name] = write(name, get(path))

        # A fire at the real sensor: same path as the station bridge's FIRE message.
        t0 = datetime.now(UTC).replace(microsecond=0)
        core.handle(node_topic(real.node_id, "telemetry"), fire_telemetry(real, 1, t0), t0)
        inc = core.list_incidents()[0]
        core.acknowledge(inc.id, t0)  # routes and alerts follow the acknowledgement

        routes = {}
        for crew in cfg.get("crews", []):
            r = api.get(f"/api/v1/incidents/{inc.id}/route", params={"crew_id": crew["id"]})
            if r.status_code == 200:
                routes[str(crew["id"])] = r.json()
        sizes["routes.json"] = write("routes.json", routes)
        sizes["alert_proposal.json"] = write(
            "alert_proposal.json", get(f"/incidents/{inc.id}/alert-proposal")
        )

        # The other sensors stay NORMAL in the app: they inform the forecast as calm sensors,
        # as the simulated ones do on the laptop.
        states = {n.node_id: "NORMAL" for n in nodes} | {real.node_id: "FIRE"}
        forecasts: list[dict[str, Any]] = []
        for offset in FORECAST_OFFSETS_S:
            fc = spread.forecast(inc, states, t0 + timedelta(seconds=offset))
            if fc is None:
                raise SystemExit(f"spread forecast failed at +{offset} s (see the log)")
            forecasts.append({"offset_s": offset, "forecast": fc})
        sizes["forecasts.json"] = write("forecasts.json", forecasts)

        meta = {
            "exported_at": iso(datetime.now(UTC)),
            "node_id": real.node_id,
            "t0": iso(t0),
            "incident_id": inc.id,
            "time_scale": spread.time_scale,
            "silent_after_s": cfg["silent_after_s"],
            "coverage_radius_m": cfg.get("coverage_radius_m", 500),
            "forecast_offsets_s": FORECAST_OFFSETS_S,
            "wind": forecasts[0]["forecast"]["wind_reading"],
            "note": (
                "Computed on the laptop by the real backend for a fire at this node; the app "
                "replays them with the live fire's timestamps."
            ),
        }
        sizes["meta.json"] = write("meta.json", meta)

    total = sum(sizes.values())
    for name, size in sizes.items():
        print(f"{name:22s} {size / 1024:8.1f} KB")
    print(f"{'total':22s} {total / 1024:8.1f} KB -> {OUT}")


if __name__ == "__main__":
    main()
