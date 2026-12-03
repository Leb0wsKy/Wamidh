"""Load the dataset, preprocess it exactly like the node does, and split it without leakage."""

from __future__ import annotations

import random
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image


def to_model_input(img: Image.Image, size: int) -> np.ndarray:
    """Whole picture squashed to size x size RGB uint8, box-averaged (what the node computes)."""
    return np.asarray(img.convert("RGB").resize((size, size), Image.BOX), dtype=np.uint8)


def normalise(pixels: np.ndarray) -> np.ndarray:
    """uint8 0..255 -> float32 -1..1, the MobileNetV2 input range (the node does the same)."""
    return pixels.astype(np.float32) / 127.5 - 1.0


def average_hash(img: Image.Image) -> int:
    """64-bit average hash: 8x8 grey thumbnail, one bit per pixel above the mean."""
    g = np.asarray(img.convert("L").resize((8, 8), Image.BOX), dtype=np.float32)
    bits = (g > g.mean()).flatten()
    return int("".join("1" if b else "0" for b in bits), 2)


def group_near_duplicates(hashes: list[int], max_bits: int) -> list[int]:
    """Group id per image; images whose hashes differ by <= max_bits share a group (union-find)."""
    parent = list(range(len(hashes)))

    def find(i: int) -> int:
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    for i in range(len(hashes)):
        for j in range(i + 1, len(hashes)):
            if bin(hashes[i] ^ hashes[j]).count("1") <= max_bits:
                parent[find(j)] = find(i)
    return [find(i) for i in range(len(hashes))]


def split_groups(
    labels: list[int], groups: list[int], fractions: dict[str, float], seed: int
) -> list[str]:
    """Assign each image to train/val/test, whole groups at a time, stratified by class.

    A group takes the label of its first image (near-duplicates share their class in practice).
    """
    group_label: dict[int, int] = {}
    for lab, g in zip(labels, groups, strict=True):
        group_label.setdefault(g, lab)
    rng = random.Random(seed)
    names = list(fractions)
    assignment: dict[int, str] = {}
    for cls in sorted(set(group_label.values())):
        gs = sorted(g for g, lab in group_label.items() if lab == cls)
        rng.shuffle(gs)
        n = len(gs)
        cut, start = 0.0, 0
        for k, name in enumerate(names):
            cut += fractions[name]
            end = n if k == len(names) - 1 else round(cut * n)
            for g in gs[start:end]:
                assignment[g] = name
            start = end
    return [assignment[g] for g in groups]


@dataclass
class Dataset:
    x: np.ndarray            # (N, size, size, 3) uint8
    y: np.ndarray            # (N,) int, 1 = fire
    split: np.ndarray        # (N,) "train" / "val" / "test"
    brightness: np.ndarray   # (N,) mean grey level 0..255 of the model input
    paths: list[str]

    def part(self, name: str) -> tuple[np.ndarray, np.ndarray]:
        m = self.split == name
        return self.x[m], self.y[m]


def load(root: Path, classes: dict[str, int], size: int, fractions: dict[str, float],
         dup_max_bits: int, seed: int) -> tuple[Dataset, dict[str, int]]:
    xs, ys, hashes, paths = [], [], [], []
    for folder, label in classes.items():
        for f in sorted((root / folder).iterdir()):
            if f.suffix.lower() not in {".png", ".jpg", ".jpeg", ".bmp", ".webp"}:
                continue
            with Image.open(f) as img:
                img.load()
                xs.append(to_model_input(img, size))
                hashes.append(average_hash(img))
            ys.append(label)
            paths.append(str(f.relative_to(root)))
    groups = group_near_duplicates(hashes, dup_max_bits)
    split = split_groups(ys, groups, fractions, seed)
    x = np.stack(xs)
    stats = {
        "images": len(ys),
        "fire": int(sum(ys)),
        "non_fire": len(ys) - int(sum(ys)),
        "near_duplicate_groups_merged": len(ys) - len(set(groups)),
    }
    ds = Dataset(
        x=x,
        y=np.array(ys),
        split=np.array(split),
        brightness=x.mean(axis=(1, 2, 3)),
        paths=paths,
    )
    return ds, stats
