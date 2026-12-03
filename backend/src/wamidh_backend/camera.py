"""Latest camera verdict and photo of each node (prototype: firmware/wamidh_foret + Fire_CV).

The forest node checks a suspected fire with its camera and a small vision model, then sends its
verdict and the photo to the station; the station bridge (firmware/outils/pont_station.py)
forwards both here, signed with the node's registry key. Only the latest photo of each node is
kept: in memory, and as files in `directory` when one is given so a restart keeps them.
"""

from __future__ import annotations

import base64
import binascii
import json
from pathlib import Path
from typing import Any, Literal

from pydantic import BaseModel, Field

MAX_PHOTO_BYTES = 200_000
JPEG_MAGIC = b"\xff\xd8"


class CameraReport(BaseModel):
    """Body of POST /api/v1/nodes/{id}/camera (signed like telemetry: field `sig`)."""

    node_id: int
    ts: str
    verdict: Literal["fire", "no_fire", "unavailable"]
    cam_prob: float | None = Field(default=None, ge=0, le=1)
    cam_tries: int | None = Field(default=None, ge=0)
    jpeg_b64: str | None = None
    sig: str


def decode_jpeg(b64: str) -> bytes:
    """Base64 -> JPEG bytes; ValueError if it is not a JPEG of acceptable size."""
    try:
        data = base64.b64decode(b64, validate=True)
    except (binascii.Error, ValueError) as e:
        raise ValueError("jpeg_b64 is not valid base64") from e
    if len(data) > MAX_PHOTO_BYTES:
        raise ValueError(f"photo larger than {MAX_PHOTO_BYTES} bytes")
    if not data.startswith(JPEG_MAGIC):
        raise ValueError("photo is not a JPEG")
    return data


class PhotoStore:
    def __init__(self, directory: Path | None = None) -> None:
        self.directory = directory
        self._jpeg: dict[int, bytes] = {}
        self._meta: dict[int, dict[str, Any]] = {}
        if directory is not None:
            directory.mkdir(parents=True, exist_ok=True)
            for meta_file in directory.glob("node_*.json"):
                node_id = int(meta_file.stem.removeprefix("node_"))
                self._meta[node_id] = json.loads(meta_file.read_text(encoding="utf-8"))
                jpg = meta_file.with_suffix(".jpg")
                if jpg.exists():
                    self._jpeg[node_id] = jpg.read_bytes()

    def save(self, node_id: int, meta: dict[str, Any], jpeg: bytes | None) -> None:
        """Store the verdict; a report without photo keeps the previous photo."""
        if jpeg is not None:
            self._jpeg[node_id] = jpeg
        meta = {**meta, "has_photo": node_id in self._jpeg}
        self._meta[node_id] = meta
        if self.directory is not None:
            if jpeg is not None:
                (self.directory / f"node_{node_id}.jpg").write_bytes(jpeg)
            (self.directory / f"node_{node_id}.json").write_text(json.dumps(meta), encoding="utf-8")

    def meta(self, node_id: int) -> dict[str, Any] | None:
        return self._meta.get(node_id)

    def all_meta(self) -> dict[int, dict[str, Any]]:
        return dict(self._meta)

    def jpeg(self, node_id: int) -> bytes | None:
        return self._jpeg.get(node_id)
