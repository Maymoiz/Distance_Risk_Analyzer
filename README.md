# 🛡️ Distance Risk Analyzer

A real-time proximity and exposure monitor built on an **ESP32**. It measures distance, confirms a person is actually present, classifies the risk zone, logs exposure events and raises visual and audio alerts, with a hold-to-trigger emergency button.

**▶ Live simulation:** [Open in Wokwi](https://wokwi.com/projects/463674829541635073)

<!-- Add a screenshot or GIF of the simulation here:
![Distance Risk Analyzer running in Wokwi](docs/screenshot.png) -->

This is a **simulation project** (runs in Wokwi, no physical hardware needed). It demonstrates how distance-based risk detection works in settings like health-safety zones, industrial spaces and crowd monitoring. It is not a certified safety device.

---

## Try it in 60 seconds

1. Open the [Wokwi project](https://wokwi.com/projects/463674829541635073) and press **Start**.
2. Press **CONFIRM** to begin monitoring.
3. Drag the **ultrasonic sensor's distance slider** and watch the zone, LEDs and buzzer change.
4. Toggle the **PIR sensor** to simulate a person arriving. Exposure events are logged only when the PIR confirms a person.
5. **Hold the emergency button for 1.5 s** to trigger the emergency state. Press **CONFIRM** to clear it.
6. Open the **Serial Monitor** to see the timestamped event log.

---

## Risk zones

| Distance | Status | LED | Buzzer | Score per exposure |
|---|---|---|---|---|
| < 100 cm | **HIGH RISK** | Red | Loud | +3 |
| 100–200 cm | **WARNING** | Yellow | Soft | +2 |
| > 200 cm | **SAFE** | Green | Silent | +1 |
| No echo | **ERROR** | Red | Low tone | not counted |

## Features

- **Filtered distance readings:** smoothing plus jump rejection, which recovers if a large change persists, so the reading never freezes.
- **Presence confirmation:** the PIR sensor gates exposure counting, so an object alone does not create exposure events.
- **Debounced zones:** a zone change must be stable for 450 ms before it is committed, so the status does not flicker.
- **Exposure tracking:** total, high-risk, warning and safe counts, plus a cumulative risk score and runtime.
- **Emergency mode:** hold-to-trigger (1.5 s) to prevent accidental alarms. Reset is ignored during an emergency, so only CONFIRM clears it, and logged data is kept.
- **Event logging:** every zone change, exposure and emergency is printed to the Serial Monitor.
- **Error handling:** NO ECHO is declared only after several missed pings in a row, and the system keeps running if the OLED is not found.

### Example serial log

```
Distance Risk Analyzer v3.1 ready. Press CONFIRM to begin.
MQTT connected.
Monitoring started.
[00:04] ZONE CHANGE      zone=WARN  dist=187 cm  total=0 H=0 W=0 S=0 score=0
[00:06] EXPOSURE         zone=WARN  dist=181 cm  total=1 H=0 W=1 S=0 score=2
[00:11] ZONE CHANGE      zone=HIGH  dist= 74 cm  total=1 H=0 W=1 S=0 score=2
[00:11] EXPOSURE         zone=HIGH  dist= 74 cm  total=2 H=1 W=1 S=0 score=5
```

*(Illustrative output. Your values will differ.)*

---

## Hardware (simulated)

| Component | Pin |
|---|---|
| ESP32 Dev Module | |
| HC-SR04 ultrasonic: TRIG / ECHO | GPIO 5 / 18 |
| PIR motion sensor | GPIO 19 |
| SSD1306 OLED 128×64 (I²C): SDA / SCL | GPIO 21 / 22 |
| LEDs: Green / Yellow / Red | GPIO 13 / 12 / 14 |
| Active buzzer | GPIO 27 |
| Reset button | GPIO 4 |
| Confirm button | GPIO 15 |
| Emergency button | GPIO 2 |

> **Building this on real hardware?** GPIO 2, 5, 12 and 15 are ESP32 *strapping pins* that affect boot. GPIO 12 in particular can stop the board booting if pulled high at startup. Move those signals to non-strapping pins (for example 25, 26, 32 or 33) before wiring it up for real.

## Controls

| Control | Action |
|---|---|
| **CONFIRM** | Start monitoring / clear an emergency |
| **RESET** | Clear counters and return to idle (ignored during an emergency) |
| **EMERGENCY** (hold 1.5 s) | Trigger the emergency state |

## How it works

```
Sensors                Processing                  Outputs
HC-SR04 (distance) ──▶ filter + smooth ──▶ zone ──▶ LEDs + buzzer
PIR (presence)     ──▶ presence gate  ──▶ log  ──▶ OLED + Serial
Buttons            ──▶ mode control (idle / monitoring / emergency)
```

An exposure is logged when the PIR confirms a person **and** either the zone has just changed or the person has just arrived in a settled zone.

## Setup (local or Wokwi)

1. Install the libraries: `Adafruit GFX Library`, `Adafruit SSD1306` and `PubSubClient`.
2. Select the board **ESP32 Dev Module**.
3. Upload `sketch.ino`. To run it in Wokwi, import `diagram.json` and `sketch.ino` into a new ESP32 project.

## Live web dashboard

The simulation streams its data to a web dashboard in `frontend/` over MQTT:

```
Wokwi ESP32 ──(Wi-Fi: Wokwi-GUEST)──▶ public MQTT broker ──(WebSocket)──▶ browser dashboard
```

| Topic | Contents | Rate |
|---|---|---|
| `<prefix>/telemetry` | state, zone, distance, presence, counters, score, uptime (JSON) | every 500 ms |
| `<prefix>/events` | zone changes, exposures, emergencies (JSON) | on each event |
| `<prefix>/status` | `online` / `offline` (retained, with a Last Will) | on connect / drop |

**To run it:**
1. Start the simulation in Wokwi and wait for `MQTT connected.` in the Serial Monitor.
2. Open `frontend/index.html` (or the hosted dashboard). The status badge changes to **Live**.
3. Move the distance slider, toggle the PIR, or hold the emergency button, and watch the dashboard update.

The Wi-Fi and MQTT code is non-blocking, so the monitor keeps working on its own if the network is down.

> The default broker (`broker.hivemq.com`) is public and shared. The simulation only sends simulated data, but change `TOPIC_PREFIX` in both `sketch.ino` and `frontend/app.js` to something unique so you don't mix with other people's messages.

## Roadmap

- [x] Web dashboard showing live distance, zone and exposure log
- [ ] Live distance chart on the dashboard
- [ ] Remote emergency acknowledgement from the dashboard
- [ ] Persisting the exposure log across restarts

## Author

**Moisha Ndlovu**: Frontend Developer • Data Science & Analytics Student • AI Learning Tools Builder
Pretoria, South Africa