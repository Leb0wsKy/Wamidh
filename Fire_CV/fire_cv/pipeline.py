"""Train, quantize and export the fire confirmation model.

    cd Fire_CV
    .venv\\Scripts\\python -m fire_cv.pipeline [--config config.yaml]

Outputs:
  build/fire_model.keras, build/fire_model_int8.tflite     (git-ignored)
  results/metrics.json, results/fig_*.png                  (measured on the held-out test set)
  ../firmware/wamidh_foret/fire_model.h                    (the int8 model for the node)
"""

from __future__ import annotations

import argparse
import json
import os
import time
from pathlib import Path
from typing import Any

os.environ.setdefault("TF_CPP_MIN_LOG_LEVEL", "2")

import numpy as np
import tensorflow as tf
import yaml
from sklearn.metrics import confusion_matrix, f1_score, precision_score, recall_score, roc_auc_score

from fire_cv import data
from fire_cv.export_c import header

HERE = Path(__file__).resolve().parents[1]
STYLE = HERE.parent / "docs" / "figures" / "wamidh.mplstyle"


# ------------------------------------------------------------------ model
def build_model(cfg: dict[str, Any]) -> tuple[tf.keras.Model, tf.keras.Model]:
    m = cfg["model"]
    size = m["input_size"]
    base = tf.keras.applications.MobileNetV2(
        input_shape=(size, size, 3), alpha=m["alpha"], include_top=False, weights="imagenet"
    )
    base.trainable = False
    inp = tf.keras.Input((size, size, 3))          # already normalised to -1..1 (data.normalise)
    x = base(inp, training=False)
    x = tf.keras.layers.GlobalAveragePooling2D()(x)
    x = tf.keras.layers.Dropout(m["dropout"])(x)
    out = tf.keras.layers.Dense(1, activation="sigmoid", name="fire")(x)
    return tf.keras.Model(inp, out), base


def augmenter(a: dict[str, Any]) -> tf.keras.Sequential:
    layers: list[tf.keras.layers.Layer] = []
    if a["flip"]:
        layers.append(tf.keras.layers.RandomFlip("horizontal"))
    layers += [
        tf.keras.layers.RandomBrightness(a["brightness"], value_range=(0, 255)),
        tf.keras.layers.RandomContrast(a["contrast"]),
        tf.keras.layers.RandomZoom(a["zoom"]),
        tf.keras.layers.RandomRotation(a["rotation"]),
    ]
    return tf.keras.Sequential(layers)


def datasets(ds: data.Dataset, cfg: dict[str, Any]) -> tuple[tf.data.Dataset, tf.data.Dataset]:
    bs = cfg["train"]["batch_size"]
    aug = augmenter(cfg["train"]["augment"])
    xtr, ytr = ds.part("train")
    xva, yva = ds.part("val")

    def prep_train(x: tf.Tensor, y: tf.Tensor) -> tuple[tf.Tensor, tf.Tensor]:
        x = aug(tf.cast(x, tf.float32), training=True)          # augment in 0..255
        x = tf.clip_by_value(x, 0.0, 255.0) / 127.5 - 1.0
        return x, y

    train = (
        tf.data.Dataset.from_tensor_slices((xtr, ytr.astype("float32")))
        .shuffle(len(ytr), seed=cfg["seed"])
        .batch(bs)
        .map(prep_train, num_parallel_calls=tf.data.AUTOTUNE)
        .prefetch(tf.data.AUTOTUNE)
    )
    val = tf.data.Dataset.from_tensor_slices((data.normalise(xva), yva.astype("float32"))).batch(bs)
    return train, val


def train(ds: data.Dataset, cfg: dict[str, Any]) -> tuple[tf.keras.Model, dict[str, Any]]:
    t = cfg["train"]
    model, base = build_model(cfg)
    train_ds, val_ds = datasets(ds, cfg)
    ytr = ds.part("train")[1]
    # Balanced class weights: the dataset has about 3 fire images for 1 non-fire.
    n, pos = len(ytr), int(ytr.sum())
    class_weight = {0: n / (2 * (n - pos)), 1: n / (2 * pos)}
    stop = tf.keras.callbacks.EarlyStopping(
        monitor="val_loss", patience=t["patience"], restore_best_weights=True
    )
    metrics = [tf.keras.metrics.BinaryAccuracy(name="acc"), tf.keras.metrics.AUC(name="auc")]

    model.compile(optimizer=tf.keras.optimizers.Adam(t["head_lr"]), loss="binary_crossentropy",
                  metrics=metrics)
    h1 = model.fit(train_ds, validation_data=val_ds, epochs=t["head_epochs"],
                   class_weight=class_weight, callbacks=[stop], verbose=2)

    base.trainable = True
    for layer in base.layers[: t["finetune_from_layer"]]:
        layer.trainable = False
    for layer in base.layers:                      # keep BatchNorm statistics frozen
        if isinstance(layer, tf.keras.layers.BatchNormalization):
            layer.trainable = False
    model.compile(optimizer=tf.keras.optimizers.Adam(t["finetune_lr"]), loss="binary_crossentropy",
                  metrics=metrics)
    h2 = model.fit(train_ds, validation_data=val_ds, epochs=t["finetune_epochs"],
                   class_weight=class_weight, callbacks=[stop], verbose=2)
    history = {k: h1.history[k] + h2.history.get(k, []) for k in h1.history}
    history["head_epochs_run"] = len(h1.history["loss"])
    return model, history


# ------------------------------------------------------------------ int8 export
def quantize(model: tf.keras.Model, ds: data.Dataset, cfg: dict[str, Any]) -> bytes:
    xtr, _ = ds.part("train")
    rng = np.random.default_rng(cfg["seed"])
    idx = rng.choice(len(xtr), size=min(cfg["export"]["representative_samples"], len(xtr)),
                     replace=False)
    rep = data.normalise(xtr[idx])

    def representative():  # type: ignore[no-untyped-def]
        for x in rep:
            yield [x[None]]

    conv = tf.lite.TFLiteConverter.from_keras_model(model)
    conv.optimizations = [tf.lite.Optimize.DEFAULT]
    conv.representative_dataset = representative
    conv.target_spec.supported_ops = [tf.lite.OpsSet.TFLITE_BUILTINS_INT8]
    conv.inference_input_type = tf.int8          # the node feeds int8 pixels
    conv.inference_output_type = tf.int8
    return bytes(conv.convert())


class Int8Model:
    """Runs the exported .tflite exactly as the node will: int8 in, int8 out."""

    def __init__(self, model: bytes) -> None:
        # No XNNPACK delegate: plain builtin kernels, like TFLite Micro on the node (and the op
        # list then shows the real ops instead of one DELEGATE).
        self.it = tf.lite.Interpreter(
            model_content=model,
            experimental_op_resolver_type=tf.lite.experimental.OpResolverType.BUILTIN_WITHOUT_DEFAULT_DELEGATES,
        )
        self.it.allocate_tensors()
        self.inp = self.it.get_input_details()[0]
        self.out = self.it.get_output_details()[0]

    def ops(self) -> list[str]:
        return sorted({d["op_name"] for d in self.it._get_ops_details()})

    def predict(self, pixels: np.ndarray) -> np.ndarray:
        s_in, z_in = self.inp["quantization"]
        s_out, z_out = self.out["quantization"]
        probs = []
        for px in pixels:
            q = np.clip(np.round(data.normalise(px) / s_in) + z_in, -128, 127).astype(np.int8)
            self.it.set_tensor(self.inp["index"], q[None])
            self.it.invoke()
            probs.append((int(self.it.get_tensor(self.out["index"])[0, 0]) - z_out) * s_out)
        return np.array(probs)


# ------------------------------------------------------------------ evaluation
def scores(y: np.ndarray, p: np.ndarray, thr: float) -> dict[str, Any]:
    pred = (p >= thr).astype(int)
    tn, fp, fn, tp = confusion_matrix(y, pred, labels=[0, 1]).ravel()
    return {
        "n": int(len(y)),
        "accuracy": float((pred == y).mean()),
        "precision_fire": float(precision_score(y, pred, zero_division=0)),
        "recall_fire": float(recall_score(y, pred, zero_division=0)),
        "f1_fire": float(f1_score(y, pred, zero_division=0)),
        "roc_auc": float(roc_auc_score(y, p)) if len(set(y)) == 2 else None,
        "confusion": {"tn": int(tn), "fp": int(fp), "fn": int(fn), "tp": int(tp)},
    }


def figures(results: Path, y: np.ndarray, p: np.ndarray, thr: float,
            history: dict[str, Any]) -> None:
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    if STYLE.exists():
        plt.style.use(str(STYLE))
    cm = confusion_matrix(y, (p >= thr).astype(int), labels=[0, 1])
    fig, ax = plt.subplots(figsize=(3.6, 3.2))
    ax.imshow(cm, cmap="Reds")
    ax.grid(False)
    for (i, j), v in np.ndenumerate(cm):
        ax.text(j, i, str(v), ha="center", va="center", fontsize=12,
                color="white" if v > cm.max() / 2 else "black")
    ax.set_xticks([0, 1], ["no fire", "fire"])
    ax.set_yticks([0, 1], ["no fire", "fire"])
    ax.set_xlabel("camera says")
    ax.set_ylabel("truth")
    ax.set_title("Int8 model, test set")
    fig.tight_layout()
    for ext in ("png", "svg"):
        fig.savefig(results / f"fig_cv_confusion.{ext}", dpi=300)
    plt.close(fig)

    fig, ax = plt.subplots(figsize=(5, 3))
    ax.plot(history["loss"], label="train")
    ax.plot(history["val_loss"], label="validation")
    ax.axvline(history["head_epochs_run"] - 0.5, color="grey", ls="--", lw=1)
    ax.text(history["head_epochs_run"], ax.get_ylim()[1] * 0.95, " fine-tuning", va="top",
            fontsize=8, color="grey")
    ax.set_xlabel("epoch")
    ax.set_ylabel("loss")
    ax.legend()
    fig.tight_layout()
    for ext in ("png", "svg"):
        fig.savefig(results / f"fig_cv_training.{ext}", dpi=300)
    plt.close(fig)


# ------------------------------------------------------------------ main
def main() -> None:
    ap = argparse.ArgumentParser(description="Train and export the Fire_CV model")
    ap.add_argument("--config", type=Path, default=HERE / "config.yaml")
    args = ap.parse_args()
    cfg = yaml.safe_load(args.config.read_text(encoding="utf-8"))
    base = args.config.resolve().parent
    tf.keras.utils.set_random_seed(cfg["seed"])

    t0 = time.time()
    size = cfg["model"]["input_size"]
    ds, stats = data.load(base / cfg["data"]["root"], cfg["data"]["classes"], size,
                          cfg["data"]["split"], cfg["data"]["dup_max_bits"], cfg["seed"])
    split_counts = {}
    for s in ("train", "val", "test"):
        ys = ds.y[ds.split == s]
        split_counts[s] = {"fire": int(ys.sum()), "non_fire": int((ys == 0).sum())}
    print(f"data: {stats}  split: {split_counts}")

    model, history = train(ds, cfg)
    build = base / cfg["export"]["build"]
    results = base / cfg["export"]["results"]
    build.mkdir(exist_ok=True)
    results.mkdir(exist_ok=True)
    model.save(build / "fire_model.keras")

    tflite = quantize(model, ds, cfg)
    (build / "fire_model_int8.tflite").write_bytes(tflite)
    q = Int8Model(tflite)

    thr = cfg["export"]["threshold"]
    xte, yte = ds.part("test")
    p_float = model.predict(data.normalise(xte), verbose=0)[:, 0]
    p_int8 = q.predict(xte)
    # Dark pictures are mostly fires in this dataset (night shots): report them apart, so a
    # model that learned "dark = fire" would show up here.
    dark = ds.brightness[ds.split == "test"] < cfg.get("dark_below", 60)

    metrics = {
        "note": "Generated by Fire_CV; measured on the held-out test set. Do not edit by hand.",
        "dataset": stats | {"split": split_counts},
        "model": {
            "backbone": f"MobileNetV2 alpha={cfg['model']['alpha']}, ImageNet weights, fine-tuned",
            "input": f"{size}x{size}x3 int8",
            "tflite_bytes": len(tflite),
            "ops": q.ops(),
            "threshold": thr,
        },
        "test_int8": scores(yte, p_int8, thr),
        "test_float": scores(yte, p_float, thr),
        "test_int8_dark_images": scores(yte[dark], p_int8[dark], thr) if dark.any() else None,
        "test_int8_bright_images": scores(yte[~dark], p_int8[~dark], thr),
        "int8_vs_float_max_abs_prob_diff": float(np.abs(p_int8 - p_float).max()),
        "train_seconds": round(time.time() - t0),
    }
    (results / "metrics.json").write_text(json.dumps(metrics, indent=2), encoding="utf-8")
    figures(results, yte, p_int8, thr, history)

    s = metrics["test_int8"]
    summary = (f"Test set (n={s['n']}): accuracy {s['accuracy']:.3f}, fire precision "
               f"{s['precision_fire']:.3f}, fire recall {s['recall_fire']:.3f} "
               f"(Fire_CV/results/metrics.json).")
    out = (base / cfg["export"]["header"]).resolve()
    out.write_text(header(tflite, q.ops(), size, thr, summary), encoding="utf-8", newline="\n")
    print(json.dumps(metrics["test_int8"], indent=2))
    print(f"header -> {out} ({len(tflite)} bytes, ops {q.ops()})")


if __name__ == "__main__":
    main()
