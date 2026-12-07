# TuneBot

A guitar tuner and practice monitor built from two ESP32 boards in one
PlatformIO / ESP-IDF project.

| Environment   | Code               | Role                                                                                          |
| ------------- | ------------------ | --------------------------------------------------------------------------------------------- |
| `sensor-node` | `src/sensor-node/` | Rides on the guitar. Detects the pitch of each plucked string and broadcasts it over ESP-NOW. |
| `gateway`     | `src/gateway/`     | Sits by the guitar stand. Reads room sensors, receives node packets, talks to the cloud.      |
| (shared)      | `src/shared/`      | `packet.h`: the 18-byte ESP-NOW packet both boards agree on.                                  |

```
 ┌──────────── sensor-node ────────────┐   ESP-NOW    ┌────────────── gateway ──────────────┐   HTTPS
 │ piezo ─► ADC ─► band-pass ─► YIN ─► │  broadcast   │ ESP-NOW ─► tuning ──┐               │ ─► ThingSpeak
 │                      tuning packet ─┼─────────────►│ room sensors ───────┼─► upload task │
 │ MPU6050 ─► "moving" flag ───────────┘   18 bytes   │                     └─► alerts ─────┼─► Discord
 └─────────────────────────────────────┘              │ HTTP POST /update ◄── OTA firmware  │
                                                      └─────────────────────────────────────┘
```

Each environment compiles exactly one app: `platformio.ini` passes
`-DTUNEBOT_APP=gateway` or `-DTUNEBOT_APP=sensor-node` and
`src/CMakeLists.txt` picks the matching sources, so an image never contains two
`app_main()` functions.

---

## Sensor node data flow

### Hardware

| Part                   | Pins                      | Used for                            |
| ---------------------- | ------------------------- | ----------------------------------- |
| Piezo + LM324N preamp  | GPIO34 (ADC1 ch 6)        | String sound                        |
| MPU6050 (I2C, 0x68)    | SDA GPIO21, SCL GPIO22    | Is the guitar being moved?          |
| KY-004 button          | GPIO13                    | Pick the string to tune             |
| KY-016 RGB LED         | R 4, G 16, B 17           | Red flat, green in tune, blue sharp |
| KY-012 active buzzer   | GPIO23                    | Beeps on button / in tune           |
| TB6612FNG motor driver | PWMA 25, AIN1 26, AIN2 14 | N20 motor, 20 kHz PWM               |
| N20 encoder            | C1 35, C2 36              | Motor position (counted)            |

`panel.c` owns the UI, motor and encoder pins. At boot it drives every output
low, so the motor cannot twitch. It counts encoder edges in a GPIO interrupt.

`control_task` (core 0) runs the motor:

- **Button**: pick the string to tune: off → E2 → A2 → D3 → G3 → B3 → E4 → off.
  It beeps 1–6 times for the string, one long beep for off. With a string
  picked, every pluck turns the peg by `-cents * COUNTS_PER_CENT` edges, then
  waits 0.5 s. Readings more than 600 cents away (another string or a
  harmonic) are ignored. The peg only moves after two readings agree within
  10 cents, and a reading one octave high is corrected automatically.
- The RGB LED shows the last reading against the picked string: red flat,
  green in tune, blue sharp. Picking a string prints a `[tune]` line.
- First test: run the spin test (`MOTOR_SPIN_TEST 1`) and check the `encoder`
  count in the spin-test line counts up. If it counts down, swap C1 and C2. If the peg loosens on a flat string, swap M1/M2 and C1/C2.
  Then calibrate `COUNTS_PER_CENT` in `main.c`.

### Status print

Every second, `status_task` prints one status line to the serial monitor:

```
[status] uptime 12 s | piezo level 1342 (raw ADC, expect 1300-1400), signal 4.1, noise floor 3.2, 9.8 frames/s | motion sensor ok, guitar still | button released | encoder 0 steps | motor 0 % | ESP-NOW sent 42, failed 0
```

The tasks write what they see into a shared `node_status_t`, protected by a
spinlock. The status task (lowest priority, core 0) copies it once a second and
prints the copy, so printing never slows the audio path.

### Pipeline

```
 ADC DMA (20 kHz)                                                  every reading, or every 1 s
      │                                                                     │
      ▼                                                                     ▼
 audio_task ──frame_queue──► tuner_task ──reading_queue──► radio_task ──► esp_now_send(broadcast)
 2048 samples     (2)        band-pass 60–1500 Hz  (4)        + moving flag
 (~102 ms)                   pluck detector                    + node_id, seq
                             YIN pitch 70–400 Hz                    ▲
                             nearest string, cents                  │
                                                                    │ GUITAR_MOVING bit
 motion_task (every 20 ms) ── MPU6050 gyro/accel ── event group ────┘
```

1. **Capture** (`audio.c`, `audio_task`). The ADC runs in continuous DMA mode at
   20 kHz. `audio_task` collects 2048-sample frames (about 102 ms) and pushes
   them into `frame_queue`. It never waits: if the tuner is still busy the frame
   is dropped, so the ADC DMA buffer cannot overflow.
2. **Filter and gate** (`tuning.c`, `tuner_task`). Each frame goes through a
   60 Hz high-pass and a 1500 Hz Butterworth low-pass. The frame's RMS is
   compared with an adaptive noise floor; frames that are not a pluck are
   discarded.
3. **Pitch** (`yin.c`). The YIN algorithm finds the fundamental between 70 and
   400 Hz, using the measured true sample rate (20001.5 Hz). Frames with no clear
   pitch are discarded.
4. **Interpret** (`main.c`, `reading_for`). The pitch is matched to the nearest
   standard-tuning string (E2 A2 D3 G3 B3 E4) and converted to cents off.
   Within ±2 cents is `IN TUNE`; otherwise `FLAT` or `SHARP`. The result goes
   into `reading_queue`.
5. **Motion** (`mpu6050.c`, `motion_task`). Every 20 ms the MPU6050 is read. A
   rotation over 15 °/s or acceleration more than 0.08 g away from 1 g counts
   as a shake, and the `GUITAR_MOVING` bit stays set for 1.5 s after the last
   shake. If the MPU6050 is missing the task is not started and the guitar is
   always reported as still.
6. **Send** (`espnow_link.c`, `radio_task`). Each reading is stamped with the
   moving flag, `node_id` and an incrementing `seq`, then broadcast over ESP-NOW
   on `ESPNOW_CHANNEL`. If no reading arrives for 1 s, a `NO_SIGNAL` heartbeat
   packet is sent instead, so the gateway knows the node is alive.

### Task layout

| Task     | Core | Priority | Notes                                  |
| -------- | ---- | -------- | -------------------------------------- |
| `audio`  | 1    | 6        | Highest: the ADC must never be stalled |
| `tuner`  | 1    | 5        | Filter + YIN                           |
| `motion` | 0    | 4        | 50 Hz IMU polling                      |
| `radio`  | 0    | 3        | Shares core 0 with the Wi-Fi stack     |
| `status` | 0    | 1        | Prints the status line once a second   |

The node never joins Wi-Fi: it starts the radio in station mode, fixes it to
`ESPNOW_CHANNEL` and only sends ESP-NOW broadcasts.

---

## The packet (`src/shared/packet.h`)

One packed 18-byte `tunebot_packet_t` per reading:

| Field          | Type   | Meaning                                               |
| -------------- | ------ | ----------------------------------------------------- |
| `node_id`      | uint8  | Sender (1 for the first node)                         |
| `seq`          | uint32 | +1 per packet; gaps let the gateway count lost ones   |
| `string_index` | uint8  | 0 = low E … 5 = high E                                |
| `state`        | uint8  | 0 no signal, 1 flat, 2 sharp, 3 in tune               |
| `hz`           | float  | Detected pitch                                        |
| `cents`        | float  | Offset from the string's target (+ sharp, − flat)     |
| `moving`       | uint8  | 1 if the MPU6050 saw movement in the last 1.5 s       |
| `ai_string`    | uint8  | Reserved for an AI string guess; currently always 255 |
| `ai_conf`      | uint8  | Reserved; AI confidence 0–100 %                       |

Both boards must be rebuilt together if this struct changes. A
`_Static_assert` keeps it at 18 bytes, and the gateway ignores any ESP-NOW
payload of a different size.

---

## Gateway data flow

### Hardware

| Part               | Pins                     | Used for                    |
| ------------------ | ------------------------ | --------------------------- |
| DS18B20 (1-Wire)   | GPIO4                    | Room temperature            |
| HC-SR04 ultrasonic | TRIG GPIO18, ECHO GPIO19 | Is the guitar on its stand? |
| LDR (light sensor) | GPIO34 (ADC1 ch 6)       | Room light level            |

### Pipeline

```
                     ┌─ sensor_task (core 1, every ~1 s) ───────────────────────┐
 DS18B20, HC-SR04,   │ room_sensors_read ─► check_temperature ─► alertf() ──────┼──┐
 LDR ───────────────►│                   ─► check_stand (stand.c) ─► alertf() ──┼──┤
                     │                   ─► latest_room (overwrite) ─────────┐  │  │
                     └──────────────────────────────────────────────────────┼──┘  │
                                                                            │     │
 ESP-NOW rx callback ─► packet_queue (16) ─► tuning_task ─► latest_tuning ──┤     │
 (network.c)                                 loss count     (overwrite)     │     │
                                             announce_in_tune ─► alertf() ──┼─────┤
                                                                            ▼     ▼
                                              upload_task (every 20 s)   alert_queue (8)
                                                     │                        │
                                                     ▼                        ▼
                                               ThingSpeak GET           discord_task ─► Discord webhook
```

1. **Network** (`network.c`). The gateway joins Wi-Fi from `secrets.h` with
   power saving off (power save would sleep through ESP-NOW packets) and prints
   the channel it landed on. The ESP-NOW receive callback runs inside the Wi-Fi
   task, so it only copies correctly sized packets into `packet_queue` without
   blocking. An `ONLINE` event bit tracks whether Wi-Fi has an IP; upload and
   Discord tasks wait on it, and the gateway reconnects on its own after a drop.
2. **Room sensors** (`room_sensors.c`, `ds18b20.c`, `sensor_task`). Each loop
   reads the temperature (blocks about 750 ms while the DS18B20 converts,
   CRC-checked), measures distance with the HC-SR04 (echo pulse timed by a GPIO
   interrupt, 50 ms timeout) and reads the LDR. Then it pauses 250 ms.
   - **Temperature alert**: at ≥ 35 °C a "too hot" alert is raised; it clears
     at ≤ 33 °C (hysteresis, so it does not flap).
   - **Stand detection** (`stand.c`): the median of the last 5 distances below
     20 cm means "on the stand". A change must hold for 15 s before it counts,
     then a "practice session started" or "ended after N min" alert is raised.
   - The latest `room_t` is written to the single-slot `latest_room` queue.
3. **Tuning packets** (`tuning_task`). Packets are taken from `packet_queue`.
   Gaps in `seq` are counted as lost packets and the delivery ratio is printed.
   `NO_SIGNAL` heartbeats only prove the node is alive and go no further. Real
   readings overwrite `latest_tuning`, and the first time a string reaches
   `IN TUNE` an "E2 is in tune" alert is raised (re-armed once that string goes
   out of tune). If nothing arrives for 10 s, a warning reminds you to check
   `ESPNOW_CHANNEL`.
4. **Alerts → Discord** (`discord_task`, `cloud.c`). Every `alertf()` message
   goes into `alert_queue` (dropped with a warning if full). The task waits for
   Wi-Fi and POSTs `{"content":"TuneBot: ..."}` to the Discord webhook. A
   "Gateway online, firmware X" alert is sent on boot.
5. **Dashboard → ThingSpeak** (`upload_task`, `cloud.c`). Every 20 s (the free
   plan allows one update per 15 s) the task peeks the latest room reading and
   takes the latest tuning reading, if a new one arrived since the last upload.
   It sends one HTTPS GET:

   | Field  | Value               | Sent when              |
   | ------ | ------------------- | ---------------------- |
   | field1 | Temperature (°C)    | DS18B20 read succeeded |
   | field2 | Distance (cm)       | Sensor in range        |
   | field3 | Light 0–1 (0 = dark, 1 = bright) | Read succeeded |
   | field4 | On stand (0/1)      | Always                 |
   | field5 | Pitch (Hz)          | New tuning reading     |
   | field6 | Cents off           | New tuning reading     |
   | field7 | String 0–5: 0 E2, 1 A2, 2 D3, 3 G3, 4 B3, 5 E4 | New tuning reading |
   | field8 | Guitar moved in the last 20 s (0/1) | Node heard in that period |
   | status | `node_N` (sender)   | New tuning reading     |

   The web dashboard in `dashboard/index.html` reads this channel. Open the file
   in a browser and enter the Channel ID (and Read API Key if the channel is
   private), or press "Try with demo data".

6. **OTA updates** (`ota.c`). An HTTP server accepts a new firmware image at
   `POST http://<gateway-ip>/update` with the `X-OTA-Token` header. The image is
   streamed into the spare app partition (`ota_0` / `ota_1` of
   ESP-IDF's built-in "two large OTA" partition table), marked bootable, and the board reboots into it. A bad
   token, interrupted upload or invalid image leaves the running firmware
   untouched.

### Task layout

| Task      | Core | Priority | Notes                                      |
| --------- | ---- | -------- | ------------------------------------------ |
| `sensors` | 1    | 5        | Steady sensor rate, away from the network  |
| `tuning`  | 0    | 4        | Drains `packet_queue` before it fills      |
| `discord` | 0    | 3        | Alerts matter sooner than dashboard points |
| `upload`  | 0    | 2        | ThingSpeak, 8 KB stack for TLS             |

---

## Build, upload, monitor

```bash
pio run -e sensor-node
pio run -e gateway

pio run -e sensor-node -t upload        # upload_port = COM4 in platformio.ini
pio run -e gateway     -t upload        # upload_port = COM3

pio device monitor -e sensor-node
pio device monitor -e gateway
```

Change `upload_port` in `platformio.ini` to match your machine (`pio device
list` shows the ports), or pass `--upload-port` on the command line.

### Gateway secrets

The gateway build stops if `src/gateway/secrets.h` is missing. Create it from
the example and fill in Wi-Fi, ThingSpeak Write API key, Discord webhook URL and
an OTA token:

```bash
cp src/gateway/secrets.example.h src/gateway/secrets.h
```

`secrets.h` is git-ignored. Use a 2.4 GHz network: the ESP32 has no 5 GHz radio.

### Matching the ESP-NOW channel

The node does not join Wi-Fi, so it cannot discover the channel itself. On boot
the gateway prints `Wi-Fi up, IP ..., channel X`; set `ESPNOW_CHANNEL` in
`src/sensor-node/espnow_link.h` to that `X` and reflash the node. If the
gateway logs "no packets from the node", this is almost always the cause.

### Updating the gateway over Wi-Fi

```bash
pio run -e gateway
curl -X POST --data-binary @.pio/build/gateway/firmware.bin \
     -H "X-OTA-Token: <your OTA_TOKEN>" http://<gateway-ip>/update
```

`sdkconfig.defaults` sets up 4 MB flash with ESP-IDF's built-in "two large OTA"
partition table (two 1700 KB app slots). After changing it, delete the generated
`sdkconfig.gateway` / `sdkconfig.sensor-node` and flash once over USB.
