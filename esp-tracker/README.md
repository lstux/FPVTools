# esp-tracker

An antenna tracker and ground station for ExpressLRS drones, built around a cheap ESP32 board.

* **Telemetry without touching the radio's firmware.** The ExpressLRS *Backpack* of your TX module
  (the GX12's internal module has one) can forward every CRSF telemetry frame, GPS included, over
  ESP-NOW. An ESP32 listens to it.
* **Antenna tracker.** The ESP32 computes azimuth/elevation from the drone's GPS position and drives a
  pan/tilt servo pair carrying your VRX antennas. Optional sensors on the tracker set it up by themselves:
  a GPS module finds the home position, a compass (+ accelerometer) finds north, a barometer reports
  the field pressure. The LilyGO TTGO TS build shows the state on its screen, so you can check it
  without a computer.
* **Phone or tablet.** The cockpit also runs as an installable web app: plug an ESP32-C3/S3 mini into the phone
  (OTG) and Chrome reads its USB port, no computer. See [`webapp/`](webapp).
* **Pocket screen.** A LilyGO T-HMI (2.8" touch screen) shows the same telemetry on its own: HUD, map with
  offline tiles, data and radio link, flight log on its SD card. See [`display/`](display).
* **Live ground station.** The ESP32 forwards everything as JSON lines over USB. A small Python
  application shows a cockpit-style screen: the goggles / VRX video (HDMI → USB capture dongle) with a
  head-up display (artificial horizon, speed and altitude tapes, heading, home arrow, warnings), a
  mini-map (online or offline tiles), the flying weather at the field (wind by height, gusts,
  visibility, clouds) and the tracker controls.

```mermaid
flowchart LR
  FC[Flight controller] -- CRSF --> RX[ELRS receiver]
  RX -- ELRS radio link --> TXM[GX12 internal ELRS module]
  TXM -- "MSP v2 wrapping CRSF frames" --> BP[TX Backpack]
  BP -- "ESP-NOW, channel 1" --> ESP[esp-tracker board<br/>ESP32-C3 / S2 / ESP32]
  ESP -- PWM --> SERVOS[pan / tilt servos]
  ESP -- "USB serial, JSON lines" --> HOST["esptracker backend<br/>(Linux amd64/arm64, Windows, macOS)"]
  VRX[Goggles / VRX HDMI] -- "UVC capture dongle" --> HOST
  HOST -- "HTTP + WebSocket + MJPEG" --> UI[Browser: video + HUD, map, weather, controls]
```

## Layout

| Path | What |
| --- | --- |
| [`firmware/`](firmware) | PlatformIO project for ESP32-C3, ESP32-S2 and classic ESP32. Portable logic in `lib/tracker_core` is unit tested on a PC. |
| [`webapp/`](webapp) | The same cockpit as a web app for a phone or tablet: Chrome reads the board's USB port (OTG), no Python program. Published at `<site>/cockpit/`, `?sim` to try it. |
| [`display/`](display) | Stand-alone telemetry screen on a LilyGO T-HMI: HUD, map from SD tiles (same card as BikeCopilot), data, link. Listens to the Backpack like the tracker, no PC needed. |
| [`backend/`](backend) | Python package `esptracker` (FastAPI + pyserial) with the web UI, a flight simulator and log replay. |
| [`docs/usage.md`](docs/usage.md) | **Start here**: wiring, flashing, radio/Backpack setup, running the app, calibration, troubleshooting. |
| [`docs/architecture.md`](docs/architecture.md) | How it is implemented: wire formats, UID/MAC derivation, tracking maths, serial protocol, backend design, tests. |

## Try it without any hardware

```sh
cd backend
python3 -m venv .venv && . .venv/bin/activate
pip install .
esptracker --simulate --home 48.8566,2.3522,75 --video test   # then open http://127.0.0.1:8080
```

`--video test` needs ffmpeg (`sudo apt install ffmpeg`); drop it to see the synthetic horizon instead.

## Tests

```sh
make -C firmware/tests test       # C++ core (CRC, MD5/UID, MSP, CRSF, geometry, tracker, commands), needs only g++
make -C firmware/tests syntax     # compile-check src/main.cpp against stub Arduino headers
cd backend && pip install -e '.[test]' && pytest
```

## Status

Written and tested on a PC. **Not yet run on real hardware**: the firmware has not been built with
PlatformIO or flashed here, so expect to adjust pins and servo limits (see the usage guide). The
ESP-NOW receive path copies what the ELRS Backpack firmware does, see
[`docs/architecture.md`](docs/architecture.md#esp-now-reception) for the exact sources.

Supported chips: ESP32-C3, ESP32-S2, ESP32 (and the LilyGO TTGO TS v1.2 board with its screen). ESP8266 (Wemos D1 mini) is not covered yet. Bluetooth/Android
output is planned but not implemented (C3 and classic ESP32 have BLE, S2 does not).
