/*
 * Distance Risk Analyzer v3.1
 * ESP32 + HC-SR04 + PIR + SSD1306 OLED (simulated in Wokwi)
 *
 * Measures distance, confirms human presence with a PIR sensor,
 * classifies the risk zone, logs exposure events and raises alerts.
 * Streams live data over MQTT so a web dashboard can display it.
 *
 * Changes in v3.1:
 *  - Publishes telemetry and events over Wi-Fi/MQTT for the web dashboard
 *    (non-blocking: the monitor keeps working if Wi-Fi or MQTT is down)
 *
 * Changes from v2.5 (in v3.0):
 *  - Fixed a bug where a sudden distance jump (or a NO ECHO) could freeze the reading
 *  - A NO ECHO error now needs several missed pings in a row (no more flicker)
 *  - The PIR sensor now actually gates exposure counting
 *  - Reset can no longer silently cancel an active emergency
 *  - Clearing an emergency no longer wipes the logged data
 *  - Exposure events are logged to the Serial Monitor with timestamps
 *  - Thresholds and timings are named constants
 *  - The OLED is optional: the system keeps running if it is not found
 */

#include <Wire.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

// ============================================================
// CONFIGURATION
// ============================================================

// --- OLED ---
constexpr int     SCREEN_WIDTH  = 128;
constexpr int     SCREEN_HEIGHT = 64;
constexpr int     OLED_RESET    = -1;
constexpr uint8_t OLED_ADDR     = 0x3C;
constexpr int     I2C_SDA       = 21;
constexpr int     I2C_SCL       = 22;

// --- Pins ---
constexpr uint8_t TRIG_PIN      = 5;
constexpr uint8_t ECHO_PIN      = 18;
constexpr uint8_t PIR_PIN       = 19;
constexpr uint8_t GREEN_LED     = 13;
constexpr uint8_t YELLOW_LED    = 12;
constexpr uint8_t RED_LED       = 14;
constexpr uint8_t BUZZER        = 27;
constexpr uint8_t RESET_BTN     = 4;
constexpr uint8_t CONFIRM_BTN   = 15;
constexpr uint8_t EMERGENCY_BTN = 2;

// --- Risk zones (cm) ---
constexpr int HIGH_RISK_CM = 100;   // below this: HIGH RISK
constexpr int WARNING_CM   = 200;   // below this: WARNING, otherwise SAFE

// --- Risk score added per logged exposure ---
constexpr int SCORE_HIGH    = 3;
constexpr int SCORE_WARNING = 2;
constexpr int SCORE_SAFE    = 1;

// --- Sensor filtering ---
constexpr float         NO_ECHO            = 999.0f;   // sentinel: no valid reading
constexpr unsigned long ECHO_TIMEOUT_US    = 30000UL;  // about 5 m
constexpr float         SOUND_CM_PER_US    = 0.0343f;
constexpr float         SMOOTHING          = 0.7f;     // weight of the previous value
constexpr float         MAX_JUMP_CM        = 80.0f;    // jumps bigger than this look like noise...
constexpr uint8_t       MAX_JUMP_REJECTS   = 3;        // ...unless they persist this many readings
constexpr uint8_t       MISSED_ECHO_LIMIT  = 3;        // missed pings before declaring NO ECHO

// --- Timing (ms) ---
constexpr unsigned long DEBOUNCE_MS        = 250;
constexpr unsigned long EMERGENCY_HOLD_MS  = 1500;
constexpr unsigned long ZONE_DEBOUNCE_MS   = 450;
constexpr unsigned long DISPLAY_INTERVAL   = 200;
constexpr unsigned long LOOP_DELAY_MS      = 40;

// --- Network (Wokwi's virtual Wi-Fi + a public MQTT broker) ---
constexpr char     WIFI_SSID[]   = "Wokwi-GUEST";   // open network built into Wokwi
constexpr char     WIFI_PASS[]   = "";
constexpr int      WIFI_CHANNEL  = 6;               // speeds up the connection in Wokwi
constexpr char     MQTT_HOST[]   = "broker.hivemq.com";
constexpr uint16_t MQTT_PORT     = 1883;
constexpr unsigned long MQTT_RETRY_MS = 5000;
constexpr unsigned long TELEMETRY_MS  = 500;

// The public broker is shared by everyone: make this prefix unique to you,
// and use exactly the same prefix in the dashboard.
#define TOPIC_PREFIX     "maymoiz/distance-risk"
#define TOPIC_TELEMETRY  TOPIC_PREFIX "/telemetry"
#define TOPIC_EVENTS     TOPIC_PREFIX "/events"
#define TOPIC_STATUS     TOPIC_PREFIX "/status"

// ============================================================
// STATE
// ============================================================

enum RiskStatus { RISK_SAFE, RISK_WARNING, RISK_HIGH, RISK_ERROR };

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
bool oledOk = false;

// Exposure log
int totalExposures = 0;
int highRiskCount  = 0;
int warningCount   = 0;
int safeCount      = 0;
int riskScore      = 0;

// Sensing
float   currentDistance = 0;
uint8_t missedEchoes    = 0;
uint8_t jumpRejections  = 0;
bool    personPresent   = false;
bool    wasPresent      = false;

// Mode
bool interactionActive = false;
bool emergencyState    = false;

// Zone tracking: `status` is the committed zone, `candidateStatus` is
// what the sensor currently says. A zone only changes once it is stable.
RiskStatus status          = RISK_SAFE;
RiskStatus candidateStatus = RISK_SAFE;
unsigned long zoneChangeStart = 0;

// Timers
unsigned long simulationStartTime = 0;
unsigned long lastDisplayUpdate   = 0;
unsigned long lastResetPress      = 0;
unsigned long lastConfirmPress    = 0;
unsigned long emergencyPressStart = 0;

// Network
WiFiClient   wifiClient;
PubSubClient mqtt(wifiClient);
unsigned long lastMqttAttempt = 0;
unsigned long lastTelemetry   = 0;

// ============================================================
// HELPERS
// ============================================================

const char* statusName(RiskStatus s) {
  switch (s) {
    case RISK_HIGH:    return "HIGH";
    case RISK_WARNING: return "WARN";
    case RISK_SAFE:    return "SAFE";
    default:           return "ERROR";
  }
}

unsigned long elapsedSeconds() {
  return (millis() - simulationStartTime) / 1000;
}

int reportedDistance() {
  return currentDistance >= NO_ECHO ? -1 : (int)currentDistance;   // -1 means no valid reading
}

const char* stateName() {
  if (emergencyState)    return "emergency";
  if (interactionActive) return "monitoring";
  return "idle";
}

// ============================================================
// NETWORK (MQTT -> web dashboard)
// ============================================================

void publishTelemetry() {
  if (!mqtt.connected()) return;

  char msg[240];
  snprintf(msg, sizeof(msg),
           "{\"state\":\"%s\",\"zone\":\"%s\",\"distance\":%d,\"present\":%d,"
           "\"total\":%d,\"high\":%d,\"warning\":%d,\"safe\":%d,\"score\":%d,\"uptime\":%lu}",
           stateName(), statusName(status), reportedDistance(), personPresent ? 1 : 0,
           totalExposures, highRiskCount, warningCount, safeCount, riskScore,
           interactionActive ? elapsedSeconds() : 0UL);
  mqtt.publish(TOPIC_TELEMETRY, msg);
}

void publishEvent(const char* tag) {
  if (!mqtt.connected()) return;

  const unsigned long s = elapsedSeconds();
  char msg[200];
  snprintf(msg, sizeof(msg),
           "{\"time\":\"%02lu:%02lu\",\"event\":\"%s\",\"zone\":\"%s\",\"distance\":%d,"
           "\"total\":%d,\"score\":%d}",
           s / 60, s % 60, tag, statusName(status), reportedDistance(),
           totalExposures, riskScore);
  mqtt.publish(TOPIC_EVENTS, msg);
}

// Called every loop. Never blocks for long: Wi-Fi reconnects in the background,
// and MQTT reconnects are attempted at most once every MQTT_RETRY_MS.
void networkTick(unsigned long now) {
  if (WiFi.status() != WL_CONNECTED) return;

  if (!mqtt.connected()) {
    if (lastMqttAttempt == 0 || now - lastMqttAttempt >= MQTT_RETRY_MS) {
      lastMqttAttempt = now;
      const String clientId = "dra-wokwi-" + String((uint32_t)esp_random(), HEX);
      // Last Will: the broker publishes "offline" if the device disappears.
      if (mqtt.connect(clientId.c_str(), nullptr, nullptr, TOPIC_STATUS, 0, true, "offline")) {
        mqtt.publish(TOPIC_STATUS, "online", true);
        Serial.println("MQTT connected.");
      }
    }
    return;
  }

  mqtt.loop();

  if (now - lastTelemetry >= TELEMETRY_MS) {
    lastTelemetry = now;
    publishTelemetry();
  }
}

void logEvent(const char* tag) {
  const unsigned long s = elapsedSeconds();
  Serial.printf("[%02lu:%02lu] %-16s zone=%-5s dist=%3d cm  total=%d H=%d W=%d S=%d score=%d\n",
                s / 60, s % 60, tag, statusName(status), (int)currentDistance,
                totalExposures, highRiskCount, warningCount, safeCount, riskScore);
  publishEvent(tag);
}

void setLeds(bool green, bool yellow, bool red) {
  digitalWrite(GREEN_LED, green);
  digitalWrite(YELLOW_LED, yellow);
  digitalWrite(RED_LED, red);
}

void flashAllLeds(bool withTone) {
  for (int i = 0; i < 3; i++) {
    setLeds(HIGH, HIGH, HIGH);
    if (withTone) tone(BUZZER, 900);
    delay(150);
    setLeds(LOW, LOW, LOW);
    noTone(BUZZER);
    delay(150);
  }
}

// ============================================================
// SENSING
// ============================================================

float readDistanceCm() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(3);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(12);
  digitalWrite(TRIG_PIN, LOW);

  const unsigned long duration = pulseIn(ECHO_PIN, HIGH, ECHO_TIMEOUT_US);
  if (duration == 0) return NO_ECHO;
  return duration * SOUND_CM_PER_US / 2.0f;
}

// Reads the sensor and updates currentDistance with noise filtering.
void updateDistance() {
  const float raw = readDistanceCm();

  // No echo: only declare an error after several misses in a row.
  if (raw >= NO_ECHO) {
    if (++missedEchoes >= MISSED_ECHO_LIMIT) currentDistance = NO_ECHO;
    return;
  }
  missedEchoes = 0;

  // First reading, or recovering from NO ECHO: accept it as is.
  if (currentDistance <= 0 || currentDistance >= NO_ECHO) {
    currentDistance = raw;
    jumpRejections = 0;
    return;
  }

  // Ignore a sudden jump at first, but if it persists it is real: snap to it.
  if (fabs(raw - currentDistance) > MAX_JUMP_CM) {
    if (++jumpRejections < MAX_JUMP_REJECTS) return;
    currentDistance = raw;
    jumpRejections = 0;
    return;
  }

  jumpRejections = 0;
  currentDistance = SMOOTHING * currentDistance + (1.0f - SMOOTHING) * raw;
}

RiskStatus classify(float distance) {
  if (distance >= NO_ECHO)       return RISK_ERROR;
  if (distance < HIGH_RISK_CM)   return RISK_HIGH;
  if (distance < WARNING_CM)     return RISK_WARNING;
  return RISK_SAFE;
}

// ============================================================
// EXPOSURE LOG
// ============================================================

void registerExposure() {
  if (status == RISK_ERROR) return;

  totalExposures++;
  switch (status) {
    case RISK_HIGH:    highRiskCount++; riskScore += SCORE_HIGH;    break;
    case RISK_WARNING: warningCount++;  riskScore += SCORE_WARNING; break;
    case RISK_SAFE:    safeCount++;     riskScore += SCORE_SAFE;    break;
    default: break;
  }
  logEvent("EXPOSURE");
}

void resetCounters() {
  totalExposures = highRiskCount = warningCount = safeCount = riskScore = 0;
  currentDistance = 0;
  missedEchoes = jumpRejections = 0;
  wasPresent = false;
  status = candidateStatus = RISK_SAFE;
  zoneChangeStart = millis();
  simulationStartTime = millis();
}

// ============================================================
// OUTPUTS
// ============================================================

void setLedsAndBuzzer(RiskStatus s) {
  noTone(BUZZER);
  switch (s) {
    case RISK_HIGH:
      setLeds(LOW, LOW, HIGH);
      tone(BUZZER, 2000);
      break;
    case RISK_WARNING:
      setLeds(LOW, HIGH, LOW);
      tone(BUZZER, 1000);
      break;
    case RISK_SAFE:
      setLeds(HIGH, LOW, LOW);
      break;
    case RISK_ERROR:
      setLeds(LOW, LOW, HIGH);
      tone(BUZZER, 300);
      break;
  }
}

void updateDisplay() {
  if (!oledOk) return;
  if (millis() - lastDisplayUpdate < DISPLAY_INTERVAL) return;
  lastDisplayUpdate = millis();

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);

  // Emergency screen
  if (emergencyState) {
    display.setCursor(10, 10);
    display.println("!!! EMERGENCY !!!");
    display.setCursor(10, 30);
    display.println("Alert sent (SIM)");
    display.setCursor(10, 50);
    display.println("CONFIRM to clear");
    display.display();
    return;
  }

  // Idle screen
  if (!interactionActive) {
    display.setCursor(20, 20);
    display.println("Press CONFIRM");
    display.setCursor(20, 35);
    display.println("to begin");
    display.display();
    return;
  }

  // Header
  display.setCursor(0, 0);
  display.print("MONITORING  PIR:");
  display.print(personPresent ? "1" : "0");
  display.drawLine(0, 9, 127, 9, SSD1306_WHITE);

  // Distance
  display.setCursor(0, 12);
  display.print("Dist: ");
  if (currentDistance >= NO_ECHO) {
    display.print("NO ECHO");
  } else {
    display.print((int)currentDistance);
    display.print(" cm");
  }

  // Zone
  display.setCursor(0, 23);
  display.print("Status: ");
  display.print(statusName(status));

  // Exposure stats
  display.setCursor(0, 34);
  display.print("Exp:");   display.print(totalExposures);
  display.print(" Score:"); display.print(riskScore);

  display.setCursor(0, 45);
  display.print("H:"); display.print(highRiskCount);
  display.print(" W:"); display.print(warningCount);
  display.print(" S:"); display.print(safeCount);

  // Runtime
  const unsigned long t = elapsedSeconds();
  display.setCursor(0, 55);
  display.print(t / 60); display.print("m ");
  display.print(t % 60); display.print("s");

  // Proximity bar: fuller means closer
  if (currentDistance < NO_ECHO) {
    int barLength = map((int)currentDistance, 0, WARNING_CM, SCREEN_WIDTH, 0);
    barLength = constrain(barLength, 0, SCREEN_WIDTH);
    display.fillRect(0, 62, barLength, 2, SSD1306_WHITE);
  }

  display.display();
}

// ============================================================
// MODE CHANGES
// ============================================================

void startMonitoring() {
  interactionActive = true;
  wasPresent = false;
  simulationStartTime = millis();
  Serial.println("Monitoring started.");
}

void resetSimulation() {
  resetCounters();
  interactionActive = false;
  noTone(BUZZER);
  flashAllLeds(false);
  Serial.println("System reset.");
}

void triggerEmergency() {
  emergencyState = true;
  logEvent("EMERGENCY");
}

// Clears the alarm only. Logged exposure data is kept.
void clearEmergency() {
  emergencyState = false;
  emergencyPressStart = 0;
  noTone(BUZZER);
  flashAllLeds(true);
  logEvent("EMERGENCY CLEARED");
}

// ============================================================
// INPUT
// ============================================================

void handleButtons(unsigned long now) {
  // RESET (ignored during an emergency so it cannot bypass the confirm step)
  if (digitalRead(RESET_BTN) == LOW && now - lastResetPress > DEBOUNCE_MS) {
    lastResetPress = now;
    if (emergencyState) {
      Serial.println("Reset ignored: clear the emergency with CONFIRM first.");
    } else {
      resetSimulation();
    }
  }

  // CONFIRM: start monitoring, or clear an emergency
  if (digitalRead(CONFIRM_BTN) == LOW && now - lastConfirmPress > DEBOUNCE_MS) {
    lastConfirmPress = now;
    if (emergencyState)           clearEmergency();
    else if (!interactionActive)  startMonitoring();
  }

  // EMERGENCY: must be held to avoid accidental triggers
  if (digitalRead(EMERGENCY_BTN) == LOW) {
    if (emergencyPressStart == 0) {
      emergencyPressStart = now;
    } else if (!emergencyState && now - emergencyPressStart >= EMERGENCY_HOLD_MS) {
      triggerEmergency();
    }
  } else {
    emergencyPressStart = 0;
  }
}

// ============================================================
// MODES
// ============================================================

void runEmergencyMode() {
  setLeds(LOW, LOW, HIGH);
  tone(BUZZER, 2500);
  updateDisplay();
}

void runIdleMode(unsigned long now) {
  setLeds(now % 1000 < 150, LOW, LOW);   // slow green blink
  noTone(BUZZER);
  updateDisplay();
}

void runMonitoring(unsigned long now) {
  personPresent = digitalRead(PIR_PIN);
  const bool presenceStarted = personPresent && !wasPresent;
  wasPresent = personPresent;

  updateDistance();

  // Debounced zone change
  const RiskStatus instant = classify(currentDistance);
  if (instant != candidateStatus) {
    candidateStatus = instant;
    zoneChangeStart = now;
  }

  bool zoneChanged = false;
  if (status != candidateStatus && now - zoneChangeStart > ZONE_DEBOUNCE_MS) {
    status = candidateStatus;
    zoneChanged = true;
    logEvent("ZONE CHANGE");
  }

  // An exposure is logged only when the PIR confirms a person, and either
  // the zone just changed or the person just arrived in a settled zone.
  if (personPresent && (zoneChanged || (presenceStarted && status == candidateStatus))) {
    registerExposure();
  }

  setLedsAndBuzzer(status);
  updateDisplay();
  delay(LOOP_DELAY_MS);
}

// ============================================================
// ARDUINO ENTRY POINTS
// ============================================================

void setup() {
  Serial.begin(115200);
  Wire.begin(I2C_SDA, I2C_SCL);

  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(PIR_PIN, INPUT);
  pinMode(GREEN_LED, OUTPUT);
  pinMode(YELLOW_LED, OUTPUT);
  pinMode(RED_LED, OUTPUT);
  pinMode(BUZZER, OUTPUT);
  pinMode(RESET_BTN, INPUT_PULLUP);
  pinMode(CONFIRM_BTN, INPUT_PULLUP);
  pinMode(EMERGENCY_BTN, INPUT_PULLUP);

  // Wi-Fi connects in the background; the monitor does not wait for it.
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS, WIFI_CHANNEL);
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(512);
  mqtt.setSocketTimeout(2);   // keep a failed connection attempt from freezing the loop

  oledOk = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (oledOk) {
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(15, 10);
    display.println("DISTANCE RISK");
    display.setCursor(10, 25);
    display.println("ANALYZER v3.1");
    display.setCursor(20, 45);
    display.println("Starting...");
    display.display();
  } else {
    Serial.println("OLED not found: continuing without display.");
  }

  delay(1500);
  simulationStartTime = millis();
  Serial.println("Distance Risk Analyzer v3.1 ready. Press CONFIRM to begin.");
}

void loop() {
  const unsigned long now = millis();

  networkTick(now);
  handleButtons(now);

  if (emergencyState)      { runEmergencyMode();  return; }
  if (!interactionActive)  { runIdleMode(now);    return; }
  runMonitoring(now);
}