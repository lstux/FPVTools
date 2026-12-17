// Renders every page with simulated telemetry, with the same drawing code as the firmware.
// Usage: shots <sd dir> <out dir>   (see `make shots`; to_png.py turns the frames into PNG files)
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "canvas.h"
#include "frames.h"
#include "telem.h"
#include "tilemap.h"
#include "ui.h"

static const char *sdDir;
static bool readTile(void *, const char *path, uint8_t *dst)
{
    char full[512];
    snprintf(full, sizeof(full), "%s%s", sdDir, path);
    FILE *fp = fopen(full, "rb");
    if (!fp) return false;
    size_t n = fread(dst, 1, TILE_BYTES, fp);
    fclose(fp);
    return n == (size_t)TILE_BYTES;
}

static uint16_t fb[SCR_W * SCR_H];
static const char *outDir;
static void save(const char *name)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/%s.rgb565", outDir, name);
    FILE *fp = fopen(p, "wb");
    if (!fp) {
        perror(p);
        exit(1);
    }
    fwrite(fb, 2, SCR_W * SCR_H, fp); // native order (little-endian PC)
    fclose(fp);
}

static uint8_t f[64];
#define FEED(expr, now)          \
    do {                         \
        size_t _n = (expr);      \
        t.onCrsf(f, _n, (now));  \
    } while (0)

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: shots <sd dir> <out dir>\n");
        return 2;
    }
    sdDir = argv[1];
    outDir = argv[2];
    char cmd[600];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", outDir);
    if (system(cmd) != 0) return 1;

    static uint8_t tileBufs[12 * TILE_BYTES];
    TileCache tiles;
    tiles.begin(tileBufs, 12, readTile, nullptr);
    tiles.setDir("/tiles_dark");
    static double routePts[2 * 400];
    GpxRoute route;
    route.begin(routePts, 400);
    {
        char p[512];
        snprintf(p, sizeof(p), "%s/route.gpx", sdDir);
        FILE *fp = fopen(p, "rb");
        char buf[256];
        size_t n;
        while (fp && (n = fread(buf, 1, sizeof(buf), fp)) > 0) route.feed(buf, n);
        if (fp) fclose(fp);
    }

    Canvas cv(fb, SCR_W, SCR_H);
    Settings s;
    settings_defaults(&s);
    s.has_uid = 1;
    const uint8_t uid[6] = {0x3a, 0x51, 0x9c, 0x07, 0xe2, 0x44};
    memcpy(s.uid, uid, 6);
    Telemetry t;
    UiState u;
    u.settings = &s;
    u.telem = &t;
    u.tiles = &tiles;
    u.route = &route;
    u.sdOk = true;
    u.espnowOn = true;
    u.logging = true;
    snprintf(u.logName, sizeof(u.logName), "/fpvlog/0012.csv");
    u.boardVolts = 3.95f;
    u.version = "0.1.0+9be31d7";

    ui_draw_splash(cv, "0.1.0", "UID 3a519c07e244 · SD ok · 182 tuiles", nullptr);
    save("00-splash");

    // ---- a flight: take-off near Angers, loop over the river
    const double hlat = 47.4784, hlon = -0.5632;
    uint32_t now = 1000;
    t.onEspNowPacket(now);
    FEED(f_mode(f, "ACRO*"), now);
    FEED(f_gps(f, hlat, hlon, 0, 0, 52, 11), now);
    FEED(f_batt(f, 16.7f, 0.4f, 0, 100), now);
    FEED(f_mode(f, "ACRO"), now += 500);
    double la = hlat, lo = hlon;
    float hdg = 60;
    for (int i = 0; i < 1200; ++i) { // 120 s at 10 Hz
        now += 100;
        t.onEspNowPacket(now);
        hdg += (i < 600) ? 0.25f : -0.35f;
        double step = 20.0 / 10; // 72 km/h
        la += step * cos(hdg * M_PI / 180) / 111320.0;
        lo += step * sin(hdg * M_PI / 180) / (111320.0 * cos(la * M_PI / 180));
        float alt = 85 + 25 * sinf(i / 150.0f);
        FEED(f_gps(f, la, lo, 72, fmodf(hdg, 360), 52 + (int)alt, 14), now);
        FEED(f_baro(f, alt, 25 * cosf(i / 150.0f) / 15.0f), now);
        FEED(f_att(f, 8, -18, fmodf(hdg, 360)), now);
        if (i % 5 == 0) FEED(f_mode(f, "ACRO"), now);
        int lq = i > 900 ? 100 - (i - 900) / 5 : 100;
        int rssi = 60 + i / 25;
        FEED(f_link(f, rssi, rssi + 3, lq < 30 ? 30 : lq, 9, 0, 7, 4, 55, 100), now);
        FEED(f_batt(f, 16.7f - i * 0.0012f, 18.5f, (uint32_t)(i * 1.1f), 80), now);
        t.tick(now);
    }
    u.now = now;

    u.page = PG_HUD;
    ui_draw(cv, u);
    save("01-hud");
    u.page = PG_MAP;
    ui_draw(cv, u);
    save("02-map");
    s.zoom = 14;
    ui_draw(cv, u);
    save("03-map-z14");
    s.zoom = 15;
    u.page = PG_DATA;
    ui_draw(cv, u);
    save("04-data");
    u.page = PG_LINK;
    ui_draw(cv, u);
    save("05-link");
    // built-in tracker (values as the firmware would fill them)
    u.trk.tracking = true;
    u.trk.home = true;
    u.trk.homeSrc = "drone";
    u.trk.geo = true;
    u.trk.az = t.bearingFromHome;
    u.trk.el = 6.2f;
    u.trk.dist = t.distHome;
    u.trk.pan = 127;
    u.trk.tilt = 6;
    u.trk.panUs = 1911;
    u.trk.tiltUs = 1569;
    u.trk.servoOut = SERVO_AUTO;
    u.trk.output = "PCA9685";
    u.trk.offset = 352;
    u.trk.mag = "QMC5883L";
    u.trk.heading = true;
    u.trk.headingDeg = 352;
    u.trk.cal = 1;
    u.trk.northAuto = true;
    u.page = PG_TRACKER;
    ui_draw(cv, u);
    save("06b-tracker");
    u.page = PG_SETUP;
    ui_draw(cv, u);
    save("06-setup");
    u.toast[0] = 0;
    // firmware update panel
    u.fw.open = true;
    u.fw.line1 = "Publiée : 0.1.0+4f2a9c1";
    u.fw.line2 = "Nouvelle version : Installer";
    u.fw.canInstall = true;
    ui_draw(cv, u);
    save("06d-update");
    u.fw.line1 = "Téléchargement et écriture : 62 %";
    u.fw.line2 = "Ne pas débrancher";
    u.fw.busy = true;
    u.fw.pct = 62;
    ui_draw(cv, u);
    save("06e-update-progress");
    u.fw = FwView();

    // preparation mode: map with the Wi-Fi banner
    u.prep.on = true;
    u.prep.online = true;
    u.prep.state = "Wi-Fi MaBox";
    u.prep.fetched = 37;
    u.prep.queued = 4;
    u.page = PG_MAP;
    ui_draw(cv, u);
    save("06c-map-prep");
    u.prep.fetched = 0;
    u.prep.failed = 3;
    u.prep.lastErr = "HTTP 401";
    ui_draw(cv, u);
    save("06f-map-prep-error");
    u.prep = PrepView();

    // low battery + weak link alerts, HUD steeply banked
    FEED(f_batt(f, 13.5f, 22, 1450, 15), now);
    FEED(f_att(f, -12, 42, 300), now);
    u.page = PG_HUD;
    ui_draw(cv, u);
    save("07-hud-alert");

    FEED(f_mode(f, "ANGL"), now);
    // link lost: map with the last known position, data page
    now += 20000;
    t.tick(now);
    u.now = now;
    u.page = PG_MAP;
    ui_draw(cv, u);
    save("08-map-lost");
    u.page = PG_DATA;
    ui_draw(cv, u);
    save("09-data-lost");

    // fresh start: no UID, no SD, no telemetry
    Telemetry t2;
    Settings s2;
    settings_defaults(&s2);
    UiState v;
    v.settings = &s2;
    v.telem = &t2;
    v.now = 5000;
    v.version = "0.1.0";
    v.page = PG_HUD;
    ui_draw(cv, v);
    save("10-hud-nothing");
    v.page = PG_MAP;
    ui_draw(cv, v);
    save("11-map-nosd");
    ui_draw_calibration(cv, 1, nullptr);
    save("12-calibration");
    printf("%d tiles loaded, %d missing, route %d points\n", (int)tiles.loads, (int)tiles.misses, route.count());
    return 0;
}
