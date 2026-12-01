/*
 * Wamidh — NŒUD FORÊT (ESP32-CAM AI Thinker) — capteurs : MQ (Flying Fish), DHT11, flamme IR
 * -------------------------------------------------------------------------------------------
 * Câblage :
 *   DHT11        : DATA -> GPIO 13   VCC -> 3V3   GND -> GND
 *   Flamme IR    : DO   -> GPIO 14   VCC -> 3V3   GND -> GND   (seuil : potentiomètre bleu)
 *   MQ (gaz)     : DO   -> GPIO 15   VCC -> 5V    GND -> GND   (seuil : potentiomètre)
 *                  Le MQ chauffe en permanence (~150 mA) : idéalement sur une alimentation 5 V à part,
 *                  avec les GND reliés. Ne PAS l'alimenter sur 3V3.
 *   On n'utilise que les sorties DO (numériques) : l'analogique (AO) ne marche pas avec le WiFi
 *   sur l'ESP32-CAM (broches ADC2).
 *
 * Bibliothèques : ArduinoJson (v7) + "DHT sensor library" (Adafruit) + "Adafruit Unified Sensor".
 *
 * Modes :
 *   MODE_DEMO 1 : valeurs simulées, bouton IO0 = NORMAL -> ALERT -> FIRE (test de la liaison)
 *   MODE_DEMO 0 : vrais capteurs
 *   SANS_WIFI 1 : lit et affiche les capteurs dans le moniteur SANS démarrer le WiFi (pour régler)
 */
#define WAMIDH_NODE_ID 1          // un numéro différent par nœud forêt (jamais 0)
#include "wamidh_wifi.h"
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#define MODE_DEMO 0               // 1 = valeurs simulées ; 0 = vrais capteurs
#define DEMO_AUTO 0               // 1 = en démo, change d'état tout seul toutes les 20 s
#define SANS_WIFI 0               // 1 = test des capteurs dans le moniteur, sans WiFi

// --- Broches ---
const int PIN_BTN     = 0;        // bouton IO0 (carte ESP32-CAM-MB)
const int PIN_LED_ACK = 33;       // LED rouge de l'ESP32-CAM, allumée à LOW = station a acquitté
const int PIN_DHT     = 13;
const int PIN_FLAME   = 14;
const int PIN_GAS     = 15;

// --- Logique des sorties DO (la plupart des modules mettent DO à LOW quand ils détectent) ---
const int FLAME_ACTIF = LOW;      // mets HIGH si "flamme=1" s'affiche sans flamme
const int GAS_ACTIF   = LOW;      // mets HIGH si "gaz=1" s'affiche à l'air propre
const uint32_t MQ_PRECHAUFFE_MS = 60000;  // le MQ doit chauffer ~1 à 3 min avant d'être fiable
const uint32_t MAINTIEN_FEU_MS    = 30000;  // FIRE gardé 30 s après la dernière détection
const uint32_t MAINTIEN_ALERTE_MS = 20000;  // ALERT gardé 20 s
const float BATTERIE_FIXE = 3.95; // pas de mesure de batterie possible sur l'ESP32-CAM avec le WiFi

#if !MODE_DEMO
#include <DHT.h>
DHT dht(PIN_DHT, DHT11);
#endif

WamidhReading lecture;
int etatDemo = 0;
bool gazDetecte = false;

// ------------------------------------------------------------ CAPTEURS
void lireCapteurs() {
  lecture.battery_v = BATTERIE_FIXE;
#if MODE_DEMO
  float t = millis() / 1000.0;
  if (etatDemo == 0) { lecture.gas_ratio = 1.00; lecture.temp_c = 24 + 0.3 * sin(t / 11); lecture.rh_pct = 55; lecture.flame = false; }
  if (etatDemo == 1) { lecture.gas_ratio = 0.70; lecture.temp_c = 33; lecture.rh_pct = 35; lecture.flame = false; }
  if (etatDemo == 2) { lecture.gas_ratio = 0.35; lecture.temp_c = 52; lecture.rh_pct = 18; lecture.flame = true; }
#else
  lecture.flame = digitalRead(PIN_FLAME) == FLAME_ACTIF;
  bool prechauffe = millis() < MQ_PRECHAUFFE_MS;
  gazDetecte = !prechauffe && digitalRead(PIN_GAS) == GAS_ACTIF;
  // Le MQ en sortie DO dit seulement "gaz / pas gaz" : on l'affiche comme un ratio 1.00 (air propre)
  // ou 0.50 (fumée détectée) pour garder le même format que le reste de Wamidh.
  lecture.gas_ratio = gazDetecte ? 0.50 : 1.00;

  // Le DHT11 rate parfois une lecture quand le WiFi travaille : on garde la dernière bonne valeur
  // et on ne signale un problème que s'il échoue plusieurs fois de suite.
  static int echecsDht = 0;
  float h = dht.readHumidity();
  float t = dht.readTemperature();
  if (!isnan(h) && !isnan(t)) { lecture.temp_c = t; lecture.rh_pct = h; echecsDht = 0; }
  else if (++echecsDht == 5) Serial.println("[capteur] DHT11 : 5 lectures ratees de suite (verifie DATA sur GPIO 13)");
#endif
}

// ------------------------------------------------------------ DÉCISION
void decider() {
#if MODE_DEMO
  const float probs[] = {0.05, 0.55, 0.93};
  const char* etats[] = {"NORMAL", "ALERT", "FIRE"};
  lecture.fire_prob = probs[etatDemo];
  lecture.state = etats[etatDemo];
#else
  float p = 0.05;
  if (gazDetecte)               p += 0.50;   // fumée / gaz
  if (lecture.temp_c > 40)      p += 0.20;   // chaleur
  if (lecture.rh_pct < 25)      p += 0.10;   // air très sec
  if (lecture.flame)            p = max(p, 0.95f);
  p = min(p, 1.0f);

  // Maintien : une flamme vacille, le capteur clignote 0/1. Sans maintien, le nœud passerait
  // FIRE -> NORMAL -> FIRE toutes les secondes. On garde FIRE 30 s après la dernière détection,
  // et ALERT 20 s : le nœud ne redescend que si plus rien n'est détecté pendant ce temps.
  static uint32_t dernierFeu = 0, derniereAlerte = 0;
  uint32_t now = millis();
  if (p >= 0.80) dernierFeu = now;
  else if (p >= 0.40) derniereAlerte = now;

  if (dernierFeu && now - dernierFeu < MAINTIEN_FEU_MS) {
    lecture.state = "FIRE";
    p = max(p, 0.80f);
  } else if (derniereAlerte && now - derniereAlerte < MAINTIEN_ALERTE_MS) {
    lecture.state = "ALERT";
    p = max(p, 0.40f);
  } else {
    lecture.state = "NORMAL";
  }
  lecture.fire_prob = p;
#endif
}

// ------------------------------------------------------------ BOUTON / DÉMO AUTO
void boutonDemo() {
#if DEMO_AUTO
  int e = (millis() / 20000) % 3;
  if (e != etatDemo) { etatDemo = e; Serial.printf("[demo] etat -> %d\n", etatDemo); }
#else
  static bool last = HIGH;
  static uint32_t t0 = 0;
  bool b = digitalRead(PIN_BTN);
  if (b == LOW && last == HIGH && millis() - t0 > 250) {
    t0 = millis();
    etatDemo = (etatDemo + 1) % 3;
    Serial.printf("[demo] etat -> %d\n", etatDemo);
  }
  last = b;
#endif
}

// ------------------------------------------------------------ SETUP / LOOP
void setup() {
  pinMode(4, OUTPUT);  digitalWrite(4, LOW);     // LED flash éteinte
  pinMode(32, OUTPUT); digitalWrite(32, HIGH);   // caméra en veille
  setCpuFrequencyMhz(80);                        // moins de courant
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);     // tolère les petites chutes de tension (prototype)
  Serial.begin(115200);
  delay(300);
  Serial.println("\n[wamidh] noeud foret ESP32-CAM (MQ + DHT11 + flamme IR)");
  pinMode(PIN_BTN, INPUT_PULLUP);
  pinMode(PIN_LED_ACK, OUTPUT);
  digitalWrite(PIN_LED_ACK, HIGH);               // LED éteinte (logique inversée)

#if !MODE_DEMO
  pinMode(PIN_FLAME, INPUT);
  pinMode(PIN_GAS, INPUT);
  dht.begin();
  lecture.temp_c = 0; lecture.rh_pct = 0; lecture.gas_ratio = 1.0;
  Serial.printf("[capteur] prechauffage du MQ pendant %lu s : le gaz est ignore jusque-la\n",
                (unsigned long)(MQ_PRECHAUFFE_MS / 1000));
#endif

#if !SANS_WIFI
  wamidhBegin();
#else
  Serial.println("[wamidh] SANS_WIFI = 1 : test des capteurs uniquement");
#endif
}

void loop() {
#if MODE_DEMO
  boutonDemo();
  const uint32_t PERIODE_LECTURE = 500;
#else
  const uint32_t PERIODE_LECTURE = 2500;         // le DHT11 ne supporte pas plus d'une lecture / 2 s
#endif
  static uint32_t lastRead = 0;
  if (lastRead == 0 || millis() - lastRead >= PERIODE_LECTURE) {
    lastRead = millis();
    lireCapteurs();
    decider();
#if !MODE_DEMO
    Serial.printf("[capteur] T=%.1f C  RH=%.0f %%  gaz=%d  flamme=%d  p=%.2f -> %s%s\n",
                  lecture.temp_c, lecture.rh_pct, gazDetecte, lecture.flame, lecture.fire_prob,
                  lecture.state, millis() < MQ_PRECHAUFFE_MS ? "  (MQ en prechauffage)" : "");
#endif
  }
#if !SANS_WIFI
  if (lecture.state) wamidhLoop(lecture);
  digitalWrite(PIN_LED_ACK, wamidhStationAcked ? LOW : HIGH);
#endif
}