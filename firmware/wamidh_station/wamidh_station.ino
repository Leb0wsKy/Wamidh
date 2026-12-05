
/*
 * Wamidh — Nœud STATION (Protection civile / الحماية المدنية)
 * ---------------------------------------------------------
 * ESP32 + LED + buzzer + bouton BOOT
 *
 * Fonctionnalités :
 * - Création d'un réseau WiFi local (Access Point)
 * - Réception des données du nœud forêt via HTTP POST
 * - Vérification HMAC-SHA256
 * - Gestion des séquences des messages
 * - Gestion des incidents FIRE
 * - Surveillance des nœuds OFFLINE / LOST
 * - Interface Web de supervision
 * - Acquittement via interface Web ou bouton BOOT
 *
 * Bibliothèques :
 * WiFi, WebServer, ArduinoJson
 *
 * Carte : ESP32 Dev Module
 */

#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoJson.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include "mbedtls/md.h"
#include "page.h"
#include "secrets.h"

// ======================= RÉGLAGES =======================

// WiFi créé par la station ESP32
// Réseau créé par la station pour le nœud forêt (NE PAS changer : le nœud forêt le cherche)
const char* AP_SSID = "WAMIDH-STATION";
const char* AP_PASS = "VsQVa3ESNYc-";

// Réseau que la station REJOINT pour parler au PC (partage de connexion de l'iPhone)
const char* HOME_SSID = "TT_8A70";
const char* HOME_PASS = "ra29659492ra";

// Clé partagée avec le nœud forêt
const char* NODE_KEY = "1ec04b74c6f3e6d0529ac68545014d5a";

// Broches
const int PIN_LED_OK  = 27;        // LED 1 (verte) : allumée tant qu'il n'y a pas de feu
const int PIN_LED     = 26;        // LED 2 (rouge) : allumée tant qu'il y a un feu
const int PIN_BUZZER  = 25;
const int PIN_BTN     = 0;         // bouton BOOT de la carte
const int PIN_BTN_EXT = 33;        // bouton poussoir externe (une patte -> GPIO 33, l'autre -> GND)

bool sireneManuelle = false;       // buzzer déclenché à la main avec le bouton
#define BUZZER_PASSIF 0
// 0 = buzzer actif
// 1 = buzzer passif

// Délais de silence
const uint32_t SILENCE_NORMAL_MS = 35000;
const uint32_t SILENCE_ALERT_MS  = 12000;
const uint32_t SILENCE_FIRE_MS   = 6000;

// Paramètres de stockage
const int MAX_NODES = 4;
const int HIST      = 60;
const int JOURNAL_N = 25;

// ======================================================

enum NodeState {
  S_NORMAL = 0,
  S_ALERT,
  S_FIRE,
  S_OFFLINE,
  S_LOST
};

const char* STATE_NAMES[] = {
  "NORMAL",
  "ALERT",
  "FIRE",
  "OFFLINE",
  "LOST_PROBABLY_BURNED"
};

// ======================= STRUCTURES =====================

struct Node {
  bool used = false;
  uint16_t id = 0;
  uint32_t boot = 0;
  int32_t lastSeq = -1;

  NodeState state = S_NORMAL;

  float gas = 0;
  float temp = 0;
  float rh = 0;
  float prob = 0;
  float batt = 0;

  bool flame = false;

  uint32_t lastSeenMs = 0;
  uint32_t received = 0;
  uint32_t lost = 0;
  uint32_t rejected = 0;

  int8_t rssi = 0;

  // Avis de la caméra du nœud (vide = caméra pas consultée) et dernière photo reçue
  char camera[12] = "";
  float camProb = -1;
  uint8_t camTries = 0;
  String photoB64;            // JPEG en base64, tel que reçu (~15-30 Ko)
  uint32_t photoId = 0;       // +1 à chaque nouvelle photo
  uint32_t photoMs = 0;

  float histT[HIST];
  float histP[HIST];
  float histG[HIST];

  uint8_t histN = 0;
  uint8_t histHead = 0;
};

Node nodes[MAX_NODES];

// ======================= INCIDENT ========================

struct Incident {
  bool active = false;
  uint16_t id = 0;
  uint16_t firstNode = 0;
  uint8_t nodeCount = 0;
  uint32_t openedMs = 0;
  bool acked = false;
  uint32_t ackMs = 0;
};

Incident inc;
uint16_t nextIncidentId = 1;

// ======================= JOURNAL ========================

struct LogLine {
  uint32_t ms;
  uint8_t level;
  char text[72];
};

LogLine journal[JOURNAL_N];

int jHead = 0;
int jCount = 0;

uint32_t rejectedTotal = 0;
uint8_t beepRequests = 0;

// Serveur Web
WebServer server(80);

// ======================================================
// JOURNAL
// ======================================================

void logEvent(uint8_t level, const char* fmt, ...) {

  LogLine& l = journal[jHead];

  l.ms = millis();
  l.level = level;

  va_list ap;
  va_start(ap, fmt);
  vsnprintf(l.text, sizeof(l.text), fmt, ap);
  va_end(ap);

  Serial.printf("[%lu] %s\n",
               (unsigned long)(l.ms / 1000),
               l.text);

  jHead = (jHead + 1) % JOURNAL_N;

  if (jCount < JOURNAL_N) {
    jCount++;
  }
}

// ======================================================
// SIGNATURE HMAC-SHA256
// ======================================================

String hmacHex(const String& msg) {

  uint8_t out[32];

  mbedtls_md_context_t ctx;

  mbedtls_md_init(&ctx);

  mbedtls_md_setup(
    &ctx,
    mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
    1
  );

  mbedtls_md_hmac_starts(
    &ctx,
    (const unsigned char*)NODE_KEY,
    strlen(NODE_KEY)
  );

  mbedtls_md_hmac_update(
    &ctx,
    (const unsigned char*)msg.c_str(),
    msg.length()
  );

  mbedtls_md_hmac_finish(&ctx, out);

  mbedtls_md_free(&ctx);

  // 16 premiers octets -> 32 caractères hexadécimaux
  char hex[33];

  for (int i = 0; i < 16; i++) {
    sprintf(hex + 2 * i, "%02x", out[i]);
  }

  hex[32] = '\0';

  return String(hex);
}

bool signatureOk(const String& body, String sig) {

  sig.toLowerCase();

  String expected = hmacHex(body);

  if (sig.length() != expected.length()) {
    return false;
  }

  uint8_t diff = 0;

  for (unsigned i = 0; i < expected.length(); i++) {
    diff |= sig[i] ^ expected[i];
  }

  return diff == 0;
}

// ======================================================
// GESTION DES NŒUDS
// ======================================================

Node* findNode(uint16_t id, bool create) {

  // Recherche d'un nœud existant
  for (auto& n : nodes) {
    if (n.used && n.id == id) {
      return &n;
    }
  }

  if (!create) {
    return nullptr;
  }

  // Création d'un nouveau nœud
  for (auto& n : nodes) {

    if (!n.used) {

      n = Node();

      n.used = true;
      n.id = id;

      logEvent(0, "Nouveau noeud %u enregistre", id);

      return &n;
    }
  }

  return nullptr;
}

NodeState parseState(const char* s) {

  if (strcmp(s, "ALERT") == 0) {
    return S_ALERT;
  }

  if (strcmp(s, "FIRE") == 0) {
    return S_FIRE;
  }

  return S_NORMAL;
}

// ======================================================
// HISTORIQUE
// ======================================================

void pushHistory(Node& n) {

  n.histT[n.histHead] = n.temp;
  n.histP[n.histHead] = n.prob;
  n.histG[n.histHead] = n.gas;

  n.histHead = (n.histHead + 1) % HIST;

  if (n.histN < HIST) {
    n.histN++;
  }
}

// ======================================================
// GESTION DES INCIDENTS
// ======================================================

void onFire(Node& n) {

  if (inc.active) {

    // Un incident existe déjà
    inc.nodeCount++;

    logEvent(
      2,
      "Incident %u : le feu atteint le noeud %u",
      inc.id,
      n.id
    );

    return;
  }

  inc = Incident();

  inc.active = true;
  inc.id = nextIncidentId++;
  inc.firstNode = n.id;
  inc.nodeCount = 1;
  inc.openedMs = millis();

  logEvent(
    2,
    "FEU ! Incident %u ouvert par le noeud %u - sirene",
    inc.id,
    n.id
  );
}

void acknowledge(const char* by) {

  if (!inc.active || inc.acked) {
    return;
  }

  inc.acked = true;
  inc.ackMs = millis();

  logEvent(
    1,
    "Incident %u pris en compte (%s) apres %lu s",
    inc.id,
    by,
    (unsigned long)((inc.ackMs - inc.openedMs) / 1000)
  );
}

void closeIncident(const char* how) {

  if (!inc.active) {
    return;
  }

  logEvent(0, "Incident %u %s", inc.id, how);

  inc.active = false;
}

// ======================================================
// HTTP : RÉPONSE JSON
// ======================================================

void sendJson(int code, const String& s) {

  server.sendHeader("Cache-Control", "no-store");

  server.send(
    code,
    "application/json",
    s
  );
}

// ======================================================
// HTTP : RÉCEPTION DES TÉLÉMÉTRIES
// ======================================================

void handleTelemetry() {

  String body = server.arg("plain");
  String sig = server.header("X-Sig");

  // Vérification du corps et de la signature
  if (body.length() == 0 ||
      body.length() > 512 ||
      !signatureOk(body, sig)) {

    rejectedTotal++;

    logEvent(
      1,
      "Message rejete : signature invalide (%s)",
      server.client().remoteIP().toString().c_str()
    );

    sendJson(
      401,
      "{\"ok\":false,\"error\":\"signature\"}"
    );

    return;
  }

  // Analyse JSON
  JsonDocument doc;

  DeserializationError err = deserializeJson(doc, body);

  if (err) {

    rejectedTotal++;

    sendJson(
      400,
      "{\"ok\":false,\"error\":\"json\"}"
    );

    return;
  }

  // Identifiant du nœud
  uint16_t id = doc["node_id"] | 0;

  if (id == 0) {

    rejectedTotal++;

    sendJson(
      400,
      "{\"ok\":false,\"error\":\"node_id\"}"
    );

    return;
  }

  Node* n = findNode(id, true);

  if (!n) {

    sendJson(
      507,
      "{\"ok\":false,\"error\":\"trop de noeuds\"}"
    );

    return;
  }

  // Séquence et identifiant de démarrage
  uint32_t boot = doc["boot"] | 0;
  int32_t seq = doc["seq"] | -1;

  // Redémarrage du nœud
  if (n->boot != boot) {

    if (n->lastSeq >= 0) {
      logEvent(0, "Noeud %u a redemarre", id);
    }

    n->boot = boot;
    n->lastSeq = -1;
  }

  // Protection contre les doublons / rejeux
  if (seq <= n->lastSeq) {

    n->rejected++;

    sendJson(
      409,
      "{\"ok\":false,\"error\":\"doublon\"}"
    );

    return;
  }

  // Messages perdus
  if (n->lastSeq >= 0 &&
      seq > n->lastSeq + 1) {

    n->lost += seq - n->lastSeq - 1;
  }

  n->lastSeq = seq;
  n->received++;

  // État précédent
  NodeState was = n->state;

  // Nouvel état
  NodeState now = parseState(
    doc["state"] | "NORMAL"
  );

  // Données des capteurs
  n->gas   = doc["gas_ratio"] | 0.0f;
  n->temp  = doc["temp_c"]    | 0.0f;
  n->rh    = doc["rh_pct"]     | 0.0f;
  n->flame = doc["flame"]     | false;
  n->prob  = doc["fire_prob"]  | 0.0f;
  n->batt  = doc["battery_v"]  | 0.0f;
  n->rssi  = doc["rssi"]      | 0;

  // Avis de la caméra (absent tant que la caméra n'a pas été consultée)
  strlcpy(n->camera, doc["camera"] | "", sizeof(n->camera));
  n->camProb  = doc["cam_prob"]  | -1.0f;
  n->camTries = doc["cam_tries"] | 0;

  n->state = now;
  n->lastSeenMs = millis();

  // Mise à jour historique
  pushHistory(*n);

  // Détection de changement d'état
  if (now != was) {

    logEvent(
      now == S_FIRE ? 2 : (now == S_ALERT ? 1 : 0),
      "Noeud %u : %s -> %s",
      id,
      STATE_NAMES[was],
      STATE_NAMES[now]
    );

    if (now == S_ALERT) {
      beepRequests = 2;
    }

    if (now == S_FIRE && was != S_FIRE) {
      onFire(*n);
    }
  }

  // Réponse envoyée au nœud forêt
  JsonDocument r;

  r["ok"] = true;
  r["incident"] = inc.active ? inc.id : 0;
  r["acked"] = inc.active && inc.acked;

  String out;

  serializeJson(r, out);

  sendJson(200, out);
}

// ======================================================
// HTTP : STATUS / INTERFACE
// ======================================================

void handleStatus() {

  uint32_t nowMs = millis();

  JsonDocument doc;

  doc["uptime_s"] = nowMs / 1000;
  doc["ssid"] = AP_SSID;
  doc["clients"] = WiFi.softAPgetStationNum();
  doc["rejected_total"] = rejectedTotal;

  // Incident
  JsonObject i = doc["incident"].to<JsonObject>();

  i["active"] = inc.active;

  if (inc.active) {

    i["id"] = inc.id;
    i["first_node"] = inc.firstNode;
    i["nodes"] = inc.nodeCount;
    i["since_s"] = (nowMs - inc.openedMs) / 1000;
    i["acked"] = inc.acked;

    if (inc.acked) {
      i["ack_after_s"] =
        (inc.ackMs - inc.openedMs) / 1000;
    }
  }

  // Nœuds
  JsonArray arr = doc["nodes"].to<JsonArray>();

  for (auto& n : nodes) {

    if (!n.used) {
      continue;
    }

    JsonObject o = arr.add<JsonObject>();

    o["id"] = n.id;
    o["state"] = STATE_NAMES[n.state];
    o["age_s"] = (nowMs - n.lastSeenMs) / 1000;

    o["gas_ratio"] = serialized(String(n.gas, 2));
    o["temp_c"] = serialized(String(n.temp, 1));
    o["rh_pct"] = serialized(String(n.rh, 1));

    o["flame"] = n.flame;

    o["fire_prob"] = serialized(String(n.prob, 2));
    o["battery_v"] = serialized(String(n.batt, 2));

    o["rssi"] = n.rssi;
    o["received"] = n.received;
    o["lost"] = n.lost;
    o["rejected"] = n.rejected;

    // Caméra : avis + photo (le pont la récupère avec GET /api/photo?node=ID)
    o["camera"] = n.camera;
    if (n.camProb >= 0) o["cam_prob"] = serialized(String(n.camProb, 2));
    o["cam_tries"] = n.camTries;
    o["photo_id"] = n.photoId;
    if (n.photoId) {
      o["photo_age_s"] = (nowMs - n.photoMs) / 1000;
      o["photo_bytes"] = n.photoB64.length() * 3 / 4;
    }

    // Historique
    JsonArray ht = o["hist_t"].to<JsonArray>();
    JsonArray hp = o["hist_p"].to<JsonArray>();
    JsonArray hg = o["hist_g"].to<JsonArray>();

    for (int k = 0; k < n.histN; k++) {

      int idx =
        (n.histHead - n.histN + k + HIST) % HIST;

      ht.add(serialized(String(n.histT[idx], 1)));
      hp.add(serialized(String(n.histP[idx], 2)));
      hg.add(serialized(String(n.histG[idx], 2)));
    }
  }

  // Journal
  JsonArray j = doc["journal"].to<JsonArray>();

  for (int k = 0; k < jCount; k++) {

    const LogLine& l =
      journal[(jHead - 1 - k + JOURNAL_N) % JOURNAL_N];

    JsonObject o = j.add<JsonObject>();

    o["age_s"] = (nowMs - l.ms) / 1000;
    o["level"] = l.level;
    o["text"] = l.text;
  }

  String out;

  serializeJson(doc, out);

  sendJson(200, out);
}

// ======================================================
// ROUTES HTTP
// ======================================================

// ======================================================
// HTTP : PHOTO DU NŒUD FORÊT
// ======================================================

// POST /api/image — envoyé par le nœud forêt après un FIRE confirmé (ou forcé) par la caméra.
// Corps : {"node_id":1,"boot":...,"jpeg_b64":"..."} signé comme la télémétrie (en-tête X-Sig).
void handleImage() {

  String body = server.arg("plain");
  String sig = server.header("X-Sig");

  if (body.length() == 0 ||
      body.length() > 60000 ||
      !signatureOk(body, sig)) {

    rejectedTotal++;
    logEvent(1, "Photo rejetee : signature invalide");
    sendJson(401, "{\"ok\":false,\"error\":\"signature\"}");
    return;
  }

  JsonDocument doc;

  if (deserializeJson(doc, body)) {
    sendJson(400, "{\"ok\":false,\"error\":\"json\"}");
    return;
  }

  uint16_t id = doc["node_id"] | 0;
  uint32_t boot = doc["boot"] | 0;
  Node* n = findNode(id, false);

  // La photo doit venir du démarrage en cours du nœud (pas d'une ancienne photo rejouée)
  if (!n || n->boot != boot) {
    sendJson(409, "{\"ok\":false,\"error\":\"noeud inconnu ou redemarre\"}");
    return;
  }

  n->photoB64 = doc["jpeg_b64"].as<String>();
  n->photoId++;
  n->photoMs = millis();

  logEvent(
    n->state == S_FIRE ? 2 : 1,
    "Photo du noeud %u (%u octets), camera : %s",
    id,
    (unsigned)(n->photoB64.length() * 3 / 4),
    n->camera[0] ? n->camera : "?"
  );

  sendJson(200, "{\"ok\":true}");
}

// GET /api/photo?node=ID — la dernière photo du nœud, pour le pont vers le tableau de bord.
void handlePhoto() {

  Node* n = findNode(server.arg("node").toInt(), false);

  if (!n || n->photoId == 0) {
    sendJson(404, "{\"ok\":false,\"error\":\"pas de photo\"}");
    return;
  }

  String out;
  out.reserve(n->photoB64.length() + 64);
  out += "{\"node_id\":";
  out += n->id;
  out += ",\"photo_id\":";
  out += n->photoId;
  out += ",\"jpeg_b64\":\"";
  out += n->photoB64;
  out += "\"}";

  sendJson(200, out);
}

void handleAck() {
  acknowledge("interface web");
  handleStatus();
}

void handleClose() {
  closeIncident("cloture depuis l'interface");
  handleStatus();
}

void handleRoot() {
  server.send_P(
    200,
    "text/html; charset=utf-8",
    PAGE_HTML
  );
}

// ======================================================
// WATCHDOG
// ======================================================

void watchdog() {

  uint32_t nowMs = millis();

  for (auto& n : nodes) {

    if (!n.used) {
      continue;
    }

    uint32_t silent = nowMs - n.lastSeenMs;

    if (n.state == S_NORMAL &&
        silent > SILENCE_NORMAL_MS) {

      n.state = S_OFFLINE;

      logEvent(
        1,
        "Noeud %u silencieux : HORS LIGNE (maintenance)",
        n.id
      );
    }

    else if (n.state == S_ALERT &&
             silent > SILENCE_ALERT_MS) {

      n.state = S_OFFLINE;

      logEvent(
        1,
        "Noeud %u silencieux en ALERTE : HORS LIGNE",
        n.id
      );
    }

    else if (n.state == S_FIRE &&
             silent > SILENCE_FIRE_MS) {

      n.state = S_LOST;

      logEvent(
        2,
        "Noeud %u silencieux en FEU : probablement brule",
        n.id
      );
    }
  }
}

// ======================================================
// BUZZER
// ======================================================

void buzzer(bool on, int freq) {

#if BUZZER_PASSIF

  if (on) {
    tone(PIN_BUZZER, freq);
  } else {
    noTone(PIN_BUZZER);
  }

#else

  (void)freq;

  digitalWrite(
    PIN_BUZZER,
    on ? HIGH : LOW
  );

#endif
}

// ======================================================
// LED + BUZZER
// ======================================================

void updateOutputs() {

  uint32_t t = millis();

  bool anyAlert = false;
  bool anyDown = false;

  for (auto& n : nodes) {
    if (!n.used) continue;
    if (n.state == S_ALERT) anyAlert = true;
    if (n.state == S_OFFLINE || n.state == S_LOST) anyDown = true;
  }

  bool feu = inc.active;                        // un incident feu est ouvert
  bool feuNonAcquitte = inc.active && !inc.acked;

  // LED 2 (rouge) : allumée tant qu'il y a un feu
    // LED 2 (rouge) : allumée tant qu'il y a un feu
  bool ledFeu = feu;
  // Sirène manuelle (bouton) : la LED rouge clignote au même rythme que le buzzer
  if (!feu && sireneManuelle) ledFeu = (t / 300) % 2;
  

  // LED 1 (verte) : allumée tant qu'il n'y a pas de feu
  //   clignote lentement si un nœud est en ALERT, s'éteint brièvement si un nœud est muet
  bool ledOk = !feu;
  if (!feu && anyAlert)     ledOk = (t / 500) % 2;
  else if (!feu && anyDown) ledOk = (t % 2000) > 150;
    // Sirène manuelle : la LED verte fait l'inverse de la rouge (elles alternent)
  if (!feu && sireneManuelle) ledOk = !ledFeu;

  // Buzzer : feu pas encore pris en compte, ou sirène déclenchée à la main
  bool buz = false;
  int freq = 2000;

  if (feuNonAcquitte) {
    buz = (t / 500) % 2;
    freq = ((t / 250) % 2) ? 1400 : 2200;
  } else if (sireneManuelle) {
    buz = (t / 300) % 2;                        // rythme différent : on reconnaît la sirène manuelle
    freq = 1800;
  }

  // Bips ponctuels
  static uint32_t beepStart = 0;

  if (!buz && beepRequests > 0) {
    if (beepStart == 0) beepStart = t;
    uint32_t e = t - beepStart;
    if (e < 120) {
      buz = true;
    } else if (e >= 250) {
      beepRequests--;
      beepStart = 0;
    }
  }

  digitalWrite(PIN_LED_OK, ledOk ? HIGH : LOW);
  digitalWrite(PIN_LED, ledFeu ? HIGH : LOW);
  buzzer(buz, freq);
}

// ======================================================
// BOUTONS (BOOT + bouton poussoir externe, même rôle)
//   clic pendant que le buzzer sonne  -> le buzzer s'arrête
//                                        (feu : incident pris en compte, aussi sur le tableau de bord)
//   clic quand rien ne sonne          -> le buzzer sonne (sirène manuelle)
//   appui long 3 s                    -> clôture l'incident
// ======================================================

struct Bouton {
  int pin;
  bool last;
  uint32_t downAt;
  bool longDone;
};

Bouton boutons[] = {
  {PIN_BTN,     true, 0, false},
  {PIN_BTN_EXT, true, 0, false},
};

void clicBouton() {

  if (inc.active && !inc.acked) {
    acknowledge("bouton station");              // coupe le buzzer du feu
    sireneManuelle = false;
  } else if (sireneManuelle) {
    sireneManuelle = false;
    logEvent(0, "Sirene manuelle arretee (bouton)");
  } else {
    sireneManuelle = true;
    logEvent(1, "Sirene declenchee a la main (bouton)");
  }
}

void readButton() {

  uint32_t t = millis();

  for (auto& b : boutons) {

    bool v = digitalRead(b.pin);

    // Appui
    if (v == LOW && b.last == HIGH) {
      b.downAt = t;
      b.longDone = false;
    }

    // Appui long : clôture incident
    if (v == LOW && !b.longDone && t - b.downAt > 3000) {
      closeIncident("cloture (bouton)");
      sireneManuelle = false;
      b.longDone = true;
    }

    // Relâchement après un appui court (> 40 ms : anti-rebond)
    if (v == HIGH && b.last == LOW && !b.longDone && t - b.downAt > 40) {
      clicBouton();
    }

    b.last = v;
  }
}

// ======================================================
// SETUP
// ======================================================

void setup() {

  Serial.begin(115200);

  pinMode(PIN_LED_OK, OUTPUT);
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_BTN, INPUT_PULLUP);
  pinMode(PIN_BTN_EXT, INPUT_PULLUP);       // pas de résistance à câbler : pull-up interne

  buzzer(false, 0);

  // ----------------------------------------------------
  // CRÉATION DU WIFI ACCESS POINT
  // ----------------------------------------------------

  // 1) La station rejoint le partage de connexion de l'iPhone
  WiFi.mode(WIFI_AP_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(HOME_SSID, HOME_PASS);
  Serial.printf("\nConnexion a %s", HOME_SSID);
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) { delay(250); Serial.print("."); }
  Serial.println();

  // 2) Elle crée aussi son propre réseau pour le nœud forêt, sur le même canal que l'iPhone
  int canal = (WiFi.status() == WL_CONNECTED) ? WiFi.channel() : 6;
  bool apStarted = WiFi.softAP(AP_SSID, AP_PASS, canal, 0, 4);

  Serial.println("================================");
  Serial.println("      WAMIDH STATION READY      ");
  Serial.println("================================");
  Serial.printf("Reseau du noeud foret : %s (%s)\n", AP_SSID, apStarted ? "OK" : "ERREUR");
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("Connectee a %s, adresse pour le PC : http://%s/\n",
                  HOME_SSID, WiFi.localIP().toString().c_str());
  } else {
    Serial.printf("PAS connectee a %s : verifie le partage de connexion (Maximiser la compatibilite)\n",
                  HOME_SSID);
  }

  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  WiFi.setSleep(false);

  delay(200);

  // ----------------------------------------------------
  // CONFIGURATION SERVEUR WEB
  // ----------------------------------------------------

  const char* headers[] = {"X-Sig"};

  server.collectHeaders(headers, 1);

  server.on("/", HTTP_GET, handleRoot);

  server.on(
    "/api/telemetry",
    HTTP_POST,
    handleTelemetry
  );

  server.on(
    "/api/status",
    HTTP_GET,
    handleStatus
  );

  server.on(
    "/api/ack",
    HTTP_POST,
    handleAck
  );

  server.on(
    "/api/close",
    HTTP_POST,
    handleClose
  );

  server.on("/api/image", HTTP_POST, handleImage);   // photo du nœud forêt
  server.on("/api/photo", HTTP_GET, handlePhoto);    // photo pour le pont / tableau de bord

  server.onNotFound([]() {
    server.send(
      404,
      "text/plain",
      "introuvable"
    );
  });

  server.begin();

  logEvent(0, "Station prete : %s via %s, %s", AP_SSID, HOME_SSID,
           WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "pas connectee");

  // ----------------------------------------------------
  // TEST LED ET BUZZER AU DÉMARRAGE
  // ----------------------------------------------------

  digitalWrite(PIN_LED, HIGH);
  digitalWrite(PIN_LED, HIGH);
  buzzer(true, 2000);

  delay(150);

  buzzer(false, 0);

  delay(300);

  digitalWrite(PIN_LED_OK, LOW);
  digitalWrite(PIN_LED, LOW);
}

// ======================================================
// LOOP
// ======================================================

void loop() {

  server.handleClient();

  readButton();

  static uint32_t lastWd = 0;

  if (millis() - lastWd > 1000) {

    lastWd = millis();

    watchdog();
  }

  updateOutputs();
}
