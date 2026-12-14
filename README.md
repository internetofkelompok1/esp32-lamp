# esp32-lamp

Arduino IDE sketch for ESP32: DHT11 temperature/humidity upload and LED control via Firebase Realtime Database.

## Features
- WiFi station connection with public DNS fallback (8.8.8.8 / 1.1.1.1)
- NTP time sync via direct NTP IPs, with HTTP `Date` header fallback (for networks that block UDP 123)
- Periodic DHT11 readings uploaded to Firebase RTDB (`/esiot-db/sensor/suhu`, `/esiot-db/sensor/kelembapan`)
- LED control read from Firebase RTDB (`/esiot-db/kontrol/led`, `0` = OFF, `1` = ON)

## Hardware
- DHT11 data pin -> GPIO 4
- LED -> GPIO 2

## Setup
1. Open `sketch_sep5a.ino` in Arduino IDE.
2. Install the **Firebase ESP Client**, **DHT sensor library**, and **Adafruit Unified Sensor** libraries.
3. Set your WiFi credentials and Firebase API key, database URL, and user credentials in the configuration section.
4. Select an ESP32 board and upload.
