#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <NimBLEDevice.h>
#include "SinricPro.h"
#include "SinricProSwitch.h"
#include "Adafruit_MQTT.h"
#include "Adafruit_MQTT_Client.h"

// Ubah ke true hanya jika memakai hotspot pribadi (matikan di jaringan ramai agar hemat RAM)
#define ENABLE_MDNS false
#if ENABLE_MDNS
#include <ESPmDNS.h>
#endif

// 1. Konfigurasi WiFi / Hotspot
#define WIFI_SSID "Wifi Magister Terapan"
#define WIFI_PASS ""
#define MDNS_HOSTNAME "esp32-lamp"

// 2. Konfigurasi Sinric Pro
#define SINRIC_APP_KEY "045ac743-0d0c-41a8-b792-acfeffdc92f5"
#define SINRIC_APP_SECRET "e98b3010-2b6b-4c44-854f-f0e591b6af2e-93280a67-36d0-4ac3-8118-0c165f74968f"
#define SINRIC_DEVICE_ID_1 "6b0d0a5c6d3b5ef5cdd8c98d"
#define SINRIC_DEVICE_ID_2 "6b0d17b96d3b5ef5cdd8de89"
#define SINRIC_DEVICE_ID_3 "6b0d1815814fdde8898047ea"

// 3. Konfigurasi Adafruit IO (MQTT)
#define AIO_SERVER "io.adafruit.com"
#define AIO_SERVERPORT 1883
#define AIO_USERNAME "opungg"
#define AIO_KEY "aio_TLpU143lllucLoPnXqyGnvVe4fwK"
#define AIO_FEED_KEY_1 "lamp"
#define AIO_FEED_KEY_2 "lamp2"
#define AIO_FEED_KEY_3 "lamp3"

// 4. Pin Output Relay & Logika Relay
#define RELAY_1_PIN 4          // Terhubung ke IN1
#define RELAY_2_PIN 16         // Terhubung ke IN2
#define RELAY_3_PIN 17         // Terhubung ke IN3
#define RELAY_ACTIVE_LOW true  // true = ON saat LOW, false = ON saat HIGH

// 5. Konfigurasi BLE
#define BLE_DEVICE_NAME "ESP32-Lamp-Control"
#define BLE_SERVICE_UUID "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define BLE_CMD_CHAR_UUID "beb5483e-36e1-4688-b7f5-ea07361b26a8"
#define BLE_STAT_CHAR_UUID "cba1d466-344c-4be3-ab3f-189f80dd7518"

// --- State Relay ---
const int NUM_LAMPS = 3;
const int RELAY_PINS[NUM_LAMPS] = { RELAY_1_PIN, RELAY_2_PIN, RELAY_3_PIN };
const char *LAMP_LABELS[NUM_LAMPS] = { "Lamp 1", "Lamp 2", "Lamp 3" };
const char *SINRIC_IDS[NUM_LAMPS] = { SINRIC_DEVICE_ID_1, SINRIC_DEVICE_ID_2, SINRIC_DEVICE_ID_3 };
bool lampStates[NUM_LAMPS] = { false, false, false };

// --- Objek WiFi, HTTP Server, MQTT & Publish Adafruit IO ---
WiFiClient client;
WebServer server(80);
Adafruit_MQTT_Client mqtt(&client, AIO_SERVER, AIO_SERVERPORT, AIO_USERNAME, AIO_KEY);

Adafruit_MQTT_Publish feedLamp1 = Adafruit_MQTT_Publish(&mqtt, AIO_USERNAME "/feeds/" AIO_FEED_KEY_1);
Adafruit_MQTT_Publish feedLamp2 = Adafruit_MQTT_Publish(&mqtt, AIO_USERNAME "/feeds/" AIO_FEED_KEY_2);
Adafruit_MQTT_Publish feedLamp3 = Adafruit_MQTT_Publish(&mqtt, AIO_USERNAME "/feeds/" AIO_FEED_KEY_3);
Adafruit_MQTT_Publish *MQTT_FEEDS[NUM_LAMPS] = { &feedLamp1, &feedLamp2, &feedLamp3 };

bool networkServicesStarted = false;
unsigned long lastWiFiAttempt = 0;
unsigned long lastMqttAttempt = 0;
unsigned long lastMqttPing = 0;

// --- Objek NimBLE ---
NimBLEServer *pBleServer = nullptr;
NimBLECharacteristic *pCmdChar = nullptr;
NimBLECharacteristic *pStatChar = nullptr;
bool bleDeviceConnected = false;
bool bleOldDeviceConnected = false;

// Antrean perintah BLE yang aman diproses di loop()
portMUX_TYPE bleMux = portMUX_INITIALIZER_UNLOCKED;
volatile bool blePendingSingle[NUM_LAMPS] = { false, false, false };
volatile bool blePendingSingleState[NUM_LAMPS] = { false, false, false };
volatile bool blePendingStatusRequest = false;

// --- Helper Status JSON ---
String buildStatusJson() {
  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  String ipStr = wifiOk ? WiFi.localIP().toString() : "";
  int rssi = wifiOk ? WiFi.RSSI() : 0;

  String json = "{";
  json += "\"l1\":" + String(lampStates[0] ? 1 : 0) + ",";
  json += "\"l2\":" + String(lampStates[1] ? 1 : 0) + ",";
  json += "\"l3\":" + String(lampStates[2] ? 1 : 0) + ",";
  json += "\"wifi\":" + String(wifiOk ? 1 : 0) + ",";
  json += "\"ip\":\"" + ipStr + "\",";
  json += "\"mqtt\":" + String(mqtt.connected() ? 1 : 0) + ",";
  json += "\"rssi\":" + String(rssi);
  json += "}";
  return json;
}

void notifyBleStatus() {
  if (pStatChar == nullptr) return;
  String json = buildStatusJson();
  pStatChar->setValue(json.c_str());
  if (bleDeviceConnected) {
    pStatChar->notify();
  }
}

// --- Fungsi Kontrol Relay & Sinkronisasi (MQTT, SinricPro, BLE) ---
void setLampState(int index, bool state, bool notifySinric = true, bool notifyBle = true) {
  if (index < 0 || index >= NUM_LAMPS) return;

  lampStates[index] = state;
  uint8_t pinLevel = RELAY_ACTIVE_LOW ? (state ? LOW : HIGH) : (state ? HIGH : LOW);
  digitalWrite(RELAY_PINS[index], pinLevel);
  Serial.printf("[%s] Status: %s\n", LAMP_LABELS[index], state ? "ON" : "OFF");

  if (mqtt.connected()) {
    MQTT_FEEDS[index]->publish(state ? "ON" : "OFF");
  }

  if (notifySinric && networkServicesStarted && WiFi.status() == WL_CONNECTED) {
    SinricProSwitch &mySwitch = SinricPro[SINRIC_IDS[index]];
    mySwitch.sendPowerStateEvent(state);
  }

  if (notifyBle) {
    notifyBleStatus();
  }
}

void setAllLampsState(bool state, bool notifySinric = true) {
  for (int i = 0; i < NUM_LAMPS; i++) {
    setLampState(i, state, notifySinric, false);
  }
  notifyBleStatus();
}

// --- Callback Sinric Pro ---
bool onPowerState1(const String &deviceId, bool &state) {
  setLampState(0, state, false, true);
  return true;
}

bool onPowerState2(const String &deviceId, bool &state) {
  setLampState(1, state, false, true);
  return true;
}

bool onPowerState3(const String &deviceId, bool &state) {
  setLampState(2, state, false, true);
  return true;
}

// --- NimBLE Callbacks (NimBLE-Arduino v2.x) ---
class MyBleServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *pServer, NimBLEConnInfo &connInfo) override {
    bleDeviceConnected = true;
    Serial.println("[BLE] Perangkat terhubung");
  }

  void onDisconnect(NimBLEServer *pServer, NimBLEConnInfo &connInfo, int reason) override {
    bleDeviceConnected = false;
    Serial.println("[BLE] Perangkat terputus");
  }
};

bool parseStateString(String s, bool &outState) {
  s.trim();
  s.toUpperCase();
  if (s == "1" || s == "ON" || s == "TRUE") {
    outState = true;
    return true;
  }
  if (s == "0" || s == "OFF" || s == "FALSE") {
    outState = false;
    return true;
  }
  return false;
}

class MyBleCmdCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *pCharacteristic, NimBLEConnInfo &connInfo) override {
    std::string rxValue = pCharacteristic->getValue();
    String cmd = String(rxValue.c_str());
    cmd.trim();
    if (cmd.length() == 0) return;

    Serial.printf("[BLE] Perintah diterima: %s\n", cmd.c_str());

    String upper = cmd;
    upper.toUpperCase();

    if (upper == "STATUS" || upper == "GET") {
      portENTER_CRITICAL(&bleMux);
      blePendingStatusRequest = true;
      portEXIT_CRITICAL(&bleMux);
      return;
    }

    int sep = upper.indexOf(':');
    if (sep <= 0) return;

    String target = upper.substring(0, sep);
    String val = upper.substring(sep + 1);
    bool newState = false;
    if (!parseStateString(val, newState)) return;

    portENTER_CRITICAL(&bleMux);
    if (target == "ALL" || target == "0") {
      for (int i = 0; i < NUM_LAMPS; i++) {
        blePendingSingle[i] = true;
        blePendingSingleState[i] = newState;
      }
    } else {
      int id = target.toInt();
      if (id >= 1 && id <= NUM_LAMPS) {
        blePendingSingle[id - 1] = true;
        blePendingSingleState[id - 1] = newState;
      }
    }
    portEXIT_CRITICAL(&bleMux);
  }
};

void setupBLE() {
  NimBLEDevice::init(BLE_DEVICE_NAME);
  pBleServer = NimBLEDevice::createServer();
  pBleServer->setCallbacks(new MyBleServerCallbacks());

  NimBLEService *pService = pBleServer->createService(BLE_SERVICE_UUID);

  pCmdChar = pService->createCharacteristic(
    BLE_CMD_CHAR_UUID,
    NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  pCmdChar->setCallbacks(new MyBleCmdCallbacks());

  // NimBLE otomatis membuat descriptor 2902 untuk NOTIFY
  pStatChar = pService->createCharacteristic(
    BLE_STAT_CHAR_UUID,
    NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);

  String initJson = buildStatusJson();
  pStatChar->setValue(initJson.c_str());

  pService->start();

  NimBLEAdvertising *pAdvertising = NimBLEDevice::getAdvertising();
  pAdvertising->setName(BLE_DEVICE_NAME);
  pAdvertising->addServiceUUID(BLE_SERVICE_UUID);
  pAdvertising->enableScanResponse(true);
  NimBLEDevice::startAdvertising();

  Serial.println("[BLE] NimBLE Advertising dimulai: " BLE_DEVICE_NAME);
  Serial.printf("[HEAP] Setelah BLE: %u bytes\n", ESP.getFreeHeap());
}

void processBleCommands() {
  bool localSingle[NUM_LAMPS];
  bool localState[NUM_LAMPS];
  bool localStatusReq = false;

  portENTER_CRITICAL(&bleMux);
  for (int i = 0; i < NUM_LAMPS; i++) {
    localSingle[i] = blePendingSingle[i];
    localState[i] = blePendingSingleState[i];
    blePendingSingle[i] = false;
  }
  localStatusReq = blePendingStatusRequest;
  blePendingStatusRequest = false;
  portEXIT_CRITICAL(&bleMux);

  bool anyChanged = false;
  for (int i = 0; i < NUM_LAMPS; i++) {
    if (localSingle[i]) {
      setLampState(i, localState[i], true, false);
      anyChanged = true;
    }
  }

  if (anyChanged || localStatusReq) {
    notifyBleStatus();
  }

  // Restart advertising saat client disconnect
  if (!bleDeviceConnected && bleOldDeviceConnected) {
    delay(100);
    NimBLEDevice::startAdvertising();
    Serial.println("[BLE] Advertising dimulai ulang");
    bleOldDeviceConnected = bleDeviceConnected;
  }
  if (bleDeviceConnected && !bleOldDeviceConnected) {
    bleOldDeviceConnected = bleDeviceConnected;
    notifyBleStatus();
  }
}

// --- HTTP Server Handlers ---
void sendJsonResponse(int code, const String &json) {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server.send(code, "application/json", json);
}

void handleHttpOptions() {
  sendJsonResponse(204, "");
}

void handleHttpStatus() {
  sendJsonResponse(200, buildStatusJson());
}

void handleHttpRelay() {
  if (!server.hasArg("id") || !server.hasArg("state")) {
    sendJsonResponse(400, "{\"error\":\"Missing id or state parameter\"}");
    return;
  }

  String idArg = server.arg("id");
  idArg.trim();
  idArg.toUpperCase();

  bool newState = false;
  if (!parseStateString(server.arg("state"), newState)) {
    sendJsonResponse(400, "{\"error\":\"Invalid state parameter\"}");
    return;
  }

  if (idArg == "ALL" || idArg == "0") {
    setAllLampsState(newState, true);
  } else {
    int id = idArg.toInt();
    if (id < 1 || id > NUM_LAMPS) {
      sendJsonResponse(400, "{\"error\":\"Invalid id (1-3 or all)\"}");
      return;
    }
    setLampState(id - 1, newState, true, true);
  }

  sendJsonResponse(200, buildStatusJson());
}

void handleHttpToggle() {
  if (!server.hasArg("id")) {
    sendJsonResponse(400, "{\"error\":\"Missing id parameter\"}");
    return;
  }
  int id = server.arg("id").toInt();
  if (id < 1 || id > NUM_LAMPS) {
    sendJsonResponse(400, "{\"error\":\"Invalid id (1-3)\"}");
    return;
  }
  setLampState(id - 1, !lampStates[id - 1], true, true);
  sendJsonResponse(200, buildStatusJson());
}

void setupHttpServer() {
  server.on("/status", HTTP_GET, handleHttpStatus);
  server.on("/status", HTTP_OPTIONS, handleHttpOptions);
  server.on("/relay", HTTP_GET, handleHttpRelay);
  server.on("/relay", HTTP_POST, handleHttpRelay);
  server.on("/relay", HTTP_OPTIONS, handleHttpOptions);
  server.on("/toggle", HTTP_GET, handleHttpToggle);
  server.on("/toggle", HTTP_POST, handleHttpToggle);
  server.on("/toggle", HTTP_OPTIONS, handleHttpOptions);
  server.begin();
  Serial.println("[HTTP] WebServer berjalan di port 80");

#if ENABLE_MDNS
  if (MDNS.begin(MDNS_HOSTNAME)) {
    MDNS.addService("http", "tcp", 80);
    Serial.printf("[mDNS] Aktif di http://%s.local\n", MDNS_HOSTNAME);
  }
#endif
}

void startNetworkServices() {
  if (networkServicesStarted || WiFi.status() != WL_CONNECTED) return;

  // Inisialisasi Sinric Pro untuk 3 Switch
  SinricProSwitch &mySwitch1 = SinricPro[SINRIC_DEVICE_ID_1];
  mySwitch1.onPowerState(onPowerState1);

  SinricProSwitch &mySwitch2 = SinricPro[SINRIC_DEVICE_ID_2];
  mySwitch2.onPowerState(onPowerState2);

  SinricProSwitch &mySwitch3 = SinricPro[SINRIC_DEVICE_ID_3];
  mySwitch3.onPowerState(onPowerState3);

  SinricPro.begin(SINRIC_APP_KEY, SINRIC_APP_SECRET);
  SinricPro.restoreDeviceStates(true);
  Serial.println("[SinricPro] Inisialisasi selesai");

  setupHttpServer();
  networkServicesStarted = true;
  notifyBleStatus();
  Serial.printf("[HEAP] Setelah Network Services: %u bytes\n", ESP.getFreeHeap());
}

// --- Fungsi Koneksi WiFi (Non-blocking di loop) ---
void connectWiFiInitial() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("[WiFi] Menghubungkan");
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 8000) {
    delay(500);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("\n[WiFi] Terhubung! IP: ");
    Serial.println(WiFi.localIP());
    startNetworkServices();
  } else {
    Serial.println("\n[WiFi] Belum terhubung (BLE tetap aktif, retry otomatis di background)");
    lastWiFiAttempt = millis();
  }
}

void maintainWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!networkServicesStarted) {
      Serial.print("[WiFi] Terhubung! IP: ");
      Serial.println(WiFi.localIP());
      startNetworkServices();
    }
    return;
  }

  unsigned long now = millis();
  if (now - lastWiFiAttempt >= 15000) {
    lastWiFiAttempt = now;
    Serial.println("[WiFi] Mencoba menghubungkan ulang...");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }
}

// --- Fungsi Koneksi MQTT Adafruit IO ---
void maintainMQTT() {
  if (WiFi.status() != WL_CONNECTED) return;

  unsigned long now = millis();

  if (mqtt.connected()) {
    mqtt.processPackets(10);
    // Ping berkala setiap 30 detik (tidak spam di setiap loop)
    if (now - lastMqttPing >= 30000) {
      lastMqttPing = now;
      if (!mqtt.ping()) {
        mqtt.disconnect();
      }
    }
    return;
  }

  if (now - lastMqttAttempt < 5000) return;
  lastMqttAttempt = now;

  Serial.print("[Adafruit IO] Menghubungkan ke MQTT... ");
  int8_t ret = mqtt.connect();
  if (ret == 0) {
    Serial.println("Berhasil!");
    lastMqttPing = now;
    notifyBleStatus();
  } else {
    Serial.print("Gagal: ");
    Serial.println(mqtt.connectErrorString(ret));
    mqtt.disconnect();
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("[HEAP] Awal: %u bytes\n", ESP.getFreeHeap());

  for (int i = 0; i < NUM_LAMPS; i++) {
    pinMode(RELAY_PINS[i], OUTPUT);
    uint8_t offLevel = RELAY_ACTIVE_LOW ? HIGH : LOW;
    digitalWrite(RELAY_PINS[i], offLevel);
    lampStates[i] = false;
  }

  // Mulai BLE lebih dulu agar kontrol Bluetooth langsung siap
  setupBLE();

  // Hubungkan WiFi (dengan timeout 8 detik agar tidak memblokir BLE)
  connectWiFiInitial();
  maintainMQTT();
}

void loop() {
  processBleCommands();
  maintainWiFi();

  if (WiFi.status() == WL_CONNECTED && networkServicesStarted) {
    server.handleClient();
    SinricPro.handle();
    maintainMQTT();
  }
}
