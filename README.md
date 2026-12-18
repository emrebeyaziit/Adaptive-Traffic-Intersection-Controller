# Adaptive Traffic Intersection Controller

An ESP32-based traffic light controller for a two-road intersection with a pedestrian crossing. It counts vehicles with IR sensors, extends the green time on the busier road, serves pedestrian requests, shows live status on an OLED display, and reports its state over MQTT.

The whole project is a single Arduino sketch: `AdaptiveTraffic.ino`.

## Features

- **Finite state machine (FSM)** controls the full signal cycle for road A, road B and the pedestrian crossing.
- **Adaptive green time:** if only one road has a waiting vehicle, its green phase is extended from 8 s to 15 s.
- **Pedestrian crossing:** a button press is queued and served after the next all-red phase.
- **Vehicle counting:** IR sensors count vehicles on each road.
- **Input filtering:** 50 ms debounce for all sensors and buttons.
- **Fault detection:**
  - A sensor that stays active for 30 s is marked as faulty, and the system falls back to fixed timing.
  - A button held for 20 s is marked as faulty.
- **Safety monitor:** if conflicting lights are ever on at the same time (for example two greens), the controller latches into a `SAFETY_FAULT` all-red state until it is reset.
- **OLED display:** current state, remaining time, vehicle counts, pedestrian status and fault messages.
- **MQTT reporting:** a JSON status message is published once per second.
- **FreeRTOS tasks + hardware timer:** traffic logic runs from a 20 ms hardware timer tick, while MQTT and the OLED run in their own tasks so they never block the traffic lights.

## Hardware

| Part | Quantity | Notes |
|------|----------|-------|
| ESP32 development board | 1 | Code uses ESP32 APIs (FreeRTOS, hardware timer, Wi-Fi) |
| SSD1306 OLED, 128x64, I2C | 1 | Address `0x3C` |
| Red / yellow / green LEDs | 2 sets | Road A and road B |
| Red / green LEDs | 1 set | Pedestrian light |
| IR obstacle sensors | 2 | One per road, active LOW |
| Push buttons | 2 | Pedestrian request, wired to GND |
| Resistors | as needed | Current limiting for the LEDs |

## Pin Mapping

| Function | GPIO |
|----------|------|
| OLED SDA | 13 |
| OLED SCL | 14 |
| Road A red / yellow / green | 16 / 17 / 18 |
| Road B red / yellow / green | 19 / 21 / 22 |
| Pedestrian red / green | 23 / 25 |
| Pedestrian button 1 / 2 | 26 / 27 |
| IR sensor A / B | 32 / 33 |

Buttons and sensors use `INPUT_PULLUP`, so they are read as active when the pin is pulled **LOW**.

## Signal Cycle

```
START_RED
   |
   v
A green -> A yellow -> all red -> [pedestrian walk if requested] -> B green
   ^                                                                    |
   |                                                                    v
[pedestrian walk if requested] <- all red <- B yellow <------------------
```

| Phase | Duration |
|-------|----------|
| Green (normal) | 8 s |
| Green (extended, adaptive) | 15 s |
| Yellow | 3 s |
| All red | 2 s |
| Pedestrian walk | 7 s |

The green phase is extended only when the sensor on that road is active, the sensor on the other road is not, no pedestrian request is waiting, and neither sensor is in a fault state.

## Software Requirements

- Arduino IDE 2.x
- **ESP32 board package** (Espressif) version 3.x, because the sketch uses the newer `timerBegin(frequency)` API
- Libraries (install from the Library Manager):
  - `Adafruit GFX Library`
  - `Adafruit SSD1306`
  - `PubSubClient`

## Getting Started

1. Wire the circuit using the pin table above.
2. Open `AdaptiveTraffic.ino` in the Arduino IDE.
3. Enter your Wi-Fi details near the top of the sketch:

   ```cpp
   const char* ssid = "YOUR_WIFI_NAME";
   const char* password = "YOUR_WIFI_PASSWORD";
   ```

4. Select your ESP32 board and port, then upload.
5. Open the Serial Monitor at **115200 baud** to see state changes, vehicle counts and MQTT messages.

> Never commit your real Wi-Fi password to a public repository.

## MQTT

The device connects to the public broker `broker.hivemq.com` on port `1883` and publishes once per second to:

```
student/traffic/<clientId>/status
```

`<clientId>` is generated from the chip's MAC address and a random number. It is printed in the Serial Monitor at startup (`MQTT TOPIC: ...`). You can subscribe to `student/traffic/+/status` with any MQTT client to see all devices.

Example message:

```json
{
  "countA": 12,
  "countB": 7,
  "state": "A_GREEN",
  "sensorAFault": false,
  "sensorBFault": false,
  "button1Fault": false,
  "button2Fault": false,
  "safetyFault": false,
  "pedRequest": false
}
```

Possible `state` values: `START_RED`, `A_GREEN`, `A_YELLOW`, `B_GREEN`, `B_YELLOW`, `ALL_RED`, `PEDESTRIAN_GREEN`, `SAFETY_FAULT`.

> The public HiveMQ broker is open to everyone, so do not publish anything sensitive on it.

## OLED Display

The display shows the project title, current state, remaining seconds, vehicle counts for A and B, pedestrian status, and a fault or "system OK" line. The on-screen labels are currently in Turkish (`Kalan` = remaining, `Yaya` = pedestrian, `GECIS` = crossing, `BEKLIYOR` = waiting, `YOK` = none, `HATA` = error).

## How It Works

- A hardware timer fires every 20 ms and wakes `trafficTask`, which reads inputs, runs the safety check, advances the FSM, and writes the latest status to a queue.
- `mqttTask` handles Wi-Fi reconnection and publishes the status from that queue.
- `oledTask` redraws the display from the same queue every 250 ms.
- If the safety monitor detects conflicting lights, all lights go red and the system stays in `SAFETY_FAULT` until the board is reset.

## Project Structure

```
AdaptiveTraffic.ino   # complete firmware
README.md
```

## License

Add a license of your choice (for example MIT) if you want others to reuse the project.
