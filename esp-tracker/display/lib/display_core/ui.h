// The five pages of the T-HMI display, drawn into a Canvas, and what a touch on them does.
// No hardware access: the firmware and the PC tests (screenshots) call the same functions.
#pragma once
#include <stdint.h>

#include "app.h"
#include "canvas.h"
#include "telem.h"
#include "tilemap.h"

static const int SCR_W = 320, SCR_H = 240;
static const int BAR_H = 20;                  // status bar
static const int TAB_H = 26;                  // page tabs
static const int CONTENT_Y = BAR_H, CONTENT_H = SCR_H - BAR_H - TAB_H;

enum Page : uint8_t { PG_HUD = 0, PG_MAP, PG_DATA, PG_LINK, PG_TRACKER, PG_SETUP, PG_COUNT };
static const int TAB_W = SCR_W / PG_COUNT;

// What the built-in antenna tracker is doing (filled by the firmware from its Tracker, for the Tracker page).
struct TrackerView {
    bool manual = false;
    bool tracking = false;      // auto mode, home set and recent drone GPS
    bool home = false;
    const char *homeSrc = "";   // "manual", "drone", "gps"
    bool geo = false;           // azimuth / elevation / distance valid
    float az = 0, el = 0, dist = 0;
    float pan = 90, tilt = 0;   // current servo angles (degrees)
    uint16_t panUs = 1500, tiltUs = 1500;
    bool flipped = false;
    uint8_t servoOut = 0;       // setting (ServoOut)
    const char *output = "";    // what is actually driven: "PCA9685", "GPIO 15/16", "aucune"
    float offset = 0;           // azimuth of pan = 0 (degrees)
    const char *mag = "";       // compass chip, "" if none
    bool heading = false;
    float headingDeg = 0;
    uint8_t cal = 0;            // 0 none, 1 calibrated, 2 running
    uint8_t calCov = 0;         // %
    bool northAuto = false;
    bool tgps = false;          // GPS module on the tracker
    uint8_t tsats = 0;
};

// Preparation mode (Wi-Fi on, tiles looked at are fetched to the card), filled by the firmware.
struct PrepView {
    bool on = false;
    bool online = false;        // connected to the Wi-Fi network
    const char *state = "";     // "connexion à MaBox…", "connecté", "OSM refuse (HTTP 429)"...
    uint32_t fetched = 0, failed = 0;
    int queued = 0;
    const char *lastErr = "";   // why the last tile failed ("HTTP 401", "réseau : connection refused"...)
};

// Firmware update panel (Réglages → version line): filled by the firmware
struct FwView {
    bool open = false;          // panel shown instead of the settings
    const char *line1 = "";     // "Publiée : 0.1.0+abc1234", "Connexion à MaBox…"
    const char *line2 = "";     // "Nouvelle version disponible", error...
    bool warn = false;          // line2 in amber
    bool busy = false;          // Wi-Fi / download in progress: buttons off
    bool canInstall = false;    // a different version is published
    int pct = -1;               // download progress, -1: none
};

struct UiState {
    // given by the firmware
    Settings *settings = nullptr;
    Telemetry *telem = nullptr;
    TileCache *tiles = nullptr;
    GpxRoute *route = nullptr;
    uint32_t now = 0;
    bool espnowOn = false;      // ESP-NOW started (needs an UID)
    bool sdOk = false;
    bool logging = false;       // a log file is open
    char logName[24] = "";
    float boardVolts = 0;       // T-HMI battery (0 = on USB / unknown)
    const char *version = "";
    TrackerView trk;
    PrepView prep;
    FwView fw;

    // owned by the UI
    uint8_t page = PG_HUD;
    bool follow = true;         // map centred on the drone
    double viewLat = 0, viewLon = 0; // map centre when not following
    int tilesFound = -1;        // tiles drawn on the last map frame
    char toast[48] = "";
    uint32_t toastUntil = 0;
    // touch drag on the map
    bool dragging = false;
    int dragX = 0, dragY = 0;
    double dragLat = 0, dragLon = 0;
    bool dragMoved = false;
};

void ui_toast(UiState &u, const char *msg, uint32_t ms = 2000);

// Draws the whole screen (status bar, page, tabs, toast).
void ui_draw(Canvas &cv, UiState &u);
// Touch calibration screen: cross number `step` (0..2) of the three.
void ui_draw_calibration(Canvas &cv, int step, const char *msg);
// Boot screen.
void ui_draw_splash(Canvas &cv, const char *version, const char *line1, const char *line2);

// What the firmware has to do after a touch.
struct UiAction {
    bool save = false;          // settings changed: write them to NVS
    bool brightness = false;    // apply settings->bright
    bool theme = false;         // tile folder changed
    bool log = false;           // start / stop the log file
    bool calibrate = false;     // run the touch calibration
    bool setHome = false;       // home = current drone position
    bool resetStats = false;
    bool servoOut = false;      // settings->servo_out changed: re-initialise the servo outputs
    bool prep = false;          // toggle the preparation mode
    bool fwCheck = false;       // update panel: read the published version (panel just opened, or "Vérifier")
    bool fwInstall = false;     // update panel: install it
    bool fwClose = false;       // update panel closed
    char cmd[32] = "";          // tracker command to run (same as typed on the USB port), e.g. "HOME DRONE"
};

enum TouchPhase : uint8_t { TP_DOWN, TP_MOVE, TP_UP };
UiAction ui_touch(UiState &u, TouchPhase ph, int x, int y);
// Hardware buttons: next / previous page.
void ui_next_page(UiState &u, int dir);

enum UiFont : uint8_t { UF_SMALL, UF_BODY, UF_NUM, UF_BIG };
const Font &ui_font(UiFont f);

// Map helpers (also used by the firmware to decide what to preload).
bool ui_map_center(const UiState &u, double *lat, double *lon);
