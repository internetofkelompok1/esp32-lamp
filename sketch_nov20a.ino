#include <WiFi.h>
#include <WebServer.h>
#include <PubSubClient.h>
#include <BluetoothSerial.h>
#include <ArduinoJson.h>

// ===================== KONFIGURASI WIFI & ADAFRUIT IO =====================
const char* ssid        = "him";
const char* password    = "agaradakara";
const char* mqtt_server = "io.adafruit.com";
const int   mqtt_port   = 1883;
const char* aio_user    = "agara";
const char* aio_key     = "aio_FSgH18h3cb8nva6CzdD0XCdsB6ZM";

// ===================== TOPIK MQTT (SESUAIKAN USERNAME) =====================
const char* feed_lamp1  = "agara/feeds/lamp-1";
const char* feed_lamp2  = "agara/feeds/lamp-2";
const char* feed_lamp3  = "agara/feeds/lamp-3";

// ===================== PIN RELAY (ACTIVE LOW) =====================
#define PIN_LAMP_1 26
#define PIN_LAMP_2 27
#define PIN_LAMP_3 14

const int NUM_LAMPS = 3;
const int RELAY_PINS[NUM_LAMPS] = {PIN_LAMP_1, PIN_LAMP_2, PIN_LAMP_3};
const char* FEEDS[NUM_LAMPS] = {feed_lamp1, feed_lamp2, feed_lamp3};

bool lampStates[NUM_LAMPS] = {false, false, false}; // false = OFF, true = ON

// ===================== OBJEK KONEKSI =====================
WiFiClient espClient;
PubSubClient client(espClient);
WebServer httpServer(80);
BluetoothSerial SerialBT;

unsigned long lastMqttReconnectAttempt = 0;

// ===================== FUNGSI KONTROL & SINKRONISASI =====================
void writeRelayPin(int index, bool isOn) {
  // Active LOW: ON ("1") -> LOW, OFF ("0") -> HIGH
  digitalWrite(RELAY_PINS[index], isOn ? LOW : HIGH);
}

void publishLampToMqtt(int index, bool isOn) {
  if (!client.connected()) return;
  const char* payload = isOn ? "1" : "0";
  client.publish(FEEDS[index], payload, true);
}

void setLampState(int index, bool isOn, const char* source, bool syncMqtt = true) {
  if (index < 0 || index >= NUM_LAMPS) return;

  bool changed = (lampStates[index] != isOn);
  lampStates[index] = isOn;
  writeRelayPin(index, isOn);

  if (syncMqtt && changed) {
    publishLampToMqtt(index, isOn);
  }

  Serial.printf("[Lampu %d] -> %s (via %s)\n", index + 1, isOn ? "ON" : "OFF", source);
}

bool parseStateValue(const String& raw) {
  String val = raw;
  val.trim();
  val.toUpperCase();
  return (val == "1" || val == "ON" || val == "TRUE" || val == "HIGH");
}

String buildStatusJson() {
  StaticJsonDocument<256> doc;
  doc["ip"] = WiFi.localIP().toString();
  doc["mqtt_connected"] = client.connected();
  JsonArray lamps = doc.createNestedArray("lamps");
  for (int i = 0; i < NUM_LAMPS; i++) {
    JsonObject obj = lamps.createNestedObject();
    obj["id"] = i + 1;
    obj["state"] = lampStates[i] ? 1 : 0;
    obj["status"] = lampStates[i] ? "ON" : "OFF";
  }
  String output;
  serializeJson(doc, output);
  return output;
}

// ===================== CALLBACK MQTT ADAFRUIT IO =====================
void callback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  message.trim();

  Serial.print("Pesan dari [");
  Serial.print(topic);
  Serial.print("]: ");
  Serial.println(message);

  bool isOn = parseStateValue(message);
  String t = String(topic);

  // syncMqtt = false agar tidak loop publish balik ke feed yang sama
  if (t == feed_lamp1) {
    setLampState(0, isOn, "Adafruit MQTT", false);
  } else if (t == feed_lamp2) {
    setLampState(1, isOn, "Adafruit MQTT", false);
  } else if (t == feed_lamp3) {
    setLampState(2, isOn, "Adafruit MQTT", false);
  }
}

bool reconnectMqtt() {
  if (WiFi.status() != WL_CONNECTED) return false;

  String clientId = "ESP32-" + String(random(0xffff), HEX);
  if (client.connect(clientId.c_str(), aio_user, aio_key)) {
    Serial.println("Terhubung ke Adafruit IO MQTT!");
    client.subscribe(feed_lamp1);
    client.subscribe(feed_lamp2);
    client.subscribe(feed_lamp3);
    return true;
  } else {
    Serial.printf("Gagal konek MQTT, rc=%d\n", client.state());
    return false;
  }
}

// ===================== HANDLER HTTP (APLIKASI WI-FI LOKAL) =====================
void handleCorsHeaders() {
  httpServer.sendHeader("Access-Control-Allow-Origin", "*");
  httpServer.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  httpServer.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

void handleOptions() {
  handleCorsHeaders();
  httpServer.send(204);
}

void handleGetStatus() {
  handleCorsHeaders();
  httpServer.send(200, "application/json", buildStatusJson());
}

// Mendukung: GET /lamp?ch=1&state=1  atau  POST /lamp dengan body JSON {"ch":1,"state":1}
void handleSetLamp() {
  handleCorsHeaders();

  int ch = 0;
  bool hasState = false;
  bool stateVal = false;

  if (httpServer.hasArg("ch") && httpServer.hasArg("state")) {
    ch = httpServer.arg("ch").toInt();
    stateVal = parseStateValue(httpServer.arg("state"));
    hasState = true;
  } else if (httpServer.hasArg("plain")) {
    StaticJsonDocument<192> doc;
    DeserializationError err = deserializeJson(doc, httpServer.arg("plain"));
    if (!err) {
      ch = doc["ch"] | 0;
      if (doc.containsKey("state")) {
        if (doc["state"].is<const char*>()) {
          stateVal = parseStateValue(String(doc["state"].as<const char*>()));
        } else {
          stateVal = (doc["state"].as<int>() != 0);
        }
        hasState = true;
      }
    }
  }

  if (ch >= 1 && ch <= NUM_LAMPS && hasState) {
    setLampState(ch - 1, stateVal, "Wi-Fi Local API", true);
    httpServer.send(200, "application/json", buildStatusJson());
  } else {
    httpServer.send(400, "application/json", "{\"error\":\"Gunakan ch (1..3) dan state (0/1 atau ON/OFF)\"}");
  }
}

// ===================== HANDLER BLUETOOTH SERIAL =====================
// Perintah teks via Bluetooth (diakhiri '\n'):
// - "1:1" atau "L1:ON"  -> Lampu 1 ON
// - "1:0" atau "L1:OFF" -> Lampu 1 OFF
// - "ALL:1" / "ALL:0"   -> Semua lampu ON / OFF
// - "STATUS"            -> Kirim JSON status terkini
void handleBluetoothCommands() {
  while (SerialBT.available()) {
    String line = SerialBT.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;

    String upper = line;
    upper.toUpperCase();

    if (upper == "STATUS") {
      SerialBT.println(buildStatusJson());
      continue;
    }

    int colonIdx = line.indexOf(':');
    if (colonIdx > 0) {
      String target = line.substring(0, colonIdx);
      String valStr = line.substring(colonIdx + 1);
      target.trim();
      target.toUpperCase();
      bool isOn = parseStateValue(valStr);

      if (target == "ALL") {
        for (int i = 0; i < NUM_LAMPS; i++) {
          setLampState(i, isOn, "Bluetooth", true);
        }
        SerialBT.println(buildStatusJson());
      } else {
        target.replace("L", "");
        int ch = target.toInt();
        if (ch >= 1 && ch <= NUM_LAMPS) {
          setLampState(ch - 1, isOn, "Bluetooth", true);
          SerialBT.println(buildStatusJson());
        } else {
          SerialBT.println("{\"error\":\"Channel tidak valid (1..3 atau ALL)\"}");
        }
      }
    } else {
      SerialBT.println("{\"error\":\"Format: <1..3|ALL>:<1|0|ON|OFF> atau STATUS\"}");
    }
  }
}

// ===================== SETUP & LOOP =====================
void setup() {
  Serial.begin(115200);
  delay(200);

  for (int i = 0; i < NUM_LAMPS; i++) {
    pinMode(RELAY_PINS[i], OUTPUT);
    writeRelayPin(i, false); // Kondisi awal semua lampu mati (HIGH untuk Active LOW)
  }

  if (!SerialBT.begin("ESP32_Kontrol_Lampu")) {
    Serial.println("[BT] Gagal menginisialisasi Bluetooth!");
  } else {
    Serial.println("[BT] Bluetooth siap: ESP32_Kontrol_Lampu");
  }

  WiFi.begin(ssid, password);
  Serial.print("[Wi-Fi] Menghubungkan ke ");
  Serial.println(ssid);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  Serial.print("[Wi-Fi] Terhubung! IP Lokal: ");
  Serial.println(WiFi.localIP());

  httpServer.on("/status", HTTP_GET, handleGetStatus);
  httpServer.on("/lamp", HTTP_GET, handleSetLamp);
  httpServer.on("/lamp", HTTP_POST, handleSetLamp);
  httpServer.on("/lamp", HTTP_OPTIONS, handleOptions);
  httpServer.begin();
  Serial.println("[HTTP] Server lokal aktif di port 80");

  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(callback);
}

void loop() {
  httpServer.handleClient();
  handleBluetoothCommands();

  if (WiFi.status() == WL_CONNECTED) {
    if (!client.connected()) {
      unsigned long now = millis();
      if (now - lastMqttReconnectAttempt > 3000) {
        lastMqttReconnectAttempt = now;
        reconnectMqtt();
      }
    } else {
      client.loop();
    }
  }
}