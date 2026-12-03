// Wamidh — liaison WiFi du NŒUD FORÊT vers la station (sans MQTT, sans LoRa).
// À copier dans le dossier de ton sketch forêt, puis :  #include "wamidh_wifi.h"
//
// Utilisation :
//   setup() : wamidhBegin();
//   loop()  : wamidhLoop(lecture);   // lecture = struct WamidhReading remplie avec TES capteurs
//
// Le module décide quand envoyer : tout de suite à chaque changement d'état, puis toutes les
// 10 s (NORMAL), 3 s (ALERT), 1 s (FIRE). Chaque message est signé HMAC-SHA256 (en-tête X-Sig).
#pragma once
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include "mbedtls/md.h"
#include "mbedtls/base64.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "secrets.h"

// ======================= RÉGLAGES =======================
#ifndef WAMIDH_NODE_ID
#define WAMIDH_NODE_ID 1                       // numéro unique de ce nœud (1, 2, 3…)
#endif
static const char* WAMIDH_SSID = "WAMIDH-STATION";   // = AP_SSID de la station
static const char* WAMIDH_PASS = SECRET_AP_PASS;       // = AP_PASS de la station
static const char* WAMIDH_URL  = "http://192.168.4.1/api/telemetry";
static const char* WAMIDH_KEY  = SECRET_NODE_KEY;  // = NODE_KEY de la station
static const uint32_t WAMIDH_EVERY_NORMAL_MS = 10000;
static const uint32_t WAMIDH_EVERY_ALERT_MS  = 3000;
static const uint32_t WAMIDH_EVERY_FIRE_MS   = 1000;
// ========================================================

// Ce que ton code capteurs doit remplir (mêmes champs que contracts/telemetry.schema.json)
struct WamidhReading {
  const char* state;   // "NORMAL", "ALERT" ou "FIRE"
  float gas_ratio;     // résistance gaz actuelle / référence (fumée => < 1)
  float temp_c;
  float rh_pct;
  bool  flame;
  float fire_prob;     // 0..1
  float battery_v;
  // Avis de la caméra (fire_camera.h), seulement quand elle a été consultée :
  //   nullptr = pas consultée ; "fire" = feu vu ; "no_fire" = pas de feu vu après 3 essais
  //   alors que les capteurs insistent ; "unavailable" = caméra ou modèle en panne
  const char* camera;
  float cam_prob;      // dernière probabilité de feu donnée par la caméra (-1 = aucune)
  uint8_t cam_tries;   // nombre de photos analysées
};

static uint16_t wamidhSeq = 0;
static uint32_t wamidhBoot = 0;
static uint32_t wamidhLastSend = 0;
static String   wamidhLastState = "";
static bool     wamidhStationAcked = false;   // la station a pris l'incident en compte
static int      wamidhLastHttp = 0;

static String wamidhHmacHex(const String& msg) {
  uint8_t out[32];
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
  mbedtls_md_hmac_starts(&ctx, (const unsigned char*)WAMIDH_KEY, strlen(WAMIDH_KEY));
  mbedtls_md_hmac_update(&ctx, (const unsigned char*)msg.c_str(), msg.length());
  mbedtls_md_hmac_finish(&ctx, out);
  mbedtls_md_free(&ctx);
  char hex[33];
  for (int i = 0; i < 16; i++) sprintf(hex + 2 * i, "%02x", out[i]);
  hex[32] = 0;
  return String(hex);
}

 inline void wamidhBegin() {
  wamidhBoot = esp_random();
  Serial.println("[wamidh] 1. avant demarrage WiFi"); Serial.flush();
  delay(1000);                                  // laisse l'alimentation se stabiliser
  WiFi.persistent(false);                       // pas d'écriture en flash au démarrage
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_2dBm);             // puissance minimale : la station est à côté
  Serial.println("[wamidh] 2. WiFi demarre"); Serial.flush();
  delay(500);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WAMIDH_SSID, WAMIDH_PASS);
  Serial.printf("[wamidh] 3. connexion a %s", WAMIDH_SSID);
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) { delay(250); Serial.print("."); }
  Serial.println(WiFi.status() == WL_CONNECTED ? " OK" : " pas encore (on reessaiera)");
}

// Envoie un message tout de suite. Renvoie true si la station a répondu 200.
inline bool wamidhSend(const WamidhReading& r) {
  if (WiFi.status() != WL_CONNECTED) { wamidhSeq++; return false; }   // compté « perdu » côté station

  JsonDocument doc;
  doc["node_id"]   = WAMIDH_NODE_ID;
  doc["boot"]      = wamidhBoot;
  doc["seq"]       = wamidhSeq++;
  doc["uptime_s"]  = millis() / 1000;
  doc["state"]     = r.state;
  doc["gas_ratio"] = serialized(String(r.gas_ratio, 2));
  doc["temp_c"]    = serialized(String(r.temp_c, 1));
  doc["rh_pct"]    = serialized(String(r.rh_pct, 1));
  doc["flame"]     = r.flame;
  doc["fire_prob"] = serialized(String(r.fire_prob, 2));
  doc["battery_v"] = serialized(String(r.battery_v, 2));
  doc["rssi"]      = WiFi.RSSI();
  if (r.camera) {
    doc["camera"]    = r.camera;
    doc["cam_tries"] = r.cam_tries;
    if (r.cam_prob >= 0) doc["cam_prob"] = serialized(String(r.cam_prob, 2));
  }
  String body;
  serializeJson(doc, body);

  HTTPClient http;
  http.begin(WAMIDH_URL);
  http.setTimeout(1500);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Sig", wamidhHmacHex(body));
  int code = http.POST(body);
  wamidhLastHttp = code;
  if (code == 200) {
    JsonDocument resp;
    if (!deserializeJson(resp, http.getString())) wamidhStationAcked = resp["acked"] | false;
  }
  http.end();
  Serial.printf("[wamidh] %s seq=%u -> HTTP %d\n", r.state, (unsigned)(wamidhSeq - 1), code);
  return code == 200;
}

// Envoie une photo JPEG à la station (POST /api/image). Le serveur web de l'ESP32 station lit
// le corps comme du texte : la photo part donc en base64 dans un petit JSON
//   {"node_id":1,"boot":123,"jpeg_b64":"..."}
// signé exactement comme la télémétrie (HMAC du corps, en-tête X-Sig). Renvoie true si HTTP 200.
static const char* WAMIDH_IMAGE_URL = "http://192.168.4.1/api/image";

inline bool wamidhSendImage(const uint8_t* jpeg, size_t len) {
  if (!jpeg || !len || WiFi.status() != WL_CONNECTED) return false;
  char head[64];
  int headLen = snprintf(head, sizeof(head), "{\"node_id\":%d,\"boot\":%lu,\"jpeg_b64\":\"",
                         WAMIDH_NODE_ID, (unsigned long)wamidhBoot);
  size_t b64Len = 4 * ((len + 2) / 3);
  size_t total = headLen + b64Len + 2;                     // + "}
  uint8_t* body = (uint8_t*)heap_caps_malloc(total + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!body) body = (uint8_t*)malloc(total + 1);
  if (!body) { Serial.println("[wamidh] photo : memoire insuffisante"); return false; }
  memcpy(body, head, headLen);
  size_t olen = 0;
  mbedtls_base64_encode(body + headLen, b64Len + 1, &olen, jpeg, len);
  body[headLen + olen] = '"';
  body[headLen + olen + 1] = '}';
  total = headLen + olen + 2;
  body[total] = 0;

  uint8_t mac[32];
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
  mbedtls_md_hmac_starts(&ctx, (const unsigned char*)WAMIDH_KEY, strlen(WAMIDH_KEY));
  mbedtls_md_hmac_update(&ctx, body, total);
  mbedtls_md_hmac_finish(&ctx, mac);
  mbedtls_md_free(&ctx);
  char sig[33];
  for (int i = 0; i < 16; i++) sprintf(sig + 2 * i, "%02x", mac[i]);
  sig[32] = 0;

  HTTPClient http;
  http.begin(WAMIDH_IMAGE_URL);
  http.setTimeout(8000);                       // ~20-30 Ko de base64 à petite puissance WiFi
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Sig", sig);
  int code = http.POST(body, total);
  http.end();
  free(body);
  Serial.printf("[wamidh] photo %u octets (%u en base64) -> HTTP %d\n", (unsigned)len,
                (unsigned)olen, code);
  return code == 200;
}

// À appeler à chaque tour de loop() avec la dernière lecture : gère le rythme d'envoi.
inline void wamidhLoop(const WamidhReading& r) {
    // Station redémarrée ou changement de canal : on se reconnecte après 10 s sans WiFi
  static uint32_t horsLigneDepuis = 0;
  if (WiFi.status() != WL_CONNECTED) {
    if (horsLigneDepuis == 0) horsLigneDepuis = millis();
    if (millis() - horsLigneDepuis > 10000) {
      Serial.println("[wamidh] WiFi perdu : nouvelle connexion a la station");
      WiFi.disconnect();
      WiFi.begin(WAMIDH_SSID, WAMIDH_PASS);
      horsLigneDepuis = millis();
    }
  } else {
    horsLigneDepuis = 0;
  }
  uint32_t every = !strcmp(r.state, "FIRE")  ? WAMIDH_EVERY_FIRE_MS
                : !strcmp(r.state, "ALERT") ? WAMIDH_EVERY_ALERT_MS
                                            : WAMIDH_EVERY_NORMAL_MS;
  bool changed = wamidhLastState != r.state;
  if (changed || wamidhLastSend == 0 || millis() - wamidhLastSend >= every) {
    wamidhLastSend = millis();
    // un changement d'état est important : on réessaie jusqu'à 3 fois
    bool ok = wamidhSend(r);
    for (int i = 0; changed && !ok && i < 2; i++) { delay(200); ok = wamidhSend(r); }
    if (ok || !changed) wamidhLastState = r.state;   // si l'envoi a échoué, on retentera au tour suivant
  }
}