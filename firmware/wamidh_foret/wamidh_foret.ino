/*
 * Wamidh — NŒUD FORÊT (version ESP32-CAM AI Thinker)
 * ---------------------------------------------------
 * Envoie l'état du nœud à la station en WiFi (voir wamidh_wifi.h).
 *
 * MODE_DEMO 1 : valeurs simulées. Le bouton IO0 (carte ESP32-CAM-MB) fait passer
 *               NORMAL -> ALERT -> FIRE -> NORMAL. Sans bouton : mets DEMO_AUTO à 1.
 * MODE_DEMO 0 : vrais capteurs (BME688 en I2C + capteur de flamme en sortie numérique).
 *
 * Bibliothèques : ArduinoJson (v7). En mode réel en plus : "Adafruit BME680 Library".
 *
 * Câblage ESP32-CAM (mode réel) :
 *   BME688   : VCC -> 3V3, GND -> GND, SDA -> GPIO 14, SCL -> GPIO 15
 *   Flamme IR: VCC -> 3V3, GND -> GND, DO -> GPIO 13   (seuil réglé avec le potentiomètre)
 *   Alimentation : 5 V sur la broche 5V (le WiFi peut faire redémarrer la carte en 3,3 V)
 *   À NE PAS utiliser : GPIO 12 (bloque le démarrage), GPIO 4 (LED flash), broches de la caméra.
 *   Pas d'analogRead : sur l'ESP32-CAM toutes les broches libres sont en ADC2, inutilisable avec le WiFi.
 */
#define WAMIDH_NODE_ID 1          // un numéro différent par nœud forêt
#include "wamidh_wifi.h"

#define MODE_DEMO 1               // 1 = valeurs simulées ; 0 = vrais capteurs
#define DEMO_AUTO 0               // 1 = en démo, change d'état tout seul toutes les 20 s (si pas de bouton)

const int PIN_BTN     = 0;        // bouton IO0 de la carte ESP32-CAM-MB (ou bouton GPIO 13 -> GND)
const int PIN_LED_ACK = 33;       // LED rouge de l'ESP32-CAM, allumée à LOW : la station a acquitté
const int PIN_FLAME   = 13;       // sortie DO du capteur de flamme (LOW = flamme sur la plupart des modules)
const int PIN_SDA     = 14;       // BME688
const int PIN_SCL     = 15;
const float BATTERIE_FIXE = 3.95; // pas de mesure analogique possible avec le WiFi sur l'ESP32-CAM

#if !MODE_DEMO
#include <Wire.h>
#include <Adafruit_BME680.h>
Adafruit_BME680 bme(&Wire);
bool bmeOk = false;
float gasBaseline = 0;            // résistance gaz de référence (air propre)
uint32_t baselineSamples = 0;
#endif

WamidhReading lecture;
int etatDemo = 0;                 // 0 NORMAL, 1 ALERT, 2 FIRE

// ------------------------------------------------------------ CAPTEURS
void lireCapteurs() {
#if MODE_DEMO
  float t = millis() / 1000.0;
  if (etatDemo == 0) { lecture.gas_ratio = 1.00 + 0.02 * sin(t / 7); lecture.temp_c = 24 + 0.3 * sin(t / 11);
                       lecture.rh_pct = 55; lecture.flame = false; }
  if (etatDemo == 1) { lecture.gas_ratio = 0.70; lecture.temp_c = 33 + 0.5 * sin(t); lecture.rh_pct = 35; lecture.flame = false; }
  if (etatDemo == 2) { lecture.gas_ratio = 0.35; lecture.temp_c = 52 + 2 * sin(t); lecture.rh_pct = 18; lecture.flame = true; }
  lecture.battery_v = BATTERIE_FIXE;
#else
  lecture.flame = digitalRead(PIN_FLAME) == LOW;   // inverse en "== HIGH" si ton module est l'inverse
  lecture.battery_v = BATTERIE_FIXE;
  if (bmeOk && bme.performReading()) {
    lecture.temp_c = bme.temperature;
    lecture.rh_pct = bme.humidity;
    float gas = bme.gas_resistance;               // en ohms ; la fumée la fait baisser
    if (baselineSamples < 30) {                   // ~1 min à l'air propre au démarrage
      gasBaseline = (gasBaseline * baselineSamples + gas) / (baselineSamples + 1);
      baselineSamples++;
    } else if (lecture.state && !strcmp(lecture.state, "NORMAL")) {
      gasBaseline = 0.995 * gasBaseline + 0.005 * gas;   // suit lentement la météo, seulement en NORMAL
    }
    lecture.gas_ratio = gasBaseline > 0 ? gas / gasBaseline : 1.0;
  }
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
  // Remplace par ta propre logique si tu en as une (classifieur, seuils...)
  float p = 0;
  if (baselineSamples >= 30) {                    // pas de décision gaz pendant la calibration
    if (lecture.gas_ratio < 0.85) p += 0.35;
    if (lecture.gas_ratio < 0.60) p += 0.25;
  }
  if (lecture.temp_c > 40) p += 0.20;
  if (lecture.rh_pct < 25) p += 0.10;
  if (lecture.flame)       p = max(p, 0.95f);
  lecture.fire_prob = min(p, 1.0f);
  lecture.state = (lecture.flame || p >= 0.8) ? "FIRE" : (p >= 0.4 ? "ALERT" : "NORMAL");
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
  Serial.begin(115200);
  delay(300);
  Serial.println("\n[wamidh] noeud foret ESP32-CAM");
  pinMode(PIN_BTN, INPUT_PULLUP);
  pinMode(PIN_LED_ACK, OUTPUT);
  digitalWrite(PIN_LED_ACK, HIGH);                // LED éteinte (logique inversée)

#if !MODE_DEMO
  pinMode(PIN_FLAME, INPUT);
  Wire.begin(PIN_SDA, PIN_SCL);
  bmeOk = bme.begin(0x76) || bme.begin(0x77);
  Serial.println(bmeOk ? "[capteur] BME688 OK" : "[capteur] BME688 introuvable : verifie SDA=14, SCL=15");
  if (bmeOk) {
    bme.setTemperatureOversampling(BME680_OS_8X);
    bme.setHumidityOversampling(BME680_OS_2X);
    bme.setPressureOversampling(BME680_OS_4X);
    bme.setIIRFilterSize(BME680_FILTER_SIZE_3);
    bme.setGasHeater(320, 150);                   // 320 °C pendant 150 ms
  }
  lecture.gas_ratio = 1.0;
#endif

  wamidhBegin();
}

void loop() {
#if MODE_DEMO
  boutonDemo();
  const uint32_t PERIODE_LECTURE = 500;
#else
  const uint32_t PERIODE_LECTURE = 2000;          // le BME688 chauffe à chaque mesure
#endif
  static uint32_t lastRead = 0;
  if (lastRead == 0 || millis() - lastRead >= PERIODE_LECTURE) {
    lastRead = millis();
    lireCapteurs();
    decider();
#if !MODE_DEMO
    Serial.printf("[capteur] T=%.1f RH=%.0f gaz=%.2f flamme=%d p=%.2f -> %s\n", lecture.temp_c,
                  lecture.rh_pct, lecture.gas_ratio, lecture.flame, lecture.fire_prob, lecture.state);
#endif
  }
  if (lecture.state) wamidhLoop(lecture);         // envoie au bon rythme
  digitalWrite(PIN_LED_ACK, wamidhStationAcked ? LOW : HIGH);
}