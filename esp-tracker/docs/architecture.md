# Architecture and implementation notes

## Data path

```
FC --CRSF--> ELRS RX ==2.4 GHz==> TX module (ESP32) --serial MSP v2--> TX Backpack (ESP)
   --ESP-NOW (channel 1, unicast to MAC = UID)--> tracker board --USB JSON lines--> backend --WebSocket--> browser
                                                        \--PWM--> pan / tilt servos
```

1. The flight controller sends CRSF telemetry frames (GPS, battery, attitude, flight mode) to the receiver; ELRS carries
   them down the radio link to the TX module, which also generates link statistics frames itself.
2. When the radio's *Backpack → Telemetry* option is `ESPNOW`, the TX module wraps **each CRSF frame in an MSP v2
   packet** (function `0x0011`, `MSP_ELRS_BACKPACK_CRSF_TLM`) and sends it to the TX Backpack over their serial link.
3. The Backpack sends that MSP packet as an **ESP-NOW unicast** to the MAC address equal to the ELRS UID.
4. The tracker board, whose Wi-Fi MAC is set to the same address, receives it.

Sources read to write this (ExpressLRS `master`, November 2026), useful when something changes upstream:

* `ExpressLRS/ExpressLRS`: `src/lib/Backpack/devBackpack.cpp` (`sendCRSFTelemetryToBackpack`),
  `src/src/tx_main.cpp` (which frames are forwarded), `src/python/build_flags.py` (UID from bind phrase).
* `ExpressLRS/Backpack`: `src/Tx_main.cpp` (`SetSoftMACAddress`, `sendMSPViaEspnow`, `OnDataRecv`, `setup`),
  `lib/MSP/msp.cpp`, `lib/MSP/msptypes.h`.
* ELRS documentation, *Backpack Telemetry* page (feature available from ELRS 3.4).

## Wire formats

### ESP-NOW payload = MSP v2 packet

```
'$' 'X' '<'  flags(1)  function(2, LE)  size(2, LE)  payload(size)  crc8_d5
```

`crc8_d5` is CRC-8 with polynomial `0xD5` (DVB-S2), init 0, over `flags … payload`. One ESP-NOW payload holds one packet
(the firmware still loops over the bytes with a streaming parser, like the Backpack does). Only function `0x0011` is
used; other functions (VTX config, bind...) are ignored.

### MSP payload = one complete CRSF frame

```
addr(1)  len(1)  type(1)  payload(len-2)  crc8_d5          len counts type + payload + crc; frame = len + 2 bytes
```

CRC over `type … payload`. Multi-byte values are big endian. Decoded frames:

| Type | Name | Payload layout | JSON event |
| --- | --- | --- | --- |
| `0x02` | GPS | lat int32 (°·1e7), lon int32, groundspeed u16 (0.1 km/h), heading u16 (0.01°), altitude u16 (m + 1000), sats u8 | `gps` |
| `0x07` | Vario | vertical speed i16 (cm/s) | `vario` |
| `0x08` | Battery | voltage u16 (0.1 V), current u16 (0.1 A), capacity u24 (mAh), remaining u8 (%) | `bat` |
| `0x09` | Baro altitude | altitude u16: bit 15 = 0 → dm + 10000 dm offset, bit 15 = 1 → m; optional vertical speed: i8 packed `sign·(e^(|v|·0.026) − 1)·100` cm/s (Betaflight/iNav, 3-byte payload) or i16 cm/s (4-byte payload) | `baro` |
| `0x14` | Link statistics | up RSSI1 (−dBm), up RSSI2, up LQ, up SNR i8, antenna, rf mode, tx power index, down RSSI (−dBm), down LQ, down SNR i8 | `link` |
| `0x1E` | Attitude | pitch, roll, yaw: i16, rad·10000 | `att` |
| `0x21` | Flight mode | NUL-terminated string | `mode` |

Other frame types are counted (`crsf_other`) and ignored. The "tx power index" is mapped to mW
(0, 10, 25, 100, 500, 1000, 2000, 250, 50); the "rf mode" is reported raw because its meaning depends on the band.

### UID, MAC address and channel

The ELRS UID is the first 6 bytes of `MD5('-DMY_BINDING_PHRASE="' + phrase + '"')` (that is literally what the ELRS build
scripts hash, quotes included). The Backpack soft-sets its Wi-Fi MAC to the UID **with bit 0 of the first byte cleared**
(a MAC must be unicast), uses Wi-Fi channel 1, and sends to that same address. The tracker therefore:

* derives the UID with its own MD5 (`lib/tracker_core/md5.cpp`, tested against Python's `hashlib`),
* sets `esp_wifi_set_mac(WIFI_IF_STA, uid & ~1)`, channel 1, `esp_now_init()`,
* accepts only frames whose source MAC equals that address.

### ESP-NOW reception

`startEspNow()` in `firmware/src/main.cpp` mirrors the Backpack's own `SetSoftMACAddress()`: STA mode, protocols
`11b/g/n/LR`, the `WiFi.begin(…, channel 1)` + `disconnect()` sequence (which selects channel 1), then the MAC. It additionally
disables Wi-Fi power save, since the radio only listens. The receive callback runs in the Wi-Fi task, so it only copies the
packet into a FreeRTOS queue (16 slots); `loop()` drains it. The callback has two signatures depending on the Arduino-ESP32
core (2.x passes a MAC pointer, 3.x an info struct): both are handled with `ESP_ARDUINO_VERSION_MAJOR`. The project pins
core 2.0.17 (`platform = espressif32@6.9.0`).

## Firmware

`firmware/lib/tracker_core` is plain C++11 with no Arduino dependency, so it is compiled and tested on a PC:

| File | Role |
| --- | --- |
| `crc8`, `md5` | checksums; bind phrase → UID → MAC; UID parsing (hex or decimal list) |
| `msp` | streaming MSP v2 parser (CRC check, oversize protection, error counters) |
| `crsf` | frame validation and decoders |
| `geo` | bearing, haversine distance, elevation, pan/tilt mapping with flip, servo slew limiter, angle → µs |
| `tracker_config` | persisted configuration struct, defaults, `SET` parameter table with range checks |
| `tracker` | the tracking engine (GPS in → target pan/tilt → slewed servo angles), no hardware access |
| `proto` | JSON event writers and the command parser |
| `nmea` | NMEA 0183 reader (GGA + RMC, checksum, any GNSS talker) for a GPS module on the tracker |
| `baro_calc` | BMP180 and BMP280/BME280 compensation (Bosch integer algorithms), pressure altitude |
| `compass` | tilt-compensated heading, magnetometer calibration, circular low-pass filter, auto-home averaging |
| `screen` | the text of the TTGO status screen pages (what to show, in which colour) |

`firmware/lib/tracker_hw/sensors.cpp` (shared with the T-HMI display) holds the I2C drivers (detection by ID register, non-blocking BMP180 state machine) and
`firmware/src/display.cpp` paints the screen pages on the ST7735 and debounces the buttons. Both only move bytes; the
decisions are in the core.

### Tracker sensors

* **Heading without roll/pitch formulas.** With the accelerometer reading `a` (points up when the board is level) and the
  calibrated field `m`, `down = -a`, `east = down × m`, `north = east × down`; the heading of the sensor X axis is
  `atan2(east.x, north.x)`. This is exact for any tilt and has no singularity except a field parallel to gravity. Without
  an accelerometer the board is assumed level. The AK8963 inside an MPU9250 has its own axes (X/Y swapped, Z inverted)
  and is remapped to the accelerometer's frame. The heading is filtered on the unit circle (no jump at 359 → 0), then
  `offset = heading + declination + compass_mount`, applied when it changes by more than 0.5° (servos do not hunt on noise).
* **Calibration.** A tracker turns flat, so the samples describe an ellipse in X/Y: the centre and semi-axes come from a
  linear least-squares fit of `A x² + y² + D x + E y + F = 0` (hard iron + per-axis gain), more robust than min/max to a
  single spike. Z only sees the vertical field during a flat turn, so it is calibrated (min/max) only when the sensor was
  really tumbled. Progress = share of 36 ten-degree sectors seen around the fitted centre; finishing needs ≥ 80 %.
  Tilting during the turn leaks the vertical field into X/Y, hence "keep it flat".
* **Automatic home** averages 20 fixes at least 0.5 s apart, accepted only with ≥ `min_sats` satellites and HDOP ≤ 2.5.
  It runs only when the home is unset or came from the tracker GPS (`home_src`), so a home chosen by hand is never
  overwritten, and a GPS home is re-measured after each boot.
* **GPS speed detection** cycles 9600, 38400, 57600, 115200, 19200, 4800 baud, 3 s each, until a sentence with a valid
  checksum arrives.
* **Height from drone baro** (`alt_src = 1`): the CRSF baro altitude is relative to the drone's power-on point; it is used
  for the elevation only while it is about as fresh as the GPS frame, else the engine falls back to GPS altitudes.

`firmware/src/main.cpp` is the glue: NVS (`Preferences`) load/save of one `TrackerConfig` blob, ESP32Servo output at
50 Hz, ESP-NOW startup/queue, the serial line reader, periodic reports. Loop structure: drain ESP-NOW queue → read commands →
update servos every 20 ms → emit `trk` (0.5 s), `stat` (2 s), `hello` (10 s).

Design choices worth knowing:

* **No bind phrase in the firmware image.** It is a runtime command (`BIND`), stored as a UID, so one binary serves
  everyone and no secret ever sits in the repo.
* **USB-CDC never blocks.** On C3/S2 `Serial.setTxTimeoutMs(0)` is set, otherwise printing with no host connected stalls the
  loop and the servos with it.
* **Hold, do not wander.** When GPS quality is below `min_sats` or frames stop, the target is kept; `tracking` just turns false.
* **The host does not close the loop.** All real-time work (parsing, maths, servos) is on the board, so the tracker keeps
  working with the host unplugged (if a home was saved).

### Pointing maths

Azimuth is the great-circle initial bearing from the tracker to the drone, elevation is `atan2(Δaltitude, ground distance)`
clamped to 0–90° (altitudes are MSL on both sides). Two 180° servos cover a full circle with the **over-the-top**
trick: let `rel = (azimuth − offset) mod 360`.

* `rel ≤ 180`: `pan = rel`, `tilt = elevation`
* `rel > 180`: `pan = rel − 180`, `tilt = 180 − elevation` (the antenna passes over vertical and points backwards)

`offset` is the azimuth the antenna points to at `pan = 0, tilt = 0`. A hysteresis band (`hyst`, default 3°) around
`rel = 180` prevents flip-flopping. The slew limiter (`slew`, default 120°/s) moves the servos toward the target at a
bounded speed every 20 ms, which hides GPS update jitter and protects the mechanics. Angles become pulse widths with
`pan_min_us … pan_max_us` for 0…180° (optionally inverted).

## Serial protocol (board ↔ host)

Lines of UTF-8, `\n` terminated. Anything that is not a JSON object (boot ROM messages) is ignored/shown raw by the host.

**Board → host** (`ms` = board uptime in ms):

| `e` | Fields |
| --- | --- |
| `hello` | `fw`, `chip`, `uid` (hex or null), `espnow` (bool) |
| `gps` | `ms lat lon alt gs hdg sats` (deg, deg, m MSL, km/h, deg, count) |
| `bat` | `ms v a mah pct` |
| `link` | `ms rssi1 rssi2 lq snr ant rfmode txpwr drssi dlq dsnr` |
| `att` | `ms pitch roll yaw` (deg) |
| `vario` | `ms vs` (m/s) |
| `baro` | `ms alt` (m above the FC's power-on point) and `vs` (m/s) when the FC sends it |
| `mode` | `ms m` (flight mode text) |
| `trk` | `ms mode home hlat hlon halt tracking pan tilt tpan ttilt flip gps_age hsrc altsrc offset az el dist dist3d` (`hsrc`: where the home came from, `altsrc`: gps or baro; `az el dist dist3d` are null until home and GPS are known; `tpan/ttilt` are the targets, `pan/tilt` the current slewed angles) |
| `stat` | `ms espnow msp_ok msp_bad crsf_ok crsf_bad crsf_other dropped` |
| `cfg` | `uid home hlat hlon halt offset hyst slew pan_min_us pan_max_us tilt_min_us tilt_max_us pan_invert tilt_invert min_sats lost_ms home_src alt_src auto_home auto_north compass_mount declination gps_baud magcal` |
| `tgps` | tracker GPS, every second while a module answers: `ms fix q sats hdop lat lon alt baud ahome (waiting/averaging/locked) ahome_pct good bad` |
| `sens` | tracker sensors, every second: `ms imu mag baro` (chip names, empty if absent), `hdg` (true) `hdg_mag tilt hpa temp` (null if absent), `cal` (none/ok/running) `cal_cov` (%), `north` (offset driven by the compass) |
| `ack` / `err` / `help` | `cmd` / `msg` / `text` |

**Host → board**: the ASCII commands of the [usage guide](usage.md#7-serial-command-reference). The backend only forwards
commands whose first word is in a whitelist and rejects anything multi-line.

`backend/tests/fixtures/firmware_events.jsonl` is generated by the real firmware formatting code
(`make -C firmware/tests golden`) and is fed to the Python tests, so both sides are checked against each other.

## Backend

```
SerialSource | SimulatorSource | ReplaySource      (one thread each, push events)
        │  State.ingest_line / ingest
        ▼
      State (lock-protected: latest event per kind, track ring buffer, console, flight stats) ──► EventLogger (JSONL)
        ▲                                   │
        │ Source.send(cmd)                  ▼
   POST /api/cmd                     WebSocket /ws  (10 Hz: state + new track points + new console lines)

VideoSource (ffmpeg → JPEG frames) ──► GET /video.mjpg (multipart), /video.jpg
Weather (Open-Meteo, cache + disk copy) ──► GET /api/weather
```

* `sources.py`: `SerialSource` reads bytes and splits lines itself (robust to partial lines), opens the port with
  DTR/RTS low (no accidental reset), reconnects forever, sends `STATUS` after each connection, and writes commands under a
  lock. `SimulatorSource` implements the firmware's command set and emits all event kinds from a circular flight; it
  reuses the same maths (`geo.py`) so the UI can be exercised end to end. `ReplaySource` replays a `--log` file.
* `state.py`: keeps the latest event of each kind with the host receive time, so the snapshot carries an `age` per section
  and the UI can dim stale data. The GPS trail only appends when the drone moved ≥ 2 m and has ≥ 4 satellites. The trail
  is a ring buffer (50 000 points) addressed by a monotonic index and a generation counter, so each WebSocket client
  gets exactly the points it has not seen and never loses sync, even after *Clear trail*.
* `server.py` (FastAPI): `GET /api/state`, `GET /api/config`, `POST /api/cmd`, `POST /api/track/clear`,
  `GET /api/track.gpx`, `GET /tiles/{z}/{x}/{y}` (MBTiles, converting the XYZ row to TMS), `WS /ws`, and the static UI.
* `state.py` also guesses the armed state from the flight mode text and accumulates armed time (`flight.time_s`).
* `video.py`: one ffmpeg process per ground station (`-f v4l2 -input_format mjpeg … -c:v copy -f mjpeg pipe:1`, so no
  re-encode), started when the first viewer connects and stopped a few seconds after the last one leaves. A small parser
  cuts the byte stream at SOI/EOI markers; each viewer always gets the newest frame, so a slow client drops frames
  instead of adding delay. Many UVC dongles send "MJPEG" without Huffman tables (the AVI1 convention), which browsers
  cannot decode, so the standard tables (JPEG Annex K, checked byte for byte against ffmpeg's) are inserted when missing.
  Devices are listed from `/sys/class/video4linux` (only index 0 of each UVC device carries the picture). Errors from
  ffmpeg (device busy, unsupported mode) are reported in `/api/video` and shown in the UI.
* `weather.py`: one Open-Meteo request (`timeformat=unixtime`) for surface fields, wind at 10/80/120/180 m and wind +
  geopotential height on 8 pressure levels. Pressure levels are turned into heights above the field (geopotential height −
  model ground elevation) and dropped when below ground or overlapping the 180 m data. Answers are cached 15 minutes per
  ~1 km cell, and the last good answer is written to disk; without network the API returns it with `stale: true`, its age
  and the error. Every field is optional on read, so a model without e.g. visibility just shows a dash.
* `static/`: no build step. Leaflet and the B612 fonts (Airbus's cockpit display typeface, SIL OFL) are vendored, so the UI
  works offline. `hud.js` draws the head-up display on a canvas at the screen refresh rate, smoothing the 5–10 Hz telemetry
  (exponential, shortest-way for angles; off with *reduced motion*); it shortens or moves the tapes so the mini-map never
  hides the altitude. `app.js` does everything else. The bind phrase is masked in the console echo.
* Security: the server listens on localhost by default. `--host 0.0.0.0` exposes unauthenticated control of the tracker to
  the network; use it on trusted networks only.

## Tests and what has (not) been verified

| Suite | Command | Covers |
| --- | --- | --- |
| C++ core | `make -C firmware/tests test` | 460 checks, built with `-Wall -Wextra -Werror` and AddressSanitizer/UBSan: CRC check value, MD5 against `hashlib` vectors (incl. padding boundaries), UID parsing, MSP/CRSF parsing (corruption, truncation, oversize, back-to-back packets), all decoders (incl. both baro vertical speed encodings), NMEA (reference sentences, checksums, hemispheres, void fixes), BMP180/BMP280 against the datasheet worked examples, compass heading over headings and tilts, calibration (offsets, gains, half turn refused, tumble), auto-home, tracker baro height, screen pages, geodesy, pan/tilt flip + hysteresis, tracker engine (slew, quality gate, hold, manual/auto), command parser, config limits, JSON output |
| Firmware glue | `make -C firmware/tests syntax` | `src/main.cpp`, `sensors.cpp`, `display.cpp` compile with `-Werror` against stub Arduino-ESP32 / Wire / SPI / ST7735 headers for three variants (C3 bare, ESP32 with sensors + GPS, TTGO TS with everything) |
| Backend | `cd backend && pytest` | 77 tests: state/track/console logic fed with real firmware output, armed timer, command validation, simulator, serial loopback, log/replay, REST, WebSocket, MBTiles, CLI errors, JPEG splitting and Huffman insertion, capture start/idle stop/errors (with a fake camera and with ffmpeg's test pattern), device discovery, weather parsing / wind profile / cache / offline fallback |
| UI | manual | Exercised in headless Chromium against the simulator with `--video test` and a saved forecast: desktop, phone portrait and landscape, every panel, map/video swap; no JS errors |

**Not verified**: any of the I2C sensors, GPS module or the TTGO screen on real hardware (chip IDs, register maps
and axis conventions come from the datasheets; the Adafruit ST7735 "tab" variant of the TTGO TS screen may need
changing), a real HDMI dongle (only ffmpeg's test pattern and a fake camera were used), a live Open-Meteo answer
(the parser follows the documented format; the test fixture is synthetic because the API was not reachable where this was
written), a PlatformIO build of the three environments (toolchain downloads were not reachable where this was
written), running on a real board, the actual ESP-NOW link with a GX12 Backpack, and servo behaviour. The stubs only model
the Arduino-ESP32 calls used, so API mismatches with the real core would only show up at the first real build.

## Ideas

* BLE UART service on C3/ESP32 exposing the same JSON lines, for an Android client.
* ESP8266 (D1 mini) port.
* A buzzer on the TTGO (link lost, low battery).
* Stepper-driven continuous pan (removes the flip logic), `ESP-NOW` channel/`UID` sniffing to learn the UID automatically.
