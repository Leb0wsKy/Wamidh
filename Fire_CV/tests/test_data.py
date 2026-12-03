import numpy as np
import pytest
from PIL import Image

from fire_cv import data
from fire_cv.export_c import header, resolver_methods


def test_model_input_squashes_whole_frame():
    # 320x240 frame, left half red, right half blue: the squash keeps both halves.
    img = Image.new("RGB", (320, 240), (0, 0, 255))
    img.paste((255, 0, 0), (0, 0, 160, 240))
    x = data.to_model_input(img, 96)
    assert x.shape == (96, 96, 3) and x.dtype == np.uint8
    assert tuple(x[50, 10]) == (255, 0, 0)
    assert tuple(x[50, 90]) == (0, 0, 255)


def test_normalise_range():
    assert data.normalise(np.array([0, 255], dtype=np.uint8)).tolist() == pytest.approx([-1, 1])


def test_near_duplicates_grouped():
    a = Image.linear_gradient("L").convert("RGB")
    b = a.resize((100, 100))                      # same picture, resized
    c = a.rotate(90)                              # a different picture
    hashes = [data.average_hash(i) for i in (a, b, c)]
    g = data.group_near_duplicates(hashes, max_bits=4)
    assert g[0] == g[1] != g[2]


def test_split_keeps_groups_together_and_is_stratified():
    labels = [1] * 60 + [0] * 40
    groups = [i // 2 for i in range(100)]         # pairs of near-duplicates
    fractions = {"train": 0.7, "val": 0.15, "test": 0.15}
    split = data.split_groups(labels, groups, fractions, seed=1)
    for i in range(0, 100, 2):
        assert split[i] == split[i + 1]
    for cls in (0, 1):
        parts = [s for s, lab in zip(split, labels, strict=True) if lab == cls]
        assert {"train", "val", "test"} <= set(parts)
    assert split == data.split_groups(labels, groups, fractions, seed=1)


def test_header_lists_ops_and_bytes():
    h = header(bytes([1, 2, 255]), ["CONV_2D", "QUANTIZE", "CONV_2D"], 96, 0.5, "x")
    assert "0x01, 0x02, 0xff," in h
    assert "fire_model_tflite_len = 3" in h
    assert "#define FIRE_MODEL_NUM_OPS    2" in h
    assert "r.AddConv2D();" in h and "r.AddQuantize();" in h


def test_unknown_op_fails_on_pc():
    with pytest.raises(ValueError, match="TANH"):
        resolver_methods(["TANH"])
