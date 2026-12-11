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

enum Page : uint8_t { PG_HUD = 0, PG_MAP, PG_DATA, PG_LINK, PG_SETUP, PG_COUNT };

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
};

enum TouchPhase : uint8_t { TP_DOWN, TP_MOVE, TP_UP };
UiAction ui_touch(UiState &u, TouchPhase ph, int x, int y);
// Hardware buttons: next / previous page.
void ui_next_page(UiState &u, int dir);

enum UiFont : uint8_t { UF_SMALL, UF_BODY, UF_NUM, UF_BIG };
const Font &ui_font(UiFont f);

// Map helpers (also used by the firmware to decide what to preload).
bool ui_map_center(const UiState &u, double *lat, double *lon);
