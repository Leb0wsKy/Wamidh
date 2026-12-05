// Wamidh — CAMÉRA + MODÈLE DE VISION du nœud forêt (ESP32-CAM AI Thinker).
// -------------------------------------------------------------------------------------------
// La caméra dort en temps normal. Quand les capteurs soupçonnent un feu, le nœud l'allume,
// prend une photo, la fait passer dans le petit réseau de neurones (fire_model.h, entraîné
// dans Fire_CV/) et obtient la probabilité qu'un feu soit visible.
//
// Bibliothèques : "tflm_esp32" (Gestionnaire de bibliothèques Arduino, eloquentarduino).
// Carte : "AI Thinker ESP32-CAM", PSRAM activée, schéma de partition "Huge APP (3MB No OTA)"
//         (le modèle occupe plusieurs centaines de Ko).
//
// Utilisation :
//   setup() : fireCamBegin();                      // réserve la mémoire, charge le modèle
//   plus tard : float p = fireCamInfer();          // allume la caméra si besoin, photo, inférence
//               fireCamSleep();                    // éteint la caméra
//   La dernière photo (JPEG) reste dans fireCamJpeg / fireCamJpegLen pour l'envoyer.
//
// ATTENTION : la caméra utilise GPIO 0 (XCLK). Tant qu'elle est allumée, le bouton IO0 ne
// peut pas être lu (mode démo).
#pragma once
#include <Arduino.h>
#include "esp_camera.h"
#include "img_converters.h"
#include "esp_heap_caps.h"
#include <tflm_esp32.h>
#include "fire_model.h"

// ======================= RÉGLAGES =======================
// fmt2rgb888() de esp32-camera écrit les pixels dans l'ordre B, G, R (c'est ce que fmt2bmp
// copie tel quel dans un BMP). Si le test couleur (fireCamColourTest) montre un objet rouge
// avec B > R, mets 0.
#define FIRE_CAM_BUFFER_IS_BGR 1
static const size_t   FIRE_CAM_ARENA_BYTES = 512 * 1024;  // mémoire de travail du modèle (PSRAM)
static const int      FIRE_CAM_WARMUP_FRAMES = 3;         // l'exposition auto se règle sur ces images
static const int      FIRE_CAM_JPEG_QUALITY = 12;         // 0 (meilleure) .. 63
static const int      FIRE_CAM_SOFT_JPEG_QUALITY = 80;    // JPEG logiciel (capteur sans JPEG) : 1 .. 100 (meilleure)
// ========================================================

// Brochage de l'ESP32-CAM AI Thinker
#define CAM_PIN_PWDN  32
#define CAM_PIN_RESET -1
#define CAM_PIN_XCLK   0
#define CAM_PIN_SIOD  26
#define CAM_PIN_SIOC  27
#define CAM_PIN_D7    35
#define CAM_PIN_D6    34
#define CAM_PIN_D5    39
#define CAM_PIN_D4    36
#define CAM_PIN_D3    21
#define CAM_PIN_D2    19
#define CAM_PIN_D1    18
#define CAM_PIN_D0     5
#define CAM_PIN_VSYNC 25
#define CAM_PIN_HREF  23
#define CAM_PIN_PCLK  22

static const int FIRE_CAM_W = 320, FIRE_CAM_H = 240;      // QVGA

static bool     fireCamReady = false;     // modèle chargé
static bool     fireCamOn = false;        // capteur d'image allumé
static bool     fireCamNoJpeg = false;    // capteur sans JPEG matériel (photo en RGB565)
static uint8_t* fireCamRgb = nullptr;     // image décodée 320x240x3 (PSRAM)
static uint8_t* fireCamArena = nullptr;
static uint8_t* fireCamJpeg = nullptr;    // copie de la dernière photo (PSRAM)
static size_t   fireCamJpegLen = 0;
static size_t   fireCamJpegCap = 0;
static uint32_t fireCamLastMs = 0;        // durée de la dernière inférence
static tflite::MicroMutableOpResolver<FIRE_MODEL_NUM_OPS> fireCamResolver;
static tflite::MicroInterpreter* fireCamInterp = nullptr;

// Alimente le capteur d'image et le configure. Renvoie false si la caméra ne répond pas.
inline bool fireCamPowerOn() {
  if (fireCamOn) return true;
  camera_config_t c = {};
  c.pin_pwdn = CAM_PIN_PWDN;   c.pin_reset = CAM_PIN_RESET; c.pin_xclk = CAM_PIN_XCLK;
  c.pin_sccb_sda = CAM_PIN_SIOD; c.pin_sccb_scl = CAM_PIN_SIOC;
  c.pin_d7 = CAM_PIN_D7; c.pin_d6 = CAM_PIN_D6; c.pin_d5 = CAM_PIN_D5; c.pin_d4 = CAM_PIN_D4;
  c.pin_d3 = CAM_PIN_D3; c.pin_d2 = CAM_PIN_D2; c.pin_d1 = CAM_PIN_D1; c.pin_d0 = CAM_PIN_D0;
  c.pin_vsync = CAM_PIN_VSYNC; c.pin_href = CAM_PIN_HREF; c.pin_pclk = CAM_PIN_PCLK;
  c.xclk_freq_hz = 20000000;
  c.ledc_timer = LEDC_TIMER_0;
  c.ledc_channel = LEDC_CHANNEL_0;
  c.pixel_format = PIXFORMAT_JPEG;          // JPEG : la même photo sert au modèle et à l'envoi
  c.frame_size = FRAMESIZE_QVGA;
  c.jpeg_quality = FIRE_CAM_JPEG_QUALITY;
  c.fb_count = 2;
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;         // toujours l'image la plus récente
  esp_err_t err = ESP_FAIL;
  if (!fireCamNoJpeg) err = esp_camera_init(&c);
  // Certaines ESP32-CAM sont livrées avec un capteur sans JPEG matériel (GC2145, GC0308,
  // OV7670...) : esp_camera_init répond alors 0x106 (ESP_ERR_NOT_SUPPORTED). On prend la
  // photo en RGB565 et le JPEG à envoyer est fabriqué par logiciel (frame2jpg).
  if (fireCamNoJpeg || err == ESP_ERR_NOT_SUPPORTED) {
    if (!fireCamNoJpeg) Serial.println("[camera] capteur sans JPEG : passage en RGB565");
    fireCamNoJpeg = true;
    c.pixel_format = PIXFORMAT_RGB565;
    c.fb_count = 1;
    err = esp_camera_init(&c);
  }
  if (err != ESP_OK) {
    Serial.printf("[camera] echec d'initialisation (0x%x) : nappe de la camera ?\n", err);
    return false;
  }
  static bool nomAffiche = false;
  sensor_t* sens = esp_camera_sensor_get();
  if (sens && !nomAffiche) {
    camera_sensor_info_t* info = esp_camera_sensor_get_info(&sens->id);
    Serial.printf("[camera] capteur detecte : %s (PID 0x%x), format %s\n",
                  info ? info->name : "inconnu", sens->id.PID,
                  fireCamNoJpeg ? "RGB565 + JPEG logiciel" : "JPEG");
    nomAffiche = true;
  }
  fireCamOn = true;
  return true;
}

// Coupe la caméra (économie d'énergie) jusqu'au prochain soupçon de feu.
inline void fireCamSleep() {
  if (!fireCamOn) return;
  esp_camera_deinit();
  pinMode(CAM_PIN_PWDN, OUTPUT);
  digitalWrite(CAM_PIN_PWDN, HIGH);         // capteur en veille
  fireCamOn = false;
}

// À appeler une fois dans setup(). Réserve la mémoire en PSRAM et prépare le modèle.
inline bool fireCamBegin() {
  pinMode(CAM_PIN_PWDN, OUTPUT);
  digitalWrite(CAM_PIN_PWDN, HIGH);         // caméra en veille au démarrage
  if (!psramFound()) {
    Serial.println("[camera] PAS de PSRAM : active 'PSRAM: Enabled' dans le menu Outils");
    return false;
  }
  fireCamRgb   = (uint8_t*)heap_caps_malloc(FIRE_CAM_W * FIRE_CAM_H * 3, MALLOC_CAP_SPIRAM);
  fireCamArena = (uint8_t*)heap_caps_aligned_alloc(16, FIRE_CAM_ARENA_BYTES, MALLOC_CAP_SPIRAM);
  if (!fireCamRgb || !fireCamArena) {
    Serial.println("[camera] memoire PSRAM insuffisante");
    return false;
  }
  const tflite::Model* model = tflite::GetModel(fire_model_tflite);
  fireModelAddOps(fireCamResolver);
  fireCamInterp = new tflite::MicroInterpreter(model, fireCamResolver, fireCamArena,
                                               FIRE_CAM_ARENA_BYTES);
  if (fireCamInterp->AllocateTensors() != kTfLiteOk) {
    Serial.println("[camera] AllocateTensors a echoue : augmente FIRE_CAM_ARENA_BYTES");
    return false;
  }
  TfLiteTensor* in = fireCamInterp->input(0);
  if (in->type != kTfLiteInt8 || in->dims->data[1] != FIRE_MODEL_INPUT_SIZE ||
      in->dims->data[2] != FIRE_MODEL_INPUT_SIZE || in->dims->data[3] != 3) {
    Serial.println("[camera] entree du modele inattendue (regenere fire_model.h)");
    return false;
  }
  Serial.printf("[camera] modele pret : %u octets, memoire de travail utilisee %u octets\n",
                fire_model_tflite_len, (unsigned)fireCamInterp->arena_used_bytes());
  fireCamReady = true;
  return true;
}

// Garde une copie de la photo pour l'envoyer à la station (le tampon de la caméra est rendu).
inline void fireCamKeepJpeg(const uint8_t* buf, size_t len) {
  if (len > fireCamJpegCap) {
    if (fireCamJpeg) heap_caps_free(fireCamJpeg);
    fireCamJpegCap = len + 4096;
    fireCamJpeg = (uint8_t*)heap_caps_malloc(fireCamJpegCap, MALLOC_CAP_SPIRAM);
    if (!fireCamJpeg) { fireCamJpegCap = fireCamJpegLen = 0; return; }
  }
  memcpy(fireCamJpeg, buf, len);
  fireCamJpegLen = len;
}

// Réduit l'image 320x240 décodée à 96x96 en faisant la moyenne de chaque bloc (comme
// PIL Image.BOX à l'entraînement), normalise vers -1..1 puis quantifie en int8 pour le modèle.
inline void fireCamFillInput(TfLiteTensor* in) {
  const int S = FIRE_MODEL_INPUT_SIZE;
  const float scale = in->params.scale;
  const int zp = in->params.zero_point;
  int8_t* dst = in->data.int8;
  for (int oy = 0; oy < S; oy++) {
    int y0 = oy * FIRE_CAM_H / S, y1 = max(y0 + 1, (oy + 1) * FIRE_CAM_H / S);
    for (int ox = 0; ox < S; ox++) {
      int x0 = ox * FIRE_CAM_W / S, x1 = max(x0 + 1, (ox + 1) * FIRE_CAM_W / S);
      uint32_t sum[3] = {0, 0, 0};
      for (int y = y0; y < y1; y++) {
        const uint8_t* p = fireCamRgb + (y * FIRE_CAM_W + x0) * 3;
        for (int x = x0; x < x1; x++, p += 3) { sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2]; }
      }
      uint32_t n = (y1 - y0) * (x1 - x0);
#if FIRE_CAM_BUFFER_IS_BGR
      const uint32_t rgb[3] = {sum[2], sum[1], sum[0]};
#else
      const uint32_t rgb[3] = {sum[0], sum[1], sum[2]};
#endif
      for (int c = 0; c < 3; c++) {
        float v = (float)rgb[c] / n / 127.5f - 1.0f;          // = data.normalise()
        int q = (int)lroundf(v / scale) + zp;
        *dst++ = (int8_t)constrain(q, -128, 127);
      }
    }
  }
}

// Prend une photo et renvoie la probabilité de feu (0..1), ou -1 si la caméra ou le modèle
// est indisponible. La photo est gardée dans fireCamJpeg même si l'inférence échoue.
inline float fireCamInfer() {
  if (!fireCamReady || !fireCamPowerOn()) return -1;
  uint32_t t0 = millis();
  for (int i = 0; i < FIRE_CAM_WARMUP_FRAMES; i++) {           // laisse l'exposition se régler
    camera_fb_t* w = esp_camera_fb_get();
    if (w) esp_camera_fb_return(w);
  }
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) { Serial.println("[camera] pas d'image"); return -1; }
  bool ok = fb->width == FIRE_CAM_W && fb->height == FIRE_CAM_H &&
            fmt2rgb888(fb->buf, fb->len, fb->format, fireCamRgb);
  if (fb->format == PIXFORMAT_JPEG) {
    fireCamKeepJpeg(fb->buf, fb->len);
  } else {                                                      // RGB565 -> JPEG par logiciel
    uint8_t* jpg = nullptr;
    size_t jpgLen = 0;
    if (frame2jpg(fb, FIRE_CAM_SOFT_JPEG_QUALITY, &jpg, &jpgLen) && jpg) {
      fireCamKeepJpeg(jpg, jpgLen);
    } else {
      Serial.println("[camera] conversion JPEG impossible (photo non envoyee)");
    }
    if (jpg) free(jpg);
  }
  esp_camera_fb_return(fb);
  if (!ok) { Serial.println("[camera] conversion de l'image impossible"); return -1; }

  uint32_t freq = getCpuFrequencyMhz();
  setCpuFrequencyMhz(240);                                      // l'inférence est 3x plus rapide
  TfLiteTensor* in = fireCamInterp->input(0);
  fireCamFillInput(in);
  TfLiteStatus st = fireCamInterp->Invoke();
  setCpuFrequencyMhz(freq);
  if (st != kTfLiteOk) { Serial.println("[camera] Invoke a echoue"); return -1; }

  TfLiteTensor* out = fireCamInterp->output(0);
  float p = (out->data.int8[0] - out->params.zero_point) * out->params.scale;
  p = constrain(p, 0.0f, 1.0f);
  fireCamLastMs = millis() - t0;
  Serial.printf("[camera] photo %u octets, p(feu) = %.2f en %lu ms\n", (unsigned)fireCamJpegLen,
                p, (unsigned long)fireCamLastMs);
  return p;
}

// Test des couleurs (mode SANS_WIFI) : montre un objet ROUGE à la caméra, R doit dominer.
inline void fireCamColourTest() {
  if (!fireCamReady || !fireCamPowerOn()) return;
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) return;
  bool ok = fmt2rgb888(fb->buf, fb->len, fb->format, fireCamRgb);
  esp_camera_fb_return(fb);
  if (!ok) return;
  uint64_t s[3] = {0, 0, 0};
  for (int i = 0; i < FIRE_CAM_W * FIRE_CAM_H; i++)
    for (int c = 0; c < 3; c++) s[c] += fireCamRgb[i * 3 + c];
  const int n = FIRE_CAM_W * FIRE_CAM_H;
#if FIRE_CAM_BUFFER_IS_BGR
  Serial.printf("[camera] moyenne R=%d G=%d B=%d\n", (int)(s[2] / n), (int)(s[1] / n), (int)(s[0] / n));
#else
  Serial.printf("[camera] moyenne R=%d G=%d B=%d\n", (int)(s[0] / n), (int)(s[1] / n), (int)(s[2] / n));
#endif
}