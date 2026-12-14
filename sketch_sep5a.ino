#include <WiFi.h>
#include <time.h>
#include <sys/time.h>
#include <lwip/dns.h>
#include <Firebase_ESP_Client.h>
#include <DHT.h>

#include "addons/TokenHelper.h"
#include "addons/RTDBHelper.h"

// ==================================================
// WIFI CONFIGURATION
// ==================================================
#define WIFI_SSID       "abdulsalam"
#define WIFI_PASSWORD   "12345678"

// ==================================================
// FIREBASE CONFIGURATION
// ==================================================
#define API_KEY         "AIzaSyAFLcWxWQbo51p3zRZ52whwtBgJkLBeWiQ"
#define DATABASE_URL    "https://esp32-a7439-default-rtdb.firebaseio.com"

#define USER_EMAIL      "admin@iot.com"
#define USER_PASSWORD   "password123"

// ==================================================
// HARDWARE
// ==================================================
#define DHTPIN          4
#define DHTTYPE         DHT11
#define LED_PIN         2

DHT dht(DHTPIN, DHTTYPE);

FirebaseData fbdo;
FirebaseAuth auth;
FirebaseConfig config;

// ==================================================
// TIMING
// ==================================================
const unsigned long WIFI_TIMEOUT       = 20000;
const unsigned long NTP_TIMEOUT        = 10000;
const unsigned long NTP_RETRY_INTERVAL = 10000;
const unsigned long SEND_INTERVAL      = 5000;

// Batas minimum waktu valid (1 Jan 2024)
const time_t MIN_VALID_TIME = 1704067200;

unsigned long lastSendTime = 0;
unsigned long lastNtpRetry = 0;

bool firebaseStarted = false;
bool ntpReady = false;

// ==================================================
// WIFI CONNECTION & DNS CONFIGURATION
// ==================================================
bool connectWiFi() {
    if (WiFi.status() == WL_CONNECTED) {
        return true;
    }

    Serial.printf("[WiFi] Connecting to %s", WIFI_SSID);

    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_TIMEOUT) {
        delay(250);
        Serial.print(".");
    }

    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("\n[WiFi] Connected!");
        Serial.print("[WiFi] IP: ");
        Serial.println(WiFi.localIP());
        Serial.print("[WiFi] Gateway: ");
        Serial.println(WiFi.gatewayIP());

        // Atur DNS Publik (Google 8.8.8.8 & Cloudflare 1.1.1.1)
        // Mencegah DNS Hotspot/Router gagal me-resolve domain (Server IP: 0.0.0.0)
        ip_addr_t dns1, dns2;
        IP_ADDR4(&dns1, 8, 8, 8, 8);
        IP_ADDR4(&dns2, 1, 1, 1, 1);
        dns_setserver(0, &dns1);
        dns_setserver(1, &dns2);

        Serial.print("[WiFi] DNS Server 1: ");
        Serial.println(WiFi.dnsIP(0));
        Serial.print("[WiFi] DNS Server 2: ");
        Serial.println(WiFi.dnsIP(1));
        return true;
    }

    Serial.println("\n[WiFi] Connection failed.");
    return false;
}

// ==================================================
// FALLBACK TIME SYNC VIA HTTP (Port 80)
// Sangat berguna jika port UDP 123 diblokir oleh ISP / Provider
// ==================================================
bool syncTimeHTTP() {
    Serial.println("[HTTP-Time] Mencoba sinkronisasi waktu via HTTP (Port 80)...");
    WiFiClient client;
    client.setTimeout(4000);

    // Konek ke google.com port 80 (atau direct IP Google jika DNS bermasalah)
    if (!client.connect("google.com", 80)) {
        if (!client.connect(IPAddress(142, 250, 190, 46), 80)) {
            Serial.println("[HTTP-Time] Gagal terhubung ke web server.");
            return false;
        }
    }

    client.print("HEAD / HTTP/1.1\r\nHost: google.com\r\nUser-Agent: ESP32\r\nConnection: close\r\n\r\n");

    unsigned long start = millis();
    while (!client.available() && millis() - start < 3000) {
        delay(50);
    }

    String dateLine = "";
    while (client.available()) {
        String line = client.readStringUntil('\n');
        line.trim();
        if (line.startsWith("Date:") || line.startsWith("date:")) {
            dateLine = line.substring(5);
            dateLine.trim();
            break;
        }
        if (line.length() == 0) break;
    }
    client.stop();

    if (dateLine.length() > 0) {
        Serial.printf("[HTTP-Time] Header server: %s\n", dateLine.c_str());
        struct tm tm;
        // Format standar header Date: "Sat, 17 Oct 2026 13:30:00 GMT"
        if (strptime(dateLine.c_str(), "%a, %d %b %Y %H:%M:%S", &tm) != NULL) {
            time_t epoch = mktime(&tm);
            // Tambahkan selisih zona waktu WIB (UTC+7)
            epoch += (7 * 3600);
            if (epoch >= MIN_VALID_TIME) {
                struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
                settimeofday(&tv, NULL);
                Serial.printf("[HTTP-Time] Jam berhasil disinkronkan via HTTP! (Epoch: %ld)\n", (long)epoch);
                return true;
            }
        }
    }
    return false;
}

// ==================================================
// NTP TIME SYNCHRONIZATION
// WIB = UTC+7
// Menggunakan IP Anycast NTP langsung agar kebal terhadap masalah DNS!
// ==================================================
bool syncTime() {
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("[NTP] WiFi is disconnected.");
        return false;
    }

    Serial.println("[NTP] Starting synchronization...");

    // Gunakan IP Anycast NTP Google (216.239.35.0) dan Cloudflare (162.159.200.1)
    // sehingga NTP TIDAK PERLU DNS LOOKUP dan tidak akan 0.0.0.0!
    configTime(
        7 * 3600,
        0,
        "216.239.35.0",   // time.google.com direct IP
        "162.159.200.1",  // time.cloudflare.com direct IP
        "pool.ntp.org"    // Fallback domain
    );

    // Verifikasi DNS lookup
    IPAddress serverIP;
    Serial.println("[DNS] Testing lookup time.google.com...");
    if (WiFi.hostByName("time.google.com", serverIP) && serverIP != IPAddress(0, 0, 0, 0)) {
        Serial.print("[DNS] Resolved time.google.com -> ");
        Serial.println(serverIP);
    } else {
        Serial.println("[DNS] Lookup time.google.com 0.0.0.0. Jangan khawatir, NTP berjalan via IP langsung (216.239.35.0)!");
    }

    unsigned long start = millis();
    while (millis() - start < NTP_TIMEOUT) {
        if (WiFi.status() != WL_CONNECTED) {
            Serial.println("[NTP] WiFi disconnected.");
            return false;
        }

        time_t now = time(nullptr);
        if (now >= MIN_VALID_TIME) {
            struct tm timeInfo;
            if (getLocalTime(&timeInfo, 1000)) {
                Serial.println("[NTP] Synchronization successful!");
                Serial.printf(
                    "[NTP] WIB: %04d-%02d-%02d %02d:%02d:%02d\n",
                    timeInfo.tm_year + 1900,
                    timeInfo.tm_mon + 1,
                    timeInfo.tm_mday,
                    timeInfo.tm_hour,
                    timeInfo.tm_min,
                    timeInfo.tm_sec
                );
                return true;
            }
        }

        Serial.print(".");
        delay(250);
    }

    Serial.println("\n[NTP] UDP port 123 timeout. Mencoba fallback via HTTP...");
    // Jika UDP 123 diblokir provider seluler / WiFi kampus, pakai HTTP
    if (syncTimeHTTP()) {
        return true;
    }

    Serial.println("[NTP] Gagal menyinkronkan waktu. Periksa koneksi internet.");
    return false;
}

// ==================================================
// FIREBASE INITIALIZATION
// ==================================================
void startFirebase() {
    if (firebaseStarted || !ntpReady) {
        return;
    }

    Serial.println("[Firebase] Configuring Firebase...");

    config.api_key = API_KEY;
    config.database_url = DATABASE_URL;

    auth.user.email = USER_EMAIL;
    auth.user.password = USER_PASSWORD;

    config.token_status_callback = tokenStatusCallback;

    fbdo.setResponseSize(4096);
    fbdo.setBSSLBufferSize(4096, 1024);

    Firebase.reconnectWiFi(true);
    Firebase.begin(&config, &auth);

    firebaseStarted = true;

    Serial.println("[Firebase] Client initialized.");
    Serial.println("[Firebase] Waiting for authentication...");
}

// ==================================================
// DHT11 SENSOR UPLOAD
// ==================================================
void sensorUpdate() {
    float humidity = dht.readHumidity();
    float temperature = dht.readTemperature();

    if (isnan(humidity) || isnan(temperature)) {
        Serial.println("[DHT] Failed to read sensor.");
        return;
    }

    Serial.println("----------------------------------------");
    Serial.printf(
        "[DHT] Temperature: %.1f C | Humidity: %.1f%%\n",
        temperature,
        humidity
    );

    if (Firebase.RTDB.setFloat(&fbdo, "/esiot-db/sensor/suhu", temperature)) {
        Serial.println("[Firebase] Temperature uploaded.");
    } else {
        Serial.printf(
            "[Firebase] Temperature error: %s\n",
            fbdo.errorReason().c_str()
        );
    }

    if (Firebase.RTDB.setFloat(&fbdo, "/esiot-db/sensor/kelembapan", humidity)) {
        Serial.println("[Firebase] Humidity uploaded.");
    } else {
        Serial.printf(
            "[Firebase] Humidity error: %s\n",
            fbdo.errorReason().c_str()
        );
    }
}

// ==================================================
// LED CONTROL FROM FIREBASE
// 0 = OFF
// 1 = ON
// ==================================================
void checkLED() {
    if (Firebase.RTDB.getInt(&fbdo, "/esiot-db/kontrol/led")) {
        int ledStatus = fbdo.intData();
        Serial.printf(
            "[LED] Database: %d -> %s\n",
            ledStatus,
            ledStatus == 1 ? "ON" : "OFF"
        );
        digitalWrite(LED_PIN, ledStatus == 1 ? HIGH : LOW);
    } else {
        Serial.printf(
            "[Firebase] LED read error: %s\n",
            fbdo.errorReason().c_str()
        );
    }
}

// ==================================================
// SETUP
// ==================================================
void setup() {
    Serial.begin(115200);
    delay(1000);

    Serial.println();
    Serial.println("========================================");
    Serial.println(" ESP32 IoT - DHT11 + Firebase RTDB");
    Serial.println("========================================");

    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);

    dht.begin();

    // 1. Connect WiFi
    if (!connectWiFi()) {
        Serial.println("[System] Restarting in 5 seconds...");
        delay(5000);
        ESP.restart();
    }

    // 2. Synchronize time before Firebase TLS
    ntpReady = syncTime();
    lastNtpRetry = millis();

    // 3. Only start Firebase with valid time
    if (ntpReady) {
        startFirebase();
    } else {
        Serial.println("[System] Firebase deferred until time is synchronized.");
    }

    Serial.println("[System] Setup complete.");
}

// ==================================================
// MAIN LOOP
// ==================================================
void loop() {
    // 1. Reconnect WiFi if disconnected
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("[WiFi] Connection lost. Reconnecting...");
        if (!connectWiFi()) {
            delay(1000);
            return;
        }
        if (time(nullptr) < MIN_VALID_TIME) {
            ntpReady = false;
        }
    }

    // 2. Retry NTP periodically until successful
    if (!ntpReady && millis() - lastNtpRetry >= NTP_RETRY_INTERVAL) {
        lastNtpRetry = millis();
        ntpReady = syncTime();
        if (ntpReady && !firebaseStarted) {
            startFirebase();
        }
    }

    // 3. Wait for valid time before Firebase operations
    if (!ntpReady || !firebaseStarted) {
        delay(10);
        return;
    }

    // 4. Upload sensor data and read LED status
    if (Firebase.ready() &&
        (lastSendTime == 0 || millis() - lastSendTime >= SEND_INTERVAL)) {
        lastSendTime = millis();
        sensorUpdate();
        checkLED();
    }

    delay(1);
}
