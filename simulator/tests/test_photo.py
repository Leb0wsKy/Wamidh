import base64
from datetime import UTC, datetime, timedelta

from wamidh_contracts import verify

from wamidh_sim.node import REPO, VirtualNode

CFG = {
    "intervals_s": {"NORMAL": 10, "ALERT": 5, "FIRE": 2},
    "ignite_ramp_s": 40,
    "camera": {
        "timezone": "Africa/Tunis",
        "daylight_local": ["06:30", "19:30"],
        "photos": "simulator/photos",
    },
}
T0 = datetime(2026, 10, 6, 12, 0, tzinfo=UTC)
KEY_HEX = "03" * 32


def burn(node: VirtualNode) -> None:
    node.handle("POST", "/ignite", {"ramp": ["0"]})
    for s in range(60):
        node.messages(T0 + timedelta(seconds=s))
        if node.fw.state == "FIRE":
            return
    raise AssertionError("the node never reached FIRE")


def test_fire_queues_one_signed_camera_report_with_the_photo() -> None:
    node = VirtualNode({"node_id": 3, "key_hex": KEY_HEX, "control_port": 8103}, CFG)
    burn(node)

    (report,) = node.take_camera_reports()
    assert report["node_id"] == 3 and report["verdict"] == "fire" and report["cam_tries"] == 1
    assert 0 <= report["cam_prob"] <= 1
    assert verify(report, bytes.fromhex(KEY_HEX))  # the backend accepts it
    photo = (REPO / "simulator" / "photos" / "fire.jpg").read_bytes()
    assert base64.b64decode(report["jpeg_b64"]) == photo
    assert node.take_camera_reports() == []  # sent once per fire


def test_no_report_while_calm() -> None:
    node = VirtualNode({"node_id": 3, "key_hex": KEY_HEX, "control_port": 8103}, CFG)
    for s in range(30):
        node.messages(T0 + timedelta(seconds=s))
    assert node.take_camera_reports() == []
