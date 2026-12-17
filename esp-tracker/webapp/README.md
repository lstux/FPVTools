# Cockpit web app (phone, tablet, no computer)

The ground station page of the [backend](../backend) without the Python program: Chrome reads the tracker board's USB
port itself. Plug an **ESP32-C3 or ESP32-S3 "mini" board** running the esp-tracker firmware into the phone or the
tablet with an OTG cable, open the page, tap **Connect** (the *Tracker* box at the top left), choose the board. HUD,
map, telemetry, flight statistics, weather and the tracker controls work as with the backend; servos are optional,
so a bare C3 is a pocket telemetry receiver.

Published by the repository's Pages workflow at **`<site>/cockpit/`** (for this repository:
`https://lstux.github.io/FPVTools/cockpit/`). Chrome offers to install it ("Add to home screen" / "Install app"):
it then opens full screen in landscape and works without network, apart from the map tiles and the
weather. **Try it without hardware: `cockpit/?sim`** (or `?sim=47.47,-0.56` to fly somewhere else).

> **Status:** tested in desktop Chromium with a simulated tracker, a fake Web Serial port fed with the firmware's
> events and a fake WebUSB chooser. **Not tried on a phone with a real board yet.** Open
> [`../tools/webtest.html`](../tools/webtest.html) on the phone first: it says whether Web Serial / WebUSB see the board.

## How the browser reaches the board

| Browser | Path | Boards |
| --- | --- | --- |
| Chrome / Edge on a computer | Web Serial API | any (native USB, CP210x, CH340…) |
| Chrome on Android | WebUSB + the USB serial drivers of [ESP Web Tools](https://github.com/esphome/esp-web-tools) | native USB (ESP32-C3, S2, S3), CP210x, CH34x, FTDI |

(Chrome on Android also has a `navigator.serial`, but it only lists Bluetooth serial ports: the app ignores it there
and uses WebUSB, as ESP Web Tools does.)
| Firefox, Safari, iPhone / iPad | none | — |

On a phone the safest choice is a board whose USB-C goes straight into the ESP32 (C3 "Super Mini", S3 mini…); boards
with a CP2102 / CH340 chip should work too (same drivers as the web flasher). The port is opened with DTR and RTS low,
as on a computer: on ESP boards these lines drive EN and IO0, and raising them can leave the chip in its bootloader. Flash it once from a computer, with the [web flasher](../../flasher.html) or
PlatformIO, and bind it: *Tracker → Bind (ExpressLRS)* takes the bind phrase from the phone (the board keeps only the UID,
the page keeps nothing; the board restarts and the app reconnects). The page reconnects by itself
to a board it was allowed to use, and keeps the screen on while connected.

**Home:** with no home set, the app takes the drone's position the first time it has a good GPS fix while disarmed
(it sits next to you before take-off). *Tracker → Use this device* sets it to the phone's position instead.

## Flight recordings

Each flight is recorded in the browser by itself: from arming to 10 s after disarming or losing the telemetry
(re-arming within those 10 s continues the same flight), 5 rows per second, kept in IndexedDB on the phone (about
0.5 MB for 10 minutes; the app asks Chrome not to clear it when space runs low). The **Flights** box at the top left
shows `REC 1:23` while recording and opens the list:

* date, duration, max distance, max height, max speed, mAh used;
* **CSV**: the same columns as the T-HMI's `/fpvlog/NNNN.csv` (plus the home position at the end), so the files go both
  ways; **GPX** with the time of each point;
* **Replay**: the whole cockpit (HUD, map with the trail, readouts) shows the flight again, with play / pause, a time
  slider and 1× to 16×; **Live** goes back to the link (the recording of a live flight goes on meanwhile);
* **Import CSV…**: T-HMI logs (from its SD card) or files exported here, to replay them the same way. The T-HMI has no
  clock and does not know the home position: its flights are dated at import and shown with the distance to home
  only;
* the *Record each flight* box turns the recording off.

Not in the backend's page (the Python ground station): there the GPX of the current flight stays the way out.

## What differs from the backend

* No goggles video from the ground station (there is none). *Display → Video → Camera on this device* can show a
  UVC capture dongle if the phone supports it (USB-C phones with a hub: one port for the board, one for the dongle).
* Weather straight from Open-Meteo; the last forecast is kept in the browser for the field without network.
* Map tiles: online OpenStreetMap, through the browser's normal HTTP cache only. The OSM tile policy does not allow
  keeping tiles for offline use, so the service worker does not store them: no map without network (the
  telemetry, the HUD and the rest still work).
* The flight GPX (*Link → Download GPX*) is made in the browser.
* Tracker firmware: the boards report `<version>+<commit>`; the app compares it with the site's
  `firmware/index.json` and, under *Link → Firmware*, says when a newer one is published, with a link to the
  flasher (USB; the T-HMI can also update itself from its Réglages).

## Files

* `station-local.js`: the transport. It replaces the backend's `static/station.js` (HTTP + WebSocket) and gives
  `app.js` the same `window.Station` object: serial / WebUSB, a JavaScript copy of the backend's state, weather and
  command checks, the simulator. `app.js`, `hud.js`, the page and the styles are the backend's, unchanged.
* `build.sh <out>`: assembles the app (backend's page + this transport + manifest, icons, service worker, USB drivers).
* `sw.js`: service worker (offline app). `vendor/esp-usb-serial/`: from ESP Web Tools, Apache-2.0.
* `flightlog.js`: flight recordings (recorder, CSV / GPX, replay, IndexedDB store, Flights box); loaded before
  `station.js`, which feeds it each snapshot and shows its replay frames instead of the live ones.
* `tests/flightlog.test.js`: recorder (start, stop, re-arming, lost telemetry), CSV round trip and T-HMI files, GPX,
  replay snapshots compared with the live ones.
* `tests/station.test.js`: `node --test esp-tracker/webapp/tests/station.test.js` (state rebuilt from the firmware's
  event fixtures, weather identical to the Python backend's on the sample answer, commands, simulator).
