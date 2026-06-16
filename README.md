# Zielona Niania IoT

Zielona Niania is an ESP32-S3 based IoT plant-care system. The main part of the project is embedded firmware written in C with ESP-IDF. The device reads plant and environment data, controls watering, communicates through MQTT, and can be managed from a Python/Flask web backend.

## Authors

Anton Perakhod, Anna Moroń, Katsiaryna Naumovich, Zuzanna Pawłowska

## Main Features

### Firmware

- ESP32-S3 firmware written in C using ESP-IDF and FreeRTOS.
- Wi-Fi connectivity with reconnect handling.
- BLE provisioning for setting Wi-Fi credentials without hardcoding them in firmware.
- MQTT communication over TCP/IP using device-specific topics.
- Soil moisture and water-level measurement through ADC.
- SHT3x temperature/humidity sensor support over I2C.
- BH1750 light sensor support over I2C.
- Pump, buzzer, status LED, and button handling through GPIO/LEDC.
- Camera snapshot support with MQTT chunk transfer.
- Offline telemetry queue stored in SPIFFS when MQTT publishing fails.
- Runtime configuration stored in NVS.

### Backend

- Flask web application with Socket.IO for live dashboard updates.
- MQTT client for receiving telemetry and publishing commands/configuration.
- Firebase integration for users, device ownership, telemetry, and captures.
- Device pairing by MAC/device token.
- Camera chunk reassembly and capture gallery.
- Developer MQTT client for local debugging.

## Architecture

```text
ESP32-S3 device
  |-- sensors: soil ADC, water ADC, SHT3x, BH1750, camera
  |-- actuators: pump, buzzer, LED
  |-- Wi-Fi / BLE provisioning
  |-- MQTT telemetry, commands, config, ACKs
        |
        v
Mosquitto MQTT broker
        |
        v
Flask + Socket.IO backend
  |-- live dashboard
  |-- Firebase persistence
  |-- camera capture handling
  |-- device pairing and commands
```

## Repository Structure

```text
.
├── firmware/                 # ESP-IDF firmware project
│   ├── main/                 # C source code and component configuration
│   ├── CMakeLists.txt
│   ├── idf_component.yml     # ESP32 camera dependency
│   └── partitions.csv        # NVS, OTA and SPIFFS partitions
├── backend/                  # Flask + Socket.IO + Firebase backend
│   ├── app.py
│   ├── mqtt_client.py
│   ├── camera_handler.py
│   ├── static/
│   ├── templates/
│   └── tools/                # MQTT debug client
└── docs/
    └── mosquitto.md          # Mosquitto password/ACL setup
```

## Hardware Used

Target board: ESP32-S3.

Main peripherals used by the firmware:

- Soil moisture sensor connected to ADC.
- Water-level sensor connected to ADC.
- SHT3x temperature/humidity sensor over I2C.
- BH1750 light sensor over I2C.
- ESP32 camera module.
- Pump controlled by GPIO.
- Buzzer controlled by LEDC PWM.
- Status LED.
- User button and BOOT button for BLE provisioning.

Default GPIO assignments used in the current firmware:

| Function | GPIO |
|---|---:|
| Wi-Fi/status LED | 2 |
| Pump | 19 |
| User button | 20 |
| Water-level ADC | 14 |
| Soil moisture ADC | 3 |
| Buzzer | 21 |
| BOOT button | 0 |
| I2C SDA for SHT3x/BH1750 | 4 |
| I2C SCL for SHT3x/BH1750 | 5 |

Camera pins are configured through `idf.py menuconfig` under `Device Configuration -> Camera Configuration`.

## Firmware Setup

### Requirements

- ESP-IDF installed and exported in the shell.
- ESP32-S3 board connected over USB.
- Mosquitto or another MQTT broker reachable from the device.

### Build and Flash

```bash
cd firmware
idf.py set-target esp32s3
idf.py menuconfig
idf.py build
idf.py -p <PORT> flash monitor
```

Important `menuconfig` options:

```text
Device Configuration
├── MQTT broker URI
├── Device token
├── MQTT user ID
├── MQTT password
├── Timezone server URL
└── Camera Configuration
    ├── camera GPIO pins
    ├── frame size
    ├── JPEG quality
    └── MQTT camera chunk size
```

Example broker URI:

```text
mqtt://192.168.1.100:1883
```

The device token is used as the MQTT topic namespace:

```text
devices/<device_token>/...
```

## Wi-Fi Provisioning over BLE

Wi-Fi credentials are stored in NVS. If no credentials are found, the device starts BLE provisioning automatically.

BLE provisioning can also be started manually by holding the BOOT button for about 2 seconds.

BLE details:

| Item | Value |
|---|---|
| Device name | `Zielona Niania` |
| Service UUID | `0xFFF0` |
| SSID characteristic | `0xFFF1` |
| Password characteristic | `0xFFF2` |
| Apply characteristic | `0xFFF3` |
| Device MAC characteristic | `0xFFF4` |

Provisioning flow:

1. Connect to the BLE device named `Zielona Niania`.
2. Write the Wi-Fi SSID to characteristic `0xFFF1`.
3. Write the Wi-Fi password to characteristic `0xFFF2`.
4. Write any value to characteristic `0xFFF3` to apply the credentials.
5. The device saves credentials to NVS and reconnects through Wi-Fi.

## MQTT Topics

Base topic:

```text
devices/<device_token>
```

Telemetry topics:

```text
devices/<device_token>/telemetry/soil_moisture
devices/<device_token>/telemetry/water_level
devices/<device_token>/telemetry/status
devices/<device_token>/telemetry/temperature
devices/<device_token>/telemetry/humidity_air
devices/<device_token>/telemetry/light
devices/<device_token>/telemetry/buzzer
devices/<device_token>/telemetry/button
devices/<device_token>/telemetry/camera
devices/<device_token>/telemetry/camera/chunk
```

Control/configuration topics:

```text
devices/<device_token>/command
devices/<device_token>/config
devices/<device_token>/ack
```

Example pump command:

```json
{
  "request_id": "cmd-001",
  "command": "pump",
  "state": "on"
}
```

Example buzzer command:

```json
{
  "request_id": "cmd-002",
  "command": "buzzer",
  "mode": "beep",
  "duration_ms": 500
}
```

Example camera command:

```json
{
  "request_id": "photo-001",
  "command": "camera_snapshot"
}
```

Example configuration update:

```json
{
  "request_id": "cfg-001",
  "telemetry_interval_s": 10,
  "soil_min_threshold": 50,
  "soil_max_threshold": 60,
  "water_min_threshold": 20,
  "water_max_threshold": 30,
  "photo_hour": 12,
  "timezone": "Europe/Warsaw"
}
```

## Mosquitto Setup

Mosquitto ACL and password-file examples are available in:

```text
docs/mosquitto.md
docs/mosquitto/mosquitto.conf.example
docs/mosquitto/mosquitto.acl.example
```

Basic setup flow:

```bash
sudo mosquitto_passwd -c /etc/mosquitto/passwd <user_hash_hex>
sudo cp docs/mosquitto/mosquitto.conf.example /etc/mosquitto/conf.d/iot.conf
sudo cp docs/mosquitto/mosquitto.acl.example /etc/mosquitto/acl
sudo systemctl restart mosquitto
```

Each user should only receive access to their own device topic namespace:

```text
devices/<device_token>/#
```

## Backend Setup

### Requirements

- Python 3.10+ recommended.
- MQTT broker running and reachable.
- Firebase project and service account JSON.

### Installation

```bash
cd backend
python -m venv .venv
source .venv/bin/activate      # Windows: .venv\Scripts\activate
pip install -r requirements.txt
```

Create a `.env` file in the `backend/` directory:

```env
MQTT_HOST=127.0.0.1
MQTT_PORT=1883
MQTT_USER=<mqtt_user>
MQTT_PASS=<mqtt_password>
DEVICE_TOKEN=<device_token>

FIREBASE_CREDENTIALS=firebase-service-account.json
FIREBASE_STORAGE_BUCKET=<firebase_bucket>
FIREBASE_WEB_API_KEY=<firebase_web_api_key>

SERVER_HOST=0.0.0.0
SERVER_PORT=5000
DEBUG=false
SOCKETIO_CORS_ORIGINS=*
CAPTURES_DIR=./captures
```

Run the backend:

```bash
python app.py
```

Open the dashboard:

```text
http://localhost:5000
```

Useful backend routes:

| Route | Purpose |
|---|---|
| `/` | Main page/login redirect |
| `/login` | User login |
| `/register` | User registration |
| `/dashboard` | Device dashboard |
| `/gallery/<device_id>` | Camera capture gallery |
| `/healthz` | Health check |
| `/api/tz` | Timezone API used by firmware/configuration |
| `/device/pair` | Pair device with user account |
| `/device/settings/<device_id>` | Update device configuration |

## Developer MQTT Client

A debug client is available in `backend/tools/client.py`.

```bash
cd backend
python -m venv .venv
source .venv/bin/activate
pip install -r tools/requirements.txt
python tools/client.py
```

Use it to publish commands, request camera snapshots, and debug MQTT communication without the web UI.

## Camera Capture Flow

1. Backend or debug client publishes a `camera_snapshot` command.
2. Firmware captures a frame from the ESP32 camera.
3. Firmware publishes camera metadata to `telemetry/camera`.
4. Firmware splits the frame into base64 chunks and publishes them to `telemetry/camera/chunk`.
5. Backend reassembles the chunks and saves the capture in the configured captures directory.
6. Captures can be viewed through the gallery page.