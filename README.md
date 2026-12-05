# TuneBot

Two ESP32 boards in one PlatformIO / ESP-IDF project.

| Environment      | Board          | Code                | What it does                                                        |
| ---------------- | -------------- | ------------------- | ------------------------------------------------------------------- |
| `sensor-node`    | ESP32 #1       | `src/sensor-node/`  | Guitar tuner (mic + YIN + MPU6050), sends ESP-NOW packets            |
| `gateway`        | ESP32 #2       | `src/gateway/`      | Room sensors, receives ESP-NOW, uploads to ThingSpeak / Discord      |

The shared 18-byte ESP-NOW packet definition lives in `src/shared/packet.h`.
Each environment compiles exactly one app via `-DTUNEBOT_APP=...` in
`platformio.ini`, so you never get two `app_main()` functions in one image.

## Build

```bash
# Build one board
pio run -e sensor-node
pio run -e gateway
```

## Upload to separate boards

Connect both boards, list their ports, then upload explicitly:

```bash
pio device list

pio run -e sensor-node -t upload --upload-port /dev/ttyUSB1
pio run -e gateway     -t upload --upload-port /dev/ttyUSB0
```

You can also pin the ports once in `platformio.ini` (uncomment `upload_port`
under each environment) and then just run:

```bash
pio run -e sensor-node -t upload
pio run -e gateway     -t upload
```

## Monitor

```bash
pio device monitor -e sensor-node -p /dev/ttyUSB1
pio device monitor -e gateway     -p /dev/ttyUSB0
```

## Gateway credentials

The gateway needs Wi-Fi and webhook keys. Copy the example and fill it in:

```bash
cp src/gateway/secrets.example.h src/gateway/secrets.h
```

`src/gateway/secrets.h` is git-ignored.

The node and gateway must use the same ESP-NOW channel. Set
`ESPNOW_CHANNEL` in `src/sensor-node/espnow_link.h` to the channel the gateway
prints on boot (`Wi-Fi up, IP ..., channel X`).

## ESP-IDF version

Keep `platform = espressif32 @ ^6.0.0` (ESP-IDF 5.x). Newer platforms pull
ESP-IDF 6.x, which removed APIs this code relies on.
