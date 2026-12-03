/*
 * Flame sensor node
 *
 * Reads a digital flame sensor, debounces the reading, and sends the
 * result to the gateway over ESP-NOW five times a second.
 *
 * Flash this sketch twice: once with NODE_ID 1 (left) and once with
 * NODE_ID 2 (right).
 */

#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>

#define NODE_ID       2     // 1 = left, 2 = right
#define FLAME_DO      4     // flame sensor digital output
#define LED_PIN       2     // onboard LED
#define WIFI_CHANNEL  11    // must match the gateway's channel

// MAC address of the gateway ESP32 (printed by WiFi.macAddress() on the gateway)
uint8_t gatewayMAC[] = { 0x88, 0x13, 0xBF, 0xBD, 0x3B, 0x38 };

// Packet layout must match the gateway exactly
struct Packet {
  uint8_t nodeId;
  uint8_t fire;   // 1 = fire, 0 = clear
};

Packet packet;

const unsigned long SAMPLE_INTERVAL = 50;   // ms between sensor reads
const unsigned long SEND_INTERVAL   = 200;  // ms between packets

// Debounce: 5 reads (250 ms) to confirm a fire, 10 reads (500 ms) to clear it
const int FIRE_CONFIRM_COUNT  = 5;
const int CLEAR_CONFIRM_COUNT = 10;

bool confirmedFire = false;
bool espNowReady   = false;

int fireCount  = 0;
int clearCount = 0;

unsigned long lastSample = 0;
unsigned long lastSend   = 0;

void setup() {
  Serial.begin(115200);

  pinMode(FLAME_DO, INPUT);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();

  if (esp_wifi_set_channel(WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
    Serial.println("Wi-Fi channel setup failed!");
    return;
  }

  Serial.print("Node MAC: ");
  Serial.println(WiFi.macAddress());

  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW initialization failed!");
    return;
  }

  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, gatewayMAC, 6);
  peerInfo.channel = WIFI_CHANNEL;
  peerInfo.encrypt = false;

  if (esp_now_add_peer(&peerInfo) != ESP_OK) {
    Serial.println("Gateway connection setup failed!");
    return;
  }

  espNowReady = true;

  Serial.println("--------------------");
  Serial.println(NODE_ID == 1 ? "LEFT NODE" : "RIGHT NODE");
  Serial.println("System Ready");
  Serial.println("Monitoring for fire...");
  Serial.println("--------------------");
}

void loop() {
  if (!espNowReady) {
    delay(100);
    return;
  }

  unsigned long now = millis();

  // Sample the sensor
  if (now - lastSample >= SAMPLE_INTERVAL) {
    lastSample = now;

    // Most flame sensor modules pull DO low when they see a flame
    bool rawFire = (digitalRead(FLAME_DO) == LOW);

    if (rawFire) {
      fireCount++;
      clearCount = 0;
      if (fireCount >= FIRE_CONFIRM_COUNT) confirmedFire = true;
    } else {
      clearCount++;
      fireCount = 0;
      if (clearCount >= CLEAR_CONFIRM_COUNT) confirmedFire = false;
    }

    digitalWrite(LED_PIN, confirmedFire ? HIGH : LOW);
  }

  // Report to the gateway
  if (now - lastSend >= SEND_INTERVAL) {
    lastSend = now;

    packet.nodeId = NODE_ID;
    packet.fire   = confirmedFire ? 1 : 0;

    esp_err_t result = esp_now_send(gatewayMAC, (uint8_t *)&packet, sizeof(packet));

    Serial.println("--------------------");
    Serial.println(NODE_ID == 1 ? "LEFT NODE" : "RIGHT NODE");
    Serial.println(confirmedFire ? "Fire: DETECTED!" : "Fire: NOT DETECTED");
    Serial.println(result == ESP_OK ? "Status sent to Gateway." : "Send failed!");
  }
}
