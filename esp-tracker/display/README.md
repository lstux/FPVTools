# esp-tracker display (LilyGO T-HMI)

A stand-alone telemetry screen for ExpressLRS drones: a LilyGO **T-HMI** listens to the radio's Backpack over
ESP-NOW, exactly like the [tracker](../firmware), and shows a HUD, a map with the drone's position, the flight
data and the radio link. It can also drive the antenna tracker's servos itself (see *Built-in antenna tracker*). No servo, no PC, no phone: the board, a USB power bank (or its own LiPo) and, for the map,
a micro-SD card.

> **Status: written and tested on a PC only.** The logic and every page are unit-tested and rendered on a PC
> (pictures below come from the real drawing code), the hardware glue is syntax-checked against stub headers,
> and GitHub Actions builds it with PlatformIO. It has **not run on a T-HMI yet**.

| HUD | Map | Data |
| --- | --- | --- |
| ![HUD](docs/01-hud.png) | ![Map](docs/02-map.png) | ![Data](docs/04-data.png) |
| **Link** | **Settings** | **Link lost: last position** |
| ![Link](docs/05-link.png) | ![Settings](docs/06-setup.png) | ![Lost](docs/08-map-lost.png) |
| **Tracker** | **Preparation (Wi-Fi tiles)** | **Firmware update** |
| ![Tracker](docs/06b-tracker.png) | ![Preparation](docs/06c-map-prep.png) | ![Update](docs/06d-update.png) |

(The map tiles in these pictures are made up by the tests; on the board they come from your SD card.)

## Hardware

LilyGO T-HMI: ESP32-S3R8 (8 MB PSRAM), 16 MB flash, 2.8" ST7789 320×240 on an 8-bit parallel bus, XPT2046
resistive touch with a stylus, micro-SD (SDMMC 1-bit), BOOT button, side button, LiPo connector. Nothing to wire.
Pins are in [`include/board.h`](include/board.h) (from LilyGO's [T-HMI repository](https://github.com/Xinyuan-LilyGO/T-HMI)).

## The SD card: same as BikeCopilot

The card layout is the one of [CYD-BikeCopilot](https://github.com/lstux/CYD-BikeCopilot) (`OSM-tiles/`), so one card
works in both projects:

```
/tiles_dark/<z>/<x>/<y>.raw     256×256, RGB565 big-endian (131072 bytes), OpenStreetMap numbering
/tiles_light/<z>/<x>/<y>.raw    same, light theme (for bright sunlight)
/tiles_osm/<z>/<x>/<y>.raw      same format, as the server drew them: preparation mode with a template without {theme}
/route.gpx                      optional: drawn on the map (track or route points)
/fpvlog/0001.csv ...            written by this firmware: one flight log per flight (see below)
```

Make the tiles with BikeCopilot's tools, from that repository's root:

```sh
pip install pillow numpy
python3 OSM-tiles/make_tiles.py --bbox LAT1 LON1 LAT2 LON2 --zoom 13 14 15 16 17 --out sd/
# or choose the areas on OSM-tiles/tiles-manager.html, which writes the commands for you
```

and copy the content of `sd/` to the root of the card (FAT32). The OpenStreetMap servers do not allow keeping
their tiles for offline use ([tile usage policy](https://operations.osmfoundation.org/policies/tiles/)): use your own
tile server, `make_tiles.py --server http://<pc>:8080` (see below). The firmware tries the zoom level you choose on
the map (13 to 17 are the useful ones); missing tiles are drawn as a faint grid, positions are still shown. A tile
missing from the theme's folder is looked for in the other theme's folder, then in `/tiles_osm`.

### Your tile server

CYD-BikeCopilot has one ready to use: [`tileserver/`](https://github.com/lstux/CYD-BikeCopilot/tree/main/tileserver)
(Docker on a PC at home: OpenStreetMap data cut out by Protomaps, drawn as 256 px PNG by TileServer GL, in the dark
and light themes of the cards). `./region.sh LON_MIN,LAT_MIN,LON_MAX,LAT_MAX` for your area, `docker compose up -d`,
done. Its address goes in `/tiles.url` at the root of the SD card: the same file as BikeCopilot, the same card works
in both.

### Preparation mode: get the tiles over Wi-Fi

No computer needed at the field: before going out, at home, let the T-HMI fetch the map of the field from your
tile server.

1. Once, in the console: `WIFI <ssid> <password>` (quotes around an SSID with spaces; the password is kept in NVS
   and never printed back). `WIFI` shows the saved network, `WIFI CLEAR` forgets it.
2. Once: `TILES http://192.168.1.20:8080` (your server) writes `/tiles.url` on the card. `TILES` shows it,
   `TILES CLEAR` removes it. A full template works too: `…/{z}/{x}/{y}.png`, with `{theme}` replaced by `dark` or
   `light` (tiles stored in `/tiles_dark` / `/tiles_light`); without `{theme}` the tiles go to `/tiles_osm` as they
   are. OpenStreetMap's servers are refused.
3. **Réglages → Préparer** (or `PREP ON`). The board leaves ESP-NOW (same radio: **no telemetry in this mode**),
   joins the Wi-Fi and opens the map with a cyan *PRÉPARATION* badge.
4. Drag the map to your flying field and change the zoom (`GOTO <lat> <lon>` in the console jumps there). Every
   tile shown that the card lacks is downloaded, converted on the board and stored, already in the map's theme with
   the `tileserver/` styles; the banner counts the tiles kept and the ones waiting. When tiles fail, a second line
   gives the reason of the last failure (`HTTP 401`, `réseau : connection refused`, `pas une image PNG`…), also
   written on the console with the tile's address: open that address in a browser to see what the server answers. Look at the field at each zoom
   you will fly with.
5. **Préparer** again (or `PREP OFF`): Wi-Fi off, ESP-NOW back.

One request at a time, an identifying User-Agent, a tile is kept once stored. If the server refuses (HTTP 403 /
418 / 429), downloads stop until you leave the mode.

## Flash

* **From the browser:** the project web site's *Flasher* page ([`flasher.html`](../../flasher.html), published by
  GitHub Actions), board "Écran LilyGO T-HMI". Chrome, Edge or Opera. It writes each part at its address, so the
  board keeps its settings (UID, Wi-Fi, touch calibration) unless you tick *Erase* in the installer.
* **Or build it:** `cd esp-tracker/display && pio run -e thmi -t upload`. If the board is not seen, hold BOOT,
  press RST, release BOOT, try again, then press RST after flashing.

### Updates from the board itself

Once flashed, the T-HMI updates over Wi-Fi from the same site: **Réglages → the info lines at the bottom
(*Mise à jour*)**, or `UPDATE` / `UPDATE INSTALL` in the console.

* It uses the saved network (`WIFI <ssid> <password>`): ESP-NOW stops meanwhile (same radio), and comes back when
  the panel is closed.
* *Vérifier* reads `firmware/thmi/manifest.json` on the site: the published version is `<version>+<commit>`, the
  same form as the one shown in Réglages (`+dev` for a local build). *Installer* downloads `firmware.bin` over
  HTTPS (GitHub's certificate authorities are in `include/rootcas.h`), checks its size and md5, writes it to the
  other app partition and restarts, with a progress bar.
* Roll back: the new firmware is kept after one minute of running; if it crashes before, the board starts the
  previous one again and says so.

## First start

1. **Touch:** it works out of the box with LilyGO's default calibration (the one HomePlanner uses). If taps land
   off target, recalibrate: *Réglages → Tactile* or the `CAL` command, three crosses to tap with the stylus
   (BOOT cancels).
2. **Bind:** open a serial console on the USB port (ESP Web Tools' "Logs & console", `pio device monitor`, or any
   terminal at 115200) and type `BIND <your bind phrase>`, the phrase of your TX module and receiver. The board
   derives the ExpressLRS UID, stores it and restarts. The phrase itself is not kept (and is shown as `BIND ***`).
   `UID a1b2c3d4e5f6` does the same with the UID directly.
3. **Radio:** *ExpressLRS Lua → Backpack → Telemetry → ESPNOW* (ExpressLRS 3.4.0 or later), as for the tracker
   ([usage guide](../docs/usage.md#4-configure-the-radio-gx12--any-elrs-tx-with-a-backpack)).

**With the tracker at the same time:** give both the same bind phrase. The Backpack sends to one address (the UID)
and both boards take that address, so both receive every packet.

## Using it

Tabs at the bottom; the side button goes to the next page, BOOT to the previous one.
The status bar shows the flight mode (green dot = armed), the flight timer or the most urgent warning
(no link, telemetry lost, battery critical / low, weak link, few satellites), the pack voltage (colour per cell),
the link quality and the satellites.

* **HUD:** artificial horizon (needs the attitude telemetry, Betaflight/INAV send it), pitch ladder, bank scale,
  heading tape with the home bearing (magenta), speed (km/h) and altitude (m above home) tapes, vertical speed,
  arrow and distance to home, consumption.
* **Carte:** tiles from the card, north up, centred on the drone. Drone (yellow arrow), home (magenta house, or a
  magenta pointer on the edge when it is off screen), breadcrumb trail, `route.gpx`, scale bar. `+` / `-` zoom;
  drag to look around, the target button comes back to the drone. When the link is lost the drone becomes a red `?`
  at its last known position.
* **Données:** altitude (baro when the FC sends it, else GPS), speed, distance, vertical speed, bearing home,
  timer, battery per cell, consumption, satellites, maxima, current or **last known position**.
* **Lien:** link quality, RSSI, SNR, antenna, TX power, RF mode, downlink, ESP-NOW packets per second, 60 s history.
* **Réglages:** dark / light tiles, brightness, flight log on/off, *Départ* (home = drone's position now),
  reset the timer and maxima, touch calibration, *Préparer* (tiles over Wi-Fi, see above), UID / SD / version /
  board battery.

**Home** is the drone's position before arming (it follows the drone until you arm, then stays). If the flight mode
is not in the telemetry, the first good GPS fix is used. **Hold the side button 2 s** to switch the board off when it
runs on its battery.

**Finding a lost drone:** the last good GPS position is kept on screen and stored in flash (every 10 s while it moves,
and as soon as the GPS stops), so it survives a reboot. `LAST` in the console prints it with an OpenStreetMap link.

## Built-in antenna tracker

The T-HMI can drive the pan/tilt itself, with the tracker firmware's engine (aiming, over-the-top flip, home,
compass north, settings) and its I2C sensor drivers, shared from `../firmware/lib`. The three expansion (Grove)
connectors carry IO15/16, IO17/18 and IO43/44:

| What | Pins | Notes |
| --- | --- | --- |
| Servos straight on GPIO | pan 15, tilt 16 | used when no PCA9685 answers |
| I2C | SDA 17, SCL 18 | PCA9685 servo board (0x40, channels 0 pan / 1 tilt), compass, accelerometer, barometer. If nothing answers, SDA and SCL are swapped automatically at boot |
| GPS module | RX 44 (GPS TX → 44), TX 43 | NMEA, speed found by itself; averages the home as on the tracker |

Power the servos from a separate 5 V supply (the PCA9685 board has a terminal for it), common ground with the T-HMI.
*Servos* on the Tracker page (or `SERVO AUTO|GPIO|PCA|OFF`) chooses the output: *auto* = PCA9685 when it answers,
else GPIO 15/16.

* **Tracker page:** state, azimuth / elevation / distance, pan / tilt and pulse widths, output, home source, compass;
  a top view with north and the drone's bearing. Buttons: *Départ* (home = drone position, `HOME DRONE`),
  *Auto / Manuel*, *Calib.* (compass calibration: start, turn the tracker in every direction, *Fin cal.*), *Servos*,
  *Sauver* (stores the tracker settings, `SAVE`).
* **One home** for the screen and the tracker: the tracker's (typed, from the cockpit, its GPS, saved) wins; without
  one, the home the screen takes at arming is given to the tracker.
* **USB speaks the tracker protocol too:** JSON events and the commands of `../firmware` (`PING`, `STATUS`,
  `HOME <lat lon alt>|DRONE|CLEAR|GPS`, `MODE`, `AIM`, `SET`, `SAVE`, `FACTORY`, `CAL MAG START|STOP|CLEAR`), so the
  [cockpit web app](../webapp) and the Python ground station work with the T-HMI plugged in instead of a tracker
  board. `HOME` and `CAL` without arguments stay the display's (home here, touch calibration); `BIND` / `UID` set
  the display's UID. Tracker settings are stored like on the tracker (`SAVE`).

## Flight log

With *Journal SD* on, each arming opens `/fpvlog/NNNN.csv` (5 lines per second, kept 10 s after disarming or losing
the link): time, armed, mode, position, satellites, GPS and relative altitude, vertical speed, speed, heading, pitch,
roll, battery (V, A, mAh), RSSI 1/2, LQ, SNR, TX power, distance home. Empty fields = no fresh value.
The cockpit web app imports these files (*Flights → Import CSV…*) to replay them on its HUD and map, and its own
recordings use the same columns.

## Console commands

`HELP`, `STAT`, `BIND <phrase>`, `UID <hex>`, `UNBIND`, `THEME DARK|LIGHT`, `BRIGHT 1-16`, `LOG ON|OFF`,
`CELLS 0-14` (battery cells, 0 = guess from the first voltage), `PAGE 0-5`, `CAL`, `HOME`, `LAST`, `RESET`, `REBOOT`,
`SERVO AUTO|GPIO|PCA|OFF`, `WIFI <ssid> <password>`, `WIFI`, `WIFI CLEAR`, `TILES <server>`, `TILES`, `TILES CLEAR`,
`PREP ON|OFF`, `GOTO <lat> <lon>`, `UPDATE`, `UPDATE INSTALL`,
plus the tracker commands above.

## How it is made

* `lib/display_core/`: everything without hardware access, plain C++11, tested on a PC: telemetry model (home,
  statistics, alerts, trail), tile cache and map composition, GPX reader, touch calibration, settings, console,
  CSV log, and a small anti-aliased renderer (`canvas`) that draws every page into an RGB565 frame buffer.
  The fonts are B612 (the cockpit font of the web ground station), converted by `tools/make_fonts.py`.
* `lib/display_core/tileprep.*` / `tilepng.cpp`: which tiles to fetch (queue, retry delay, refusal) and the PNG →
  RGB565 conversion ([PNGdec](https://github.com/bitbank2/PNGdec), Apache-2.0); `src/prep_wifi.cpp` does the Wi-Fi,
  HTTPS and SD writes in a task of its own.
* `src/main.cpp`: the T-HMI glue: ESP-NOW (same code as the tracker), TFT_eSPI only to push the frame buffer,
  XPT2046 touch, SDMMC, buttons, backlight, NVS.
* The CRSF / MSP / bind-phrase code is the tracker's (`../firmware/lib/tracker_core`).
* Frame buffer (150 KB) and tile cache (24 tiles, 3 MB) live in PSRAM; HUD redrawn at 20 fps, map at 8, other pages at 4.

```sh
make -C tests test     # unit tests
make -C tests shots    # renders every page to tests/build/png (needs Python + Pillow)
make -C tests syntax   # compile check of src/ against stub headers
make -C tests test-png PNGDEC=/path/to/PNGdec   # PNG tile -> .raw, compared with BikeCopilot's make_tiles.py
```

## Not verified yet (first things to check on the board)

Screen orientation and colour order, backlight (PWM), touch commands and default calibration, power pins and SD
pins are the ones of [HomePlanner](https://github.com/lstux/HomePlanner) (`platform/central/boards/lilygo_thmi`),
which runs on this board. Still to check:

* The display goes through TFT_eSPI here (HomePlanner drives the i80 bus itself): if the picture is upside down,
  `tft.setRotation(3)` → `1`; red and blue swapped → `TFT_RGB_ORDER` to `TFT_BGR`.
* Side button (GPIO 21, not used by HomePlanner): if the page changes on its own, flip `PIN_BTN_OK`'s active level.
* Battery voltage divider (×2), SD card speed on big tile areas.
* Preparation mode: Wi-Fi + HTTPS from the board (TLS memory next to the 3 MB tile cache), tile download speed.
* Firmware update: the whole cycle on the board (download, md5, restart, validation after a minute, roll back).
