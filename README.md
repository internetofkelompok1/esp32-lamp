# esp32-lamp

Arduino IDE code (November) for ESP32 3-channel lamp control.

## Features
- 3 relay outputs (GPIO 26, 27, 14), active-low
- Adafruit IO MQTT control
- Local HTTP API (`/status`, `/lamp?ch=1&state=1`)
- Bluetooth Serial commands (`1:1`, `ALL:0`, `STATUS`)

## Setup
1. Open `sketch_nov20a.ino` in Arduino IDE.
2. Set your WiFi credentials and Adafruit IO `aio_user` / `aio_key`.
3. Select an ESP32 board and upload.
