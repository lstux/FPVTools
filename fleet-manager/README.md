# fleet-manager

A catalogue of your FPV drones. Plug a flight controller in: the app reads what the FC knows (firmware,
version, board, sensors, receiver protocol, VTX, settings…), creates a skeleton sheet, and you complete it by
hand (motors, props, camera, antenna, GPS model, photo…). Every connection also saves the FC configuration
(`diff all`) when it changed since the last time, so you can compare two dates side by side.

> **Status:** unit-tested against a simulated flight controller only, **not run on real hardware yet**. The
> text parsers (`status`, `get`) follow Betaflight/INAV output from memory; the raw `status` and `diff all`
> text is always stored, so nothing is lost if a parser misses something.

## Run

```sh
cd fleet-manager
python3 -m venv .venv && . .venv/bin/activate
pip install -e '.[test]'
fleetmanager serve                # web interface on http://127.0.0.1:8090
fleetmanager serve --simulate     # no hardware: "Detect drone" plugs three simulated drones in
fleetmanager serve --host 0.0.0.0 # reachable from your phone on the local network (no login!)
fleetmanager scan                 # same detection from the terminal, no browser
fleetmanager scan --no-cli        # MSP only: no config snapshot and no FC reboot
fleetmanager scan --esc           # also read the ESCs: battery connected, PROPELLERS OFF
```

Run `../udevrules.sh` once (or join the `dialout` group) to get access to the USB serial port. Close
Betaflight/INAV Configurator first: only one program can use the port.

The catalogue lives in `~/.local/share/fpvtools/fleet-manager/` (`fleet.db` + `photos/`); change it with
`--data-dir` or `$FLEET_DATA`. Back that directory up, it is your data.

## What is read automatically

| Source | Data |
|---|---|
| MSP | firmware variant and version, MSP API, board id/name, build date and git revision, craft name, FC unique id, sensors present (acc/baro/mag/GPS), VTX config (Betaflight) |
| CLI `status` | gyro / accelerometer / barometer / magnetometer chip names |
| CLI `get …` | receiver protocol (`serialrx_provider`), motor protocol and poles, GPS provider, optical flow / rangefinder hardware, blackbox device |
| CLI `diff all` | the whole non-default configuration, saved as a snapshot |
| ESC 4-way interface (opt-in) | per ESC: firmware (Bluejay, BLHeli_S, AM32), version, MCU, layout, name |

The FC unique id recognises a drone when you plug it again: automatic fields are refreshed, **what you typed is
never overwritten**. Automatic values appear in green next to the matching component ("seen by the FC").

Not readable from the FC, to type in by hand: ELRS version (read it from the radio's Lua script), GPS module
model, motor/prop/camera/antenna models.

## Calibration values

INAV rewrites some settings by itself at each calibration (`gyro_zero_x/y/z`, `ins_gravity_cmss`). They stay in
the stored text but do not create a snapshot, and the comparison ignores them unless you press "Count calibration
values". The list is `VOLATILE_SETTINGS` in `fleetmanager/volatile.py`.

## Photos from a phone

Run `fleetmanager serve --host 0.0.0.0`: it prints the address to open on the phone. The browser shrinks the photo
to 1600 px and sends it as JPEG, so HEIC pictures from an iPhone work too.

## Reading the ESCs

Tick "read ESCs" (or `--esc`). The FC switches its motor outputs to the BLHeli 4-way interface, the app reads each
ESC's bootloader and EEPROM (read commands only), tells each ESC to run its firmware again and leaves the interface.
The ESC lines are also part of the saved snapshot text, so flashing an ESC creates a new snapshot.

* **The ESCs are powered by the battery, not by USB.** Connect it, and **take the propellers off**.
* Like esc-configurator, the app waits 1.2 s for the ESCs to boot, then tries each ESC up to 5 times, 250 ms
  apart. An ESC that still does not answer is listed with the FC's answer (e.g. `ack 0x0F, the ESC bootloader
  did not answer`).
* Recognised: BLHeli_S and Bluejay (SiLabs EFM8BB10/BB21/BB51), AM32 (STM32F051 and the ARM64K signature).
  BLHeli_32 is proprietary: it shows up as "not AM32", without a version. Other MCUs are listed with their raw signature.
* Protocol and memory layouts come from the Betaflight source (`serial_4way.c`) and esc-configurator
  (`FourWay.js`, `sources/*/eeprom.js`); the version is shown as `MAIN.SUB` revision (Bluejay `0.21`, BLHeli_S `16.7`).
  INAV uses the same MSP command, but its side was not checked against its source.

## Warning: the FC reboots

Leaving the CLI makes Betaflight/INAV reboot. Detect on the bench, never while armed or flying. Untick
"full config" (or use `--no-cli`) to read through MSP only, without a reboot or a snapshot.

## Field, Tools and Links tabs

The top bar has four tabs: **Drones**, **Field**, **Tools**, **Links**.

- **Field**: map (IGN plan, OpenStreetMap or aerial photos) with a draggable pin, "My position", wind / rain / sun
  (Open-Meteo), ground altitude and drone-restriction zones (IGN, France only), geomagnetic Kp (NOAA). Everything is
  fetched by your browser, so this tab needs internet; the rest of the app stays offline. Your coordinates never go
  through the server, except for the **flight spots** you save (name, notes, position), kept in the database.
  Browsers only give "My position" to https pages or `localhost`: over the LAN, search a place or click the map.
- **Tools** and **Links**: the lists of the FPVTools site (8 tools, 96 links), copied once into the database
  (`fleetmanager/seed_data.py`) and then yours: switch **Edit** on to add, change or delete items and sections.
  What you delete does not come back. Only `http(s)` addresses are accepted.

## Layout

```
fleetmanager/msp.py       MSP v1/v2 framing and client
fleetmanager/detect.py    port discovery, MSP identity, CLI session
fleetmanager/db.py        SQLite schema, skeleton, hints, snapshots with de-duplication
fleetmanager/diffview.py  side-by-side diff for the UI
fleetmanager/server.py    FastAPI JSON API + static UI (fleetmanager/static/)
fleetmanager/seed_data.py first content of the Tools and Links tabs
fleetmanager/esc.py       ESC 4-way interface (read only)
fleetmanager/simulator.py simulated FC (MSP, CLI, 4-way), used by the tests and --simulate
tests/                    pytest
```

Tests: `pytest` (no hardware needed).

## Roadmap

ArduPilot (MAVLink); BLHeli_32 identification if a reliable marker turns up.

## Credits

Leaflet (BSD-2-Clause) is bundled in `fleetmanager/static/vendor/leaflet/`. Map data: IGN, OpenStreetMap; weather: Open-Meteo (CC BY 4.0); Kp: NOAA SWPC.


Fonts bundled in `fleetmanager/static/fonts/` (the UI works offline): Chakra Petch and JetBrains Mono, both under the
SIL Open Font License 1.1 (licence files next to them).
