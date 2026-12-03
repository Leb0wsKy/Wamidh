"""Camera verdict + photo of the prototype node (POST /nodes/{id}/camera, GET /nodes/{id}/photo)."""

import base64
from typing import Any

from test_api import T0, client
from test_core import KEYS, telemetry
from wamidh_contracts import node_topic, sign

from wamidh_backend.camera import PhotoStore

JPEG = b"\xff\xd8\xff\xe0" + b"\x00" * 100 + b"\xff\xd9"


def report(key: bytes = KEYS[1], **fields: Any) -> dict[str, Any]:
    body: dict[str, Any] = {
        "node_id": 1,
        "ts": "2026-07-20T14:00:05Z",
        "verdict": "fire",
        "cam_prob": 0.97,
        "cam_tries": 1,
        "jpeg_b64": base64.b64encode(JPEG).decode(),
    }
    body.update(fields)
    body = {k: v for k, v in body.items() if v is not None}
    body["sig"] = sign(body, key)
    return body


def test_signed_report_is_stored_and_photo_served(tmp_path) -> None:  # type: ignore[no-untyped-def]
    c, _ = client(tmp_path)
    r = c.post("/api/v1/nodes/1/camera", json=report())
    assert r.status_code == 200, r.text

    cam = c.get("/api/v1/nodes").json()[0]["camera"]
    assert cam["verdict"] == "fire" and cam["cam_prob"] == 0.97 and cam["has_photo"] is True
    photo = c.get("/api/v1/nodes/1/photo")
    assert photo.status_code == 200
    assert photo.headers["content-type"] == "image/jpeg" and photo.content == JPEG


def test_forged_or_unknown_reports_are_refused(tmp_path) -> None:  # type: ignore[no-untyped-def]
    c, _ = client(tmp_path)
    assert c.post("/api/v1/nodes/1/camera", json=report(key=KEYS[2])).status_code == 401
    tampered = report()
    tampered["verdict"] = "no_fire"
    assert c.post("/api/v1/nodes/1/camera", json=tampered).status_code == 401
    assert c.post("/api/v1/nodes/9/camera", json=report()).status_code == 404
    assert c.get("/api/v1/nodes").json()[0]["camera"] is None
    assert c.get("/api/v1/nodes/1/photo").status_code == 404


def test_not_a_jpeg_is_refused(tmp_path) -> None:  # type: ignore[no-untyped-def]
    c, _ = client(tmp_path)
    bad = report(jpeg_b64=base64.b64encode(b"GIF89a....").decode())
    assert c.post("/api/v1/nodes/1/camera", json=bad).status_code == 422


def test_no_fire_verdict_goes_to_the_incident_log(tmp_path) -> None:  # type: ignore[no-untyped-def]
    c, core = client(tmp_path)
    core.handle(node_topic(1, "telemetry"), telemetry(1, 0, "FIRE"), T0)
    (inc,) = c.get("/api/v1/incidents").json()

    r = c.post("/api/v1/nodes/1/camera", json=report(verdict="no_fire", cam_prob=0.12, cam_tries=3))
    assert r.status_code == 200

    events = c.get("/api/v1/incidents").json()[0]["events"]
    cam = [e for e in events if e["type"] == "camera"]
    assert (
        inc["id"]
        and cam
        and cam[-1]["payload"]
        == {
            "node_id": 1,
            "verdict": "no_fire",
            "cam_prob": 0.12,
        }
    )


def test_same_verdict_with_its_photo_is_logged_once(tmp_path) -> None:  # type: ignore[no-untyped-def]
    c, core = client(tmp_path)
    core.handle(node_topic(1, "telemetry"), telemetry(1, 0, "FIRE"), T0)
    assert c.post("/api/v1/nodes/1/camera", json=report(jpeg_b64=None)).status_code == 200
    assert c.post("/api/v1/nodes/1/camera", json=report()).status_code == 200

    events = c.get("/api/v1/incidents").json()[0]["events"]
    assert len([e for e in events if e["type"] == "camera"]) == 1
    assert c.get("/api/v1/nodes").json()[0]["camera"]["has_photo"] is True


def test_report_without_photo_keeps_the_last_photo(tmp_path) -> None:  # type: ignore[no-untyped-def]
    store = PhotoStore(tmp_path / "photos")
    store.save(1, {"verdict": "fire"}, JPEG)
    store.save(1, {"verdict": "unavailable"}, None)
    assert store.jpeg(1) == JPEG and store.meta(1) == {"verdict": "unavailable", "has_photo": True}

    reloaded = PhotoStore(tmp_path / "photos")  # survives a backend restart
    assert reloaded.jpeg(1) == JPEG and reloaded.meta(1)["verdict"] == "unavailable"
