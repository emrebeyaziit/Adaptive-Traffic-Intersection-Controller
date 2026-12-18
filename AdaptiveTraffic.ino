
#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

// OLED (128x64, I2C 0x3C)
const int OLED_SDA = 13;
const int OLED_SCL = 14;
Adafruit_SSD1306 display(128, 64, &Wire, -1);

// A yonu trafik lambasi
const int A_RED = 16;
const int A_YELLOW = 17;
const int A_GREEN = 18;

// B yonu trafik lambasi
const int B_RED = 19;
const int B_YELLOW = 21;
const int B_GREEN = 22;

// Yaya lambasi
const int PED_RED = 23;
const int PED_GREEN = 25;

// Butonlar ve sensorler
const int BUTTON_1 = 26;
const int BUTTON_2 = 27;
const int IR_A = 32;
const int IR_B = 33;

// Zamanlama kurallari (ms)
const int GREEN_TIME = 8000;
const int MAX_GREEN_TIME = 15000;
const int YELLOW_TIME = 3000;
const int RED_TIME = 2000;
const int PED_TIME = 7000;

const int SENSOR_FILTER = 50;
const int BUTTON_FILTER = 50;
const int SENSOR_FAULT_TIME = 30000;
const int BUTTON_FAULT_TIME = 20000;

// Wi-Fi ve MQTT ayarlari
const char* ssid = "YOUR_WIFI_NAME";
const char* password = "YOUR_WIFI_PASSWORD";
const char* mqttServer = "broker.hivemq.com";

WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

// FSM durumlari
enum State {
  START_RED,
  A_GO,
  A_WAIT,
  RED_AFTER_A,
  B_GO,
  B_WAIT,
  RED_AFTER_B,
  PED_WALK,
  RED_AFTER_PED,
  SAFE_RED
};

State state = START_RED;
State nextState = A_GO;

unsigned long stateStart = 0;

bool pedRequest = false;
bool safetyFault = false;

unsigned long countA = 0;
unsigned long countB = 0;

// Girislerin kontrol yapisi
struct Input {
  int pin;
  bool raw;
  bool stable;
  unsigned long changedAt;
  unsigned long activeSince;
  bool fault;
};

Input sensorA = {IR_A};
Input sensorB = {IR_B};
Input button1 = {BUTTON_1};
Input button2 = {BUTTON_2};

// MQTT rapor yapisi
struct Report {
  unsigned long countA;
  unsigned long countB;
  State state;
  bool sensorAFault;
  bool sensorBFault;
  bool button1Fault;
  bool button2Fault;
  bool safetyFault;
  bool pedRequest;
  unsigned long remainingMs;
};

// Timer ve kuyruklar
hw_timer_t *timer = NULL;

QueueHandle_t timerQueue;
QueueHandle_t reportQueue;

// Timer kesme fonksiyonu
void IRAM_ATTR onTimer() {

  uint8_t signal = 1;
  BaseType_t taskWoken = pdFALSE;

  xQueueOverwriteFromISR(
    timerQueue,
    &signal,
    &taskWoken
  );

  if (taskWoken == pdTRUE) {
    portYIELD_FROM_ISR();
  }
}

// Durum isimleri
const char* stateName(State s) {

  switch (s) {
    case START_RED: return "START_RED";
    case A_GO: return "A_GREEN";
    case A_WAIT: return "A_YELLOW";
    case RED_AFTER_A: return "ALL_RED";
    case B_GO: return "B_GREEN";
    case B_WAIT: return "B_YELLOW";
    case RED_AFTER_B: return "ALL_RED";
    case PED_WALK: return "PEDESTRIAN_GREEN";
    case RED_AFTER_PED: return "ALL_RED";
    case SAFE_RED: return "SAFETY_FAULT";
    default: return "UNKNOWN";
  }
}

// Girisleri baslat
void initInput(Input &input) {

  pinMode(input.pin, INPUT_PULLUP);

  input.raw = digitalRead(input.pin) == LOW;
  input.stable = input.raw;

  input.changedAt = millis();
  input.activeSince = millis();

  input.fault = false;
}

// Giris filtreleme ve ariza kontrolu
bool updateInput(Input &input,
                 unsigned long filterTime,
                 unsigned long faultTime) {

  unsigned long now = millis();

  bool reading = digitalRead(input.pin) == LOW;
  bool activated = false;

  if (reading != input.raw) {
    input.raw = reading;
    input.changedAt = now;
  }

  if (now - input.changedAt >= filterTime &&
      input.stable != input.raw) {

    input.stable = input.raw;

    if (input.stable) {
      input.activeSince = now;
      activated = true;
    }
  }

  bool oldFault = input.fault;

  input.fault = input.stable &&
                now - input.activeSince >= faultTime;

  if (input.fault != oldFault) {
    Serial.printf(
      "GPIO %d: %s\n",
      input.pin,
      input.fault ? "ARIZA SUPHESI" : "NORMALE DONDU"
    );
  }

  return activated;
}

// Arac sayilarini yazdir
void printCounts() {

  Serial.printf(
    "Arac sayisi A: %lu | B: %lu\n",
    countA,
    countB
  );
}

// Sensorleri kontrol et
void checkSensors() {

  if (updateInput(sensorA,
                  SENSOR_FILTER,
                  SENSOR_FAULT_TIME)) {

    countA++;
    printCounts();
  }

  if (updateInput(sensorB,
                  SENSOR_FILTER,
                  SENSOR_FAULT_TIME)) {

    countB++;
    printCounts();
  }
}

// Yaya butonlarini kontrol et
void checkButtons() {

  bool pressed1 = updateInput(
    button1,
    BUTTON_FILTER,
    BUTTON_FAULT_TIME
  );

  bool pressed2 = updateInput(
    button2,
    BUTTON_FILTER,
    BUTTON_FAULT_TIME
  );

  if (pressed1 || pressed2) {

    if (state != PED_WALK &&
        state != SAFE_RED &&
        !pedRequest) {

      pedRequest = true;
      Serial.println("YAYA GECIS TALEBI ALINDI");
    }
  }
}

// Butun lambalari guvenli konuma getir
void allRed() {

  digitalWrite(A_GREEN, LOW);
  digitalWrite(B_GREEN, LOW);
  digitalWrite(PED_GREEN, LOW);

  digitalWrite(A_YELLOW, LOW);
  digitalWrite(B_YELLOW, LOW);

  digitalWrite(A_RED, HIGH);
  digitalWrite(B_RED, HIGH);
  digitalWrite(PED_RED, HIGH);
}

// FSM durumunu degistir
void setState(State newState) {

  allRed();

  state = newState;

  switch (state) {

    case A_GO:
      digitalWrite(A_RED, LOW);
      digitalWrite(A_GREEN, HIGH);
      break;

    case A_WAIT:
      digitalWrite(A_RED, LOW);
      digitalWrite(A_YELLOW, HIGH);
      break;

    case B_GO:
      digitalWrite(B_RED, LOW);
      digitalWrite(B_GREEN, HIGH);
      break;

    case B_WAIT:
      digitalWrite(B_RED, LOW);
      digitalWrite(B_YELLOW, HIGH);
      break;

    case PED_WALK:
      pedRequest = false;
      digitalWrite(PED_RED, LOW);
      digitalWrite(PED_GREEN, HIGH);
      break;

    default:
      break;
  }

  stateStart = millis();

  Serial.print("DURUM: ");
  Serial.println(stateName(state));
}

// Guvenlik kontrolu
void checkSafety() {

  bool aGreen = digitalRead(A_GREEN) == HIGH;
  bool bGreen = digitalRead(B_GREEN) == HIGH;
  bool pGreen = digitalRead(PED_GREEN) == HIGH;

  bool aRed = digitalRead(A_RED) == HIGH;
  bool bRed = digitalRead(B_RED) == HIGH;
  bool pRed = digitalRead(PED_RED) == HIGH;

  bool aYellow = digitalRead(A_YELLOW) == HIGH;
  bool bYellow = digitalRead(B_YELLOW) == HIGH;

  bool conflict =
    (aGreen && bGreen) ||
    (aGreen && pGreen) ||
    (bGreen && pGreen) ||
    (aGreen && (!bRed || !pRed || aRed || aYellow)) ||
    (bGreen && (!aRed || !pRed || bRed || bYellow)) ||
    (pGreen && (!aRed || !bRed || pRed ||
                aYellow || bYellow));

  if (conflict && !safetyFault) {

    safetyFault = true;

    setState(SAFE_RED);

    Serial.println("GUVENLIK HATASI!");
  }
}

// FSM trafik kontrolu
// Aktif durumun suresi (mevcut adaptif kural korunur)
unsigned long stateDuration() {
  int greenA = GREEN_TIME;
  int greenB = GREEN_TIME;

  bool sensorFault =
    sensorA.fault || sensorB.fault;

  // Ariza varsa sabit sureye don
  if (!pedRequest && !sensorFault) {

    if (sensorA.stable && !sensorB.stable) {
      greenA = MAX_GREEN_TIME;
    }

    if (sensorB.stable && !sensorA.stable) {
      greenB = MAX_GREEN_TIME;
    }
  }

  switch (state) {
    case A_GO: return greenA;
    case B_GO: return greenB;
    case A_WAIT: case B_WAIT: return YELLOW_TIME;
    case PED_WALK: return PED_TIME;
    case SAFE_RED: return 0;
    default: return RED_TIME;
  }
}

void updateTraffic() {

  unsigned long elapsed = millis() - stateStart;

  unsigned long duration = stateDuration();

  switch (state) {

    case START_RED:

      if (elapsed >= RED_TIME) {
        setState(A_GO);
      }
      break;

    case A_GO:

      if (elapsed >= duration) {
        setState(A_WAIT);
      }
      break;

    case A_WAIT:

      if (elapsed >= YELLOW_TIME) {
        setState(RED_AFTER_A);
      }
      break;

    case RED_AFTER_A:

      if (elapsed >= RED_TIME) {

        if (pedRequest) {
          nextState = B_GO;
          setState(PED_WALK);
        } else {
          setState(B_GO);
        }
      }
      break;

    case B_GO:

      if (elapsed >= duration) {
        setState(B_WAIT);
      }
      break;

    case B_WAIT:

      if (elapsed >= YELLOW_TIME) {
        setState(RED_AFTER_B);
      }
      break;

    case RED_AFTER_B:

      if (elapsed >= RED_TIME) {

        if (pedRequest) {
          nextState = A_GO;
          setState(PED_WALK);
        } else {
          setState(A_GO);
        }
      }
      break;

    case PED_WALK:

      if (elapsed >= PED_TIME) {
        setState(RED_AFTER_PED);
      }
      break;

    case RED_AFTER_PED:

      if (elapsed >= RED_TIME) {
        setState(nextState);
      }
      break;

    case SAFE_RED:

      allRed();
      break;
  }
}

// MQTT icin sistem bilgilerini kuyruga aktar
void createReport() {

  unsigned long duration = stateDuration();
  unsigned long elapsed = millis() - stateStart;
  unsigned long remaining = elapsed < duration ? duration - elapsed : 0;

  Report report = {
    countA,
    countB,
    state,
    sensorA.fault,
    sensorB.fault,
    button1.fault,
    button2.fault,
    safetyFault,
    pedRequest,
    remaining
  };

  xQueueOverwrite(reportQueue, &report);
}

// FreeRTOS trafik kontrol gorevi
void trafficTask(void *parameter) {

  uint8_t signal;

  while (true) {

    if (xQueueReceive(
          timerQueue,
          &signal,
          portMAX_DELAY
        ) == pdTRUE) {

      checkSensors();
      checkButtons();

      checkSafety();
      updateTraffic();
      checkSafety();

      createReport();
    }
  }
}

// FreeRTOS MQTT gorevi
void mqttTask(void *parameter) {

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);

  mqtt.setServer(mqttServer, 1883);
  mqtt.setSocketTimeout(2);
  mqtt.setBufferSize(512);

  char clientId[40];
  char topic[80];

  snprintf(
    clientId,
    sizeof(clientId),
    "kavsak-%llx-%lx",
    (unsigned long long)ESP.getEfuseMac(),
    (unsigned long)esp_random()
  );

  snprintf(
    topic,
    sizeof(topic),
    "student/traffic/%s/status",
    clientId
  );

  unsigned long lastConnect = 0;
  unsigned long lastPublish = 0;

  Serial.print("MQTT TOPIC: ");
  Serial.println(topic);

  Report report;

  while (true) {

    unsigned long now = millis();

    if (WiFi.status() == WL_CONNECTED) {

      if (!mqtt.connected() &&
          now - lastConnect >= 5000) {

        lastConnect = now;

        Serial.println("MQTT baglaniliyor...");

        if (mqtt.connect(clientId)) {
          Serial.println("MQTT BAGLANDI");
        } else {
          Serial.printf(
            "MQTT HATASI: %d\n",
            mqtt.state()
          );
        }
      }

      if (mqtt.connected()) {

        mqtt.loop();

        if (now - lastPublish >= 1000) {

          lastPublish = now;

          if (xQueuePeek(
                reportQueue,
                &report,
                0
              ) == pdTRUE) {

            char message[400];

            snprintf(
              message,
              sizeof(message),
              "{\"countA\":%lu,"
              "\"countB\":%lu,"
              "\"state\":\"%s\","
              "\"sensorAFault\":%s,"
              "\"sensorBFault\":%s,"
              "\"button1Fault\":%s,"
              "\"button2Fault\":%s,"
              "\"safetyFault\":%s,"
              "\"pedRequest\":%s}",

              report.countA,
              report.countB,
              stateName(report.state),

              report.sensorAFault ?
                "true" : "false",

              report.sensorBFault ?
                "true" : "false",

              report.button1Fault ?
                "true" : "false",

              report.button2Fault ?
                "true" : "false",

              report.safetyFault ?
                "true" : "false",

              report.pedRequest ?
                "true" : "false"
            );

            if (mqtt.publish(topic, message)) {

              Serial.print("MQTT: ");
              Serial.println(message);

            } else {

              Serial.println("MQTT GONDERIM HATASI");
            }
          }
        }
      }

    } else if (now - lastConnect >= 5000) {

      lastConnect = now;

      WiFi.reconnect();
      Serial.println("Wi-Fi tekrar baglaniliyor...");
    }

    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

// OLED gorevi: trafik cikislarina dokunmaz.
void oledTask(void *parameter) {
  if (!Wire.begin(OLED_SDA, OLED_SCL)) {
    Serial.println("OLED I2C HATASI");
    vTaskDelete(NULL);
    return;
  }
  Wire.setTimeOut(50);
  Wire.beginTransmission(0x3C);
  if (Wire.endTransmission() != 0 ||
      !display.begin(SSD1306_SWITCHCAPVCC, 0x3C, true, false)) {
    Serial.println("OLED BASLATILAMADI");
    vTaskDelete(NULL);
    return;
  }
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setTextWrap(false);
  Report report;
  while (true) {
    if (xQueuePeek(reportQueue, &report, 0) == pdTRUE) {
      display.clearDisplay();
      display.setCursor(0, 0);
      display.println("ADAPTIVE TRAFFIC");
      display.println(stateName(report.state));
      if (report.safetyFault) {
        display.println("Time: --");
      } else {
        display.printf("Time left: %lu sn\n", (report.remainingMs + 999UL) / 1000UL);
      }
      display.printf("A: %lu\n", report.countA);
      display.printf("B: %lu\n", report.countB);
      display.printf("Pedestrian: %s\n", report.state == PED_WALK ? "CROSSING" :
                     (report.pedRequest ? "WAITING" : "NONE"));
      if (report.safetyFault) display.println("FAULT: SAFETY");
      else if (report.sensorAFault || report.sensorBFault) display.println("FAULT: SENSOR");
      else if (report.button1Fault || report.button2Fault) display.println("FAULT: BUTTON");
      else display.println("System: OK");
      display.display();
    }
    vTaskDelay(pdMS_TO_TICKS(250));
  }
}

void setup() {

  Serial.begin(115200);

  // Lamba cikislari
  pinMode(A_RED, OUTPUT);
  pinMode(A_YELLOW, OUTPUT);
  pinMode(A_GREEN, OUTPUT);

  pinMode(B_RED, OUTPUT);
  pinMode(B_YELLOW, OUTPUT);
  pinMode(B_GREEN, OUTPUT);

  pinMode(PED_RED, OUTPUT);
  pinMode(PED_GREEN, OUTPUT);

  allRed();

  // Sensorler ve butonlar
  initInput(sensorA);
  initInput(sensorB);
  initInput(button1);
  initInput(button2);

  setState(START_RED);

  // FreeRTOS kuyruklari
  timerQueue = xQueueCreate(
    1,
    sizeof(uint8_t)
  );

  reportQueue = xQueueCreate(
    1,
    sizeof(Report)
  );

  if (timerQueue == NULL ||
      reportQueue == NULL) {

    allRed();
    Serial.println("QUEUE HATASI");
    return;
  }

  // Trafik kontrol gorevi
  if (xTaskCreate(
        trafficTask,
        "TrafficTask",
        4096,
        NULL,
        2,
        NULL
      ) != pdPASS) {

    allRed();
    Serial.println("TRAFFIC TASK HATASI");
    return;
  }

  // Donanimsal timer
  timer = timerBegin(1000000);

  if (timer == NULL) {

    allRed();
    Serial.println("TIMER HATASI");
    return;
  }

  timerAttachInterrupt(timer, &onTimer);

  timerAlarm(timer, 20000, true, 0);

  // MQTT haberlesme gorevi
  if (xTaskCreate(
        mqttTask,
        "MQTTTask",
        6144,
        NULL,
        1,
        NULL
      ) != pdPASS) {

    Serial.println("MQTT TASK HATASI");
  }

  if (xTaskCreate(oledTask, "OLEDTask", 4096, NULL, 1, NULL) != pdPASS) {
    Serial.println("OLED TASK HATASI");
  }

  Serial.println("SISTEM BASLATILDI");
  Serial.println("FreeRTOS AKTIF");
  Serial.println("Hardware Timer AKTIF");

  printCounts();
}

void loop() {

  vTaskDelay(pdMS_TO_TICKS(1000));
}
