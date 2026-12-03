# Fire_CV — the camera that confirms a fire on the node

A tiny image classifier, *fire* / *no fire*, that runs **on the ESP32-CAM forest node**. Gas,
heat and the infrared flame sensor raise the suspicion. The camera then looks, and the model
decides whether a fire is really visible before the node sends its FIRE alert.

## How the node uses it

```
sensors say FIRE ──▶ node stays ALERT, camera on, photo, model
                        ├─ fire seen           ──▶ FIRE sent, camera = "fire", photo sent
                        └─ no fire seen        ──▶ new photo 5 s later if the sensors still say fire
                              └─ 3 × no fire, sensors persist ──▶ FIRE sent, camera = "no_fire",
                                                                  latest photo sent
camera or model broken ──▶ FIRE sent at once, camera = "unavailable" (never delays an alert)
```

- The camera has the final say, but it can't hide a fire that the sensors keep detecting. The
  dispatcher then sees "camera: no fire" together with the photo and decides.
- The camera sleeps the rest of the time. In `NORMAL` it costs no energy.
- Firmware: [`firmware/wamidh_foret/fire_camera.h`](../firmware/wamidh_foret/fire_camera.h)
  (camera, preprocessing, inference) and
  [`wamidh_foret.ino`](../firmware/wamidh_foret/wamidh_foret.ino) (the rule above).

## Model

| | |
|---|---|
| Architecture | MobileNetV2, width 0.35, ImageNet weights, fine-tuned (transfer learning) |
| Input | the whole 320×240 frame, box-averaged down to 96×96 RGB (the node does exactly the same) |
| Output | probability that a fire is visible; threshold 0.5 (`config.yaml`) |
| Format | TensorFlow Lite, full int8 quantization; runs with TensorFlow Lite Micro (`tflm_esp32`) |

We use transfer learning because the dataset has only about a thousand images. A network trained
from scratch on that would mostly memorise them.

## Results

Every number below is measured on the held-out test set, with the **int8 model, the one the node
runs**. Run the pipeline to regenerate them; they are in [`results/metrics.json`](results/metrics.json).

| Test set: 140 images (108 fire, 32 no fire) | int8, on the node | float, reference |
|---|---|---|
| Accuracy | **98.6%** (138 / 140) | 99.3% |
| Fire precision | 99.1% | 99.1% |
| Fire recall | 99.1% | 100% |
| Errors | 1 false alarm, 1 missed fire | 1 false alarm |
| Dark images (43) / bright images (97), int8 | 100% / 97.9% | |
| Model size | **622 KB** int8 | |

How to read these numbers:
- **Small test set:** with only 140 images, 2 errors means the true accuracy is roughly between
  95% and 99.6% (95% interval).
- **Quantization changes some scores:** int8 and float agree on almost every decision, but on one
  image the fire probability differed by 0.4–0.5 between the two, depending on the training run
  (`int8_vs_float_max_abs_prob_diff`). The test decisions were identical across two runs. This is why we measure the int8 model and not the float
  one.
- **No "dark means fire" shortcut found:** dark test images are classified as well as bright ones,
  but only 8 of them are non-fire, so this is weak evidence.
- **Web photos, not the camera:** these scores do not predict accuracy on the OV2640 camera (see
  below).

![Confusion matrix on the test set](results/fig_cv_confusion.png)

## Dataset and its limits

- **Content:** 999 PNG images in `fire_dataset/` (git-ignored, not pushed): 755 `fire_images` and
  244 `non_fire_images`, mostly photographs from the web.
- **Imbalance:** there are about three fire images for one non-fire image. Class weights
  compensate during training.
- **Near-duplicates:** the same picture resized or re-encoded is kept in a single split, so the
  test set never contains a copy of a training image.
- **Dark images:** about a quarter of the fire images are dark (night shots), against few dark
  non-fire images. A model could learn "dark = fire". Brightness augmentation counters this, and
  the metrics report dark and bright test images separately.
- **Camera gap:** web photos are not OV2640 frames. Expect lower accuracy on the real camera
  until the model is fine-tuned on pictures taken by the node itself.

## Reproduce

```powershell
cd Fire_CV
py -3.12 -m venv .venv
.venv\Scripts\python -m pip install -r requirements.txt
.venv\Scripts\python -m pytest -q                 # preprocessing, split and header tests
.venv\Scripts\python -m fire_cv.pipeline          # train, quantize, measure, export (~2 min, CPU)
```

The pipeline writes these files:

| File | Contents | In git? |
|---|---|---|
| `build/fire_model.keras`, `build/fire_model_int8.tflite` | the trained model files | no (git-ignored) |
| `results/metrics.json`, `results/fig_cv_*.png/svg` | measured results and figures | yes |
| `../firmware/wamidh_foret/fire_model.h` | the int8 model as a C array | yes |

The header also lists exactly the TensorFlow Lite operations the model needs, and the firmware
registers those and nothing more.

## Flashing (Arduino IDE)

1. **Board:** "AI Thinker ESP32-CAM". Set **PSRAM: Enabled** and **Partition Scheme: Huge APP
   (3MB No OTA/1MB SPIFFS)**; the model takes several hundred KB.
2. **Libraries:**
   - `tflm_esp32` (Library Manager), new for the camera;
   - ArduinoJson v7, DHT sensor library and Adafruit Unified Sensor, as before.
3. **Bench test without WiFi:** set `SANS_WIFI 1` in `wamidh_foret.ino`. Every 10 s the serial
   monitor shows the average R/G/B of the frame and the model's fire probability.
   - Point the camera at something **red**: R must be the highest value. If B is highest, set
     `FIRE_CAM_BUFFER_IS_BGR 0` in `fire_camera.h`.
   - `[camera] modele pret` reports the memory the model really uses.
4. **Camera and demo button:** while the camera is on, GPIO 0 drives the camera's clock, so the
   demo button (IO0) is ignored until the camera sleeps again.

## From the camera to the dashboard

```
node --(signed JSON, photo in base64)--> station: POST /api/image, keeps the latest photo per node
station --(GET /api/status, GET /api/photo)--> bridge (firmware/outils/pont_station.py)
bridge --(signed, node's registry key)--> backend: POST /api/v1/nodes/{id}/camera
dashboard: the sensor's popup shows the camera verdict and the photo; the incident log notes it
```

On a PC, `noeud_simule.py --photo feu.jpg` and `station_simulee.py` run this whole path without
hardware. We checked it end to end: the photo the dashboard serves is byte-for-byte the JPEG the
node sent.

## Next step

- **Fine-tune on real frames:** add photos taken by the node itself (real flames, smoke and the
  forest, by day and night) to close the camera gap.
