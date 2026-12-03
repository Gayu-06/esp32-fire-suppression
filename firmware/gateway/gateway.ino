/*
 * Gateway
 *
 * Listens for flame reports from the two nodes over ESP-NOW, aims the
 * nozzle with a servo, runs the pump through an L298N, and publishes
 * alerts to an MQTT broker so they show up on a phone.
 *
 * Before compiling: copy secrets.example.h to secrets.h and fill it in.
 * Libraries: ESP32Servo, PubSubClient. Board core: ESP32 Arduino 3.x.
 */

#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <ESP32Servo.h>
#include <PubSubClient.h>
#include <string.h>
#include "secrets.h"

// ---------------------------------------------------------------
// Pins and settings
// ---------------------------------------------------------------
#define WIFI_CHANNEL  11      // nodes and hotspot must be on this channel

#define IN1           26      // L298N inputs for the pump
#define IN2           27
#define SERVO_PIN     18

#define NODE1_ANGLE   180     // left
#define CENTER_ANGLE  90
#define NODE2_ANGLE   0       // right

#define TIMEOUT_MS    1000    // a node is "offline" after 1 s of silence
#define STEP_MS       15      // servo moves 1 degree every 15 ms
#define DWELL_MS      3000    // time spent on each side when both are on fire

// ---------------------------------------------------------------
// MQTT
// ---------------------------------------------------------------
const char* MQTT_TOPIC = "fire/alert";

WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

unsigned long lastMqttAttempt = 0;
const unsigned long MQTT_RETRY_MS = 3000;
uint8_t lastPublishedFireMask = 0;   // bit 0 = left, bit 1 = right

void publishAlert(const char* message) {
  if (mqtt.connected() && !mqtt.publish(MQTT_TOPIC, message, false)) {
    Serial.println("MQTT: Alert publish failed");
  }
}

void publishFireDetected(uint8_t mask) {
  if (mask == 1) {
    publishAlert("Fire detected by Node 1 - LEFT");
  } else if (mask == 2) {
    publishAlert("Fire detected by Node 2 - RIGHT");
  } else if (mask == 3) {
    publishAlert("Fire detected by Node 1 - LEFT and Node 2 - RIGHT");
  }
}

// Non-blocking reconnect, tried at most once every MQTT_RETRY_MS
void connectMQTT() {
  if (mqtt.connected() || WiFi.status() != WL_CONNECTED) return;

  unsigned long now = millis();
  if (now - lastMqttAttempt < MQTT_RETRY_MS) return;
  lastMqttAttempt = now;

  String clientId = "FireAlertGateway-";
  clientId += String((uint32_t)ESP.getEfuseMac(), HEX);

  if (mqtt.connect(clientId.c_str(), SECRET_MQTT_USER, SECRET_MQTT_PASSWORD)) {
    Serial.println("MQTT connected");

    // If a fire was active while we were disconnected, send it again
    if (lastPublishedFireMask != 0) {
      publishFireDetected(lastPublishedFireMask);
    }
  }
}

// ---------------------------------------------------------------
// Data from the nodes
// ---------------------------------------------------------------
struct Packet {
  uint8_t nodeId;
  uint8_t fire;
};

// Written in the ESP-NOW callback, read in loop()
volatile bool node1Fire = false;
volatile bool node2Fire = false;
volatile unsigned long node1LastSeen = 0;
volatile unsigned long node2LastSeen = 0;

void OnDataRecv(const esp_now_recv_info_t *info, const uint8_t *incomingData, int len) {
  if (len != sizeof(Packet)) return;

  Packet received;
  memcpy(&received, incomingData, sizeof(received));

  if (received.fire > 1) return;

  unsigned long now = millis();

  if (received.nodeId == 1) {
    node1Fire = (received.fire == 1);
    node1LastSeen = now;
  } else if (received.nodeId == 2) {
    node2Fire = (received.fire == 1);
    node2LastSeen = now;
  }
}

// ---------------------------------------------------------------
// State machine
// ---------------------------------------------------------------
enum State { IDLE, AIMING, SPRAYING };

State state = IDLE;
Servo nozzle;

int currentAngle = CENTER_ANGLE;
int targetAngle  = CENTER_ANGLE;

unsigned long lastStep = 0;
unsigned long targetReachedTime = 0;

bool fireMessagePrinted = false;
bool extinguishedMessagePrinted = false;
bool sprayingMessagePrinted = false;

void pumpOn() {
  digitalWrite(IN1, HIGH);
  digitalWrite(IN2, LOW);
}

void pumpOff() {
  digitalWrite(IN1, LOW);
  digitalWrite(IN2, LOW);
}

void changeState(State newState) {
  if (state == newState) return;
  state = newState;

  // The pump is only ever allowed on in SPRAYING
  if (newState != SPRAYING) pumpOff();

  switch (newState) {
    case IDLE:
      break;

    case AIMING:
      targetReachedTime = 0;
      if (!fireMessagePrinted) {
        Serial.println("------------------------------");
        if (node1Fire) Serial.println("Left Node  : FIRE DETECTED!");
        if (node2Fire) Serial.println("Right Node : FIRE DETECTED!");
        Serial.println("System     : SERVO TURNING");
        Serial.println("Pump       : OFF");
        Serial.println("------------------------------");
        fireMessagePrinted = true;
      }
      break;

    case SPRAYING:
      if (!sprayingMessagePrinted) {
        Serial.println("System     : SPRAYING WATER");
        Serial.println("Pump       : ON");
        publishAlert("WATER SPRAYING - FIRE RESPONSE ACTIVE");
        sprayingMessagePrinted = true;
      }
      break;
  }
}

// Move the servo one degree toward the target, at most every STEP_MS
void moveServo() {
  unsigned long now = millis();
  if (now - lastStep < STEP_MS) return;
  lastStep = now;

  if (currentAngle < targetAngle) {
    nozzle.write(++currentAngle);
  } else if (currentAngle > targetAngle) {
    nozzle.write(--currentAngle);
  }
}

void selectTarget(bool fire1, bool fire2) {
  if (fire1 && !fire2) {
    targetAngle = NODE1_ANGLE;
  } else if (fire2 && !fire1) {
    targetAngle = NODE2_ANGLE;
  } else if (fire1 && fire2) {
    // Both sides: start on the left unless already pointed at one side
    if (targetAngle != NODE1_ANGLE && targetAngle != NODE2_ANGLE) {
      targetAngle = NODE1_ANGLE;
    }
  }
}

void fireExtinguished() {
  pumpOff();

  if (!extinguishedMessagePrinted) {
    Serial.println("==============================");
    Serial.println("FIRE EXTINGUISHED!");
    Serial.println("Area is clear.");
    Serial.println("==============================");
    publishAlert("FIRE EXTINGUISHED! AREA IS CLEAR.");
    extinguishedMessagePrinted = true;
  }

  targetAngle = CENTER_ANGLE;
  fireMessagePrinted = false;
  sprayingMessagePrinted = false;
  lastPublishedFireMask = 0;

  changeState(IDLE);
}

// ---------------------------------------------------------------
// Setup
// ---------------------------------------------------------------
void setup() {
  Serial.begin(115200);

  pinMode(IN1, OUTPUT);
  pinMode(IN2, OUTPUT);
  pumpOff();

  nozzle.setPeriodHertz(50);
  nozzle.attach(SERVO_PIN, 500, 2400);
  nozzle.write(CENTER_ANGLE);

  // Wi-Fi is needed for MQTT; ESP-NOW shares the same radio and channel
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(SECRET_WIFI_SSID, SECRET_WIFI_PASSWORD);

  Serial.println("Connecting to hotspot...");
  unsigned long wifiStart = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 15000) {
    delay(250);
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("Wi-Fi connected. IP: ");
    Serial.println(WiFi.localIP());

    uint8_t channel;
    wifi_second_chan_t secondary;
    if (esp_wifi_get_channel(&channel, &secondary) == ESP_OK) {
      Serial.print("Wi-Fi channel: ");
      Serial.println(channel);
      if (channel != WIFI_CHANNEL) {
        Serial.println("WARNING: Hotspot should use channel 11.");
      }
    }
  } else {
    Serial.println("Wi-Fi unavailable. MQTT will retry.");
  }

  mqtt.setServer(SECRET_MQTT_SERVER, SECRET_MQTT_PORT);
  mqtt.setKeepAlive(15);
  mqtt.setSocketTimeout(3);
  mqtt.setBufferSize(256);

  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW initialization failed");
    pumpOff();
    while (true) delay(1000);
  }

  if (esp_now_register_recv_cb(OnDataRecv) != ESP_OK) {
    Serial.println("ESP-NOW callback registration failed");
    pumpOff();
    while (true) delay(1000);
  }

  Serial.println("ESP-NOW initialized");
  connectMQTT();
  Serial.println("Gateway ready");
}

// ---------------------------------------------------------------
// Main loop
// ---------------------------------------------------------------
void loop() {
  unsigned long now = millis();

  if (WiFi.status() == WL_CONNECTED) {
    if (!mqtt.connected()) connectMQTT();
    else mqtt.loop();
  }

  // Take a snapshot of what the nodes last reported
  bool rawFire1 = node1Fire;
  bool rawFire2 = node2Fire;
  unsigned long seen1 = node1LastSeen;
  unsigned long seen2 = node2LastSeen;

  // A fire only counts if the node has been heard from recently
  bool online1 = seen1 != 0 && now - seen1 <= TIMEOUT_MS;
  bool online2 = seen2 != 0 && now - seen2 <= TIMEOUT_MS;

  bool fire1 = online1 && rawFire1;
  bool fire2 = online2 && rawFire2;
  bool anyFire = fire1 || fire2;

  // Publish a fire alert whenever the set of burning sides changes
  uint8_t fireMask = 0;
  if (fire1) fireMask |= 1;
  if (fire2) fireMask |= 2;

  if (fireMask != 0 && fireMask != lastPublishedFireMask) {
    publishFireDetected(fireMask);
    lastPublishedFireMask = fireMask;
  }

  if (state == IDLE && !anyFire) {
    fireMessagePrinted = false;
  }

  switch (state) {
    case IDLE:
      pumpOff();
      if (anyFire) {
        selectTarget(fire1, fire2);
        extinguishedMessagePrinted = false;
        changeState(AIMING);
      } else {
        targetAngle = CENTER_ANGLE;
        moveServo();
      }
      break;

    case AIMING:
      // Pump stays off until the nozzle is pointing at the fire
      pumpOff();
      if (!anyFire) {
        fireExtinguished();
        break;
      }
      selectTarget(fire1, fire2);
      moveServo();
      if (currentAngle == targetAngle) {
        targetReachedTime = now;
        changeState(SPRAYING);
      }
      break;

    case SPRAYING:
      if (!anyFire) {
        fireExtinguished();
        break;
      }

      pumpOn();

      if (fire1 && !fire2) {
        targetAngle = NODE1_ANGLE;
        targetReachedTime = 0;
      } else if (fire2 && !fire1) {
        targetAngle = NODE2_ANGLE;
        targetReachedTime = 0;
      } else {
        // Both sides burning: hold each side for DWELL_MS, then swap
        if (targetReachedTime == 0 && currentAngle == targetAngle) {
          targetReachedTime = now;
        }
        if (targetReachedTime != 0 && currentAngle == targetAngle &&
            now - targetReachedTime >= DWELL_MS) {
          targetAngle = (targetAngle == NODE1_ANGLE) ? NODE2_ANGLE : NODE1_ANGLE;
          targetReachedTime = 0;
        }
      }

      moveServo();

      if (currentAngle == targetAngle && targetReachedTime == 0) {
        targetReachedTime = now;
      }
      break;
  }
}
