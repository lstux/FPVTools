// Host-side tests of the display core (no ESP toolchain): make -C esp-tracker/display/tests test
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "canvas.h"
#include "frames.h"
#include "fwmanifest.h"
#include "md5.h"
#include "telem.h"
#include "tilemap.h"
#include "tileprep.h"
#include "ui.h"

static int checks = 0, failed = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        ++checks;                                                                \
        if (!(c)) {                                                              \
            ++failed;                                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                  \
        }                                                                        \
    } while (0)
#define CHECK_NEAR(a, b, t)                                                      \
    do {                                                                         \
        ++checks;                                                                \
        double _a = (a), _b = (b);                                               \
        if (fabs(_a - _b) > (t)) {                                               \
            ++failed;                                                            \
            printf("FAIL %s:%d: %s = %g, expected %g\n", __FILE__, __LINE__, #a, _a, _b); \
        }                                                                        \
    } while (0)

static uint8_t f[64];
#define FEED(t, expr, now)            \
    do {                              \
        size_t _n = (expr);           \
        (t).onCrsf(f, _n, (now));     \
    } while (0)

static void test_armed()
{
    CHECK(Telemetry::armedFromMode("ACRO") == 1);
    CHECK(Telemetry::armedFromMode("ACRO*") == 0);
    CHECK(Telemetry::armedFromMode("OK") == 0);
    CHECK(Telemetry::armedFromMode("wait") == 0);
    CHECK(Telemetry::armedFromMode("!ERR") == 0);
    CHECK(Telemetry::armedFromMode("ANGL") == 1);
    CHECK(Telemetry::armedFromMode("") == -1);
}

static void test_telemetry()
{
    Telemetry t;
    uint32_t now = 1000;
    t.onEspNowPacket(now);
    CHECK(t.alerts(now) & AL_TLM_LOST);
    // disarmed, sitting at home with a good fix
    FEED(t, f_mode(f, "ACRO*"), now);
    CHECK(t.armed == 0);
    FEED(t, f_gps(f, 47.0, -1.5, 0, 0, 40, 4), now); // not enough satellites: no home yet
    CHECK(!t.hasHome);
    CHECK(t.alerts(now) & AL_GPS_LOW);
    FEED(t, f_gps(f, 47.0, -1.5, 0, 0, 40, 9), now);
    CHECK(t.hasHome && !t.homeLocked);
    FEED(t, f_gps(f, 47.0001, -1.5, 0, 0, 41, 9), now += 100); // the home follows until arming
    CHECK_NEAR(t.homeLat, 47.0001, 1e-6);
    // battery: 16.8 V -> 4S
    FEED(t, f_batt(f, 16.8f, 1.0f, 0, 100), now);
    CHECK(t.cells == 4);
    CHECK_NEAR(t.cellV(), 4.2, 1e-3);
    // arm: home locked, timer runs
    FEED(t, f_mode(f, "ACRO"), now += 100);
    CHECK(t.armed == 1 && t.homeLocked);
    uint32_t armedAt = now;
    // fly 1 km north (0.009 deg), 120 m higher
    for (int i = 1; i <= 100; ++i) {
        now += 100;
        t.onEspNowPacket(now);
        FEED(t, f_gps(f, 47.0001 + 0.00009 * i, -1.5, 60, 0, 41 + i * 120 / 100, 12), now);
        t.tick(now);
    }
    CHECK_NEAR(t.distHome, 1000.8, 3.0);
    CHECK_NEAR(t.bearingFromHome, 0.0, 0.1);
    CHECK_NEAR(t.bearingToHome, 180.0, 0.1);
    CHECK_NEAR(t.altRel, 120.0, 0.5);     // GPS altitude above home (no baro)
    CHECK(!t.altFromBaro);
    CHECK(t.vspeed > 5 && t.vspeed < 20); // ~12 m/s derived
    CHECK_NEAR(t.maxDist, 1000.8, 3.0);
    CHECK_NEAR(t.maxSpeed, 60.0, 0.1);
    CHECK_NEAR(t.travelled, 1000.8, 15.0);
    CHECK(t.trailCount >= 95 && t.trailCount <= 103); // every ~10 m, plus the 2 fixes before take-off
    CHECK(t.flightTime(now) == now - armedAt);
    // baro takes over the altitude
    FEED(t, f_baro(f, 95.5f, -1.5f), now);
    CHECK(t.altFromBaro);
    CHECK_NEAR(t.altRel, 95.5, 0.05);
    CHECK_NEAR(t.vspeed, -1.5, 0.01);
    // low battery and weak link
    FEED(t, f_batt(f, 13.6f, 20.0f, 1200, 20), now);   // 3.40 V per cell
    FEED(t, f_link(f, 105, 110, 40, -5, 0, 7, 3, 90, 80), now);
    uint16_t al = t.alerts(now);
    CHECK(al & AL_BATT_LOW);
    CHECK(!(al & AL_BATT_CRIT));
    CHECK(al & AL_LQ_LOW);
    CHECK(al & AL_RSSI_LOW);
    CHECK_NEAR(t.minCell, 3.4, 1e-3);
    FEED(t, f_batt(f, 13.0f, 20.0f, 1300, 10), now);   // 3.25 V
    CHECK(t.alerts(now) & AL_BATT_CRIT);
    // disarm: timer stops
    FEED(t, f_mode(f, "ACRO*"), now += 1000);
    uint32_t ft = t.flightTime(now);
    CHECK(ft == now - armedAt);
    CHECK(t.flightTime(now + 5000) == ft);
    // link lost: last position kept
    now += 5000;
    CHECK(t.alerts(now) == AL_NO_LINK);
    CHECK(t.hasLast && !t.fresh(t.t_gps, now));
    CHECK_NEAR(t.lastLat, 47.0001 + 0.009, 1e-6);
    // reset stats keeps home and last position
    t.resetStats();
    CHECK(t.flightTime(now) == 0 && t.maxDist == 0 && t.trailCount == 0 && t.hasHome && t.hasLast);
    // tick(): history one sample per second
    Telemetry h;
    h.tick(1);
    for (uint32_t ms = 1; ms <= 70000; ms += 50) h.tick(ms);
    CHECK(h.histCount == Telemetry::HIST);
    // unknown armed state: the first good fix is locked as home
    Telemetry u;
    FEED(u, f_gps(f, 45.0, 5.0, 0, 0, 200, 8), 10);
    CHECK(u.hasHome && u.homeLocked);
    // cells override
    Telemetry c;
    c.th.cells_override = 6;
    FEED(c, f_batt(c.th.cells_override ? f : f, 20.0f, 0, 0, 0), 10);
    CHECK(c.cells == 6);
    CHECK(strcmp(compass8(0), "N") == 0 && strcmp(compass8(44), "NE") == 0 && strcmp(compass8(271), "O") == 0 &&
          strcmp(compass8(359), "N") == 0 && strcmp(compass8(200), "S") == 0);
}

static void test_map_math()
{
    double x, y, la, lo;
    map_world_px(47.4784, -0.5632, 16, &x, &y); // Angers
    CHECK((int)(x / 256) == 32665 && (int)(y / 256) == 22922);
    map_latlon(x, y, 16, &la, &lo);
    CHECK_NEAR(la, 47.4784, 1e-9);
    CHECK_NEAR(lo, -0.5632, 1e-9);
    CHECK_NEAR(map_m_per_px(0, 0), 156543.03, 0.01);
    char p[64];
    map_tile_path(p, sizeof(p), "/tiles_dark", 16, 32665, 23069);
    CHECK(strcmp(p, "/tiles_dark/16/32665/23069.raw") == 0);
    int px;
    char lab[16];
    map_scale(2.0, 90, &px, lab, sizeof(lab)); // 180 m max -> 100 m
    CHECK(px == 50 && strcmp(lab, "100 m") == 0);
    map_scale(30.0, 90, &px, lab, sizeof(lab)); // 2700 m -> 2 km
    CHECK(px == 67 && strcmp(lab, "2 km") == 0);
    map_scale(1.0, 90, &px, lab, sizeof(lab)); // 90 m -> 50 m
    CHECK(px == 50 && strcmp(lab, "50 m") == 0);
}

// fake SD: a tile exists when (x + y) is even; pixel value encodes the tile and position (big endian)
static int reads = 0;
static bool fakeRead(void *, const char *path, uint8_t *dst)
{
    ++reads;
    int z, x, y;
    char dir[32];
    if (sscanf(path, "/%31[^/]/%d/%d/%d.raw", dir, &z, &x, &y) != 4) return false;
    if ((x + y) % 2) return false;
    for (int i = 0; i < TILE_PX * TILE_PX; ++i) {
        uint16_t v = (uint16_t)((x & 0xF) << 12 | (y & 0xF) << 8 | (i % 256 == 0 ? 0xFF : (i / 256) & 0xFF));
        dst[2 * i] = (uint8_t)(v >> 8);
        dst[2 * i + 1] = (uint8_t)v;
    }
    return true;
}

static void test_tiles()
{
    static uint8_t bufs[4 * TILE_BYTES];
    TileCache c;
    c.begin(bufs, 4, fakeRead, nullptr);
    reads = 0;
    const uint16_t *t = c.get(10, 2, 2);
    CHECK(t && t[0] == 0x22FF && t[256 * 5 + 3] == 0x2205); // byte order fixed
    CHECK(c.get(10, 2, 3) == nullptr);                      // missing
    CHECK(reads == 2);
    c.get(10, 2, 2);
    c.get(10, 2, 3);
    CHECK(reads == 2);  // both remembered (present and absent)
    CHECK(c.get(10, -1, 0) == nullptr && c.get(10, 1024, 0) == nullptr && reads == 2);
    c.get(10, 4, 4);
    c.get(10, 6, 6);
    c.get(10, 8, 8);    // evicts the least recently used: (2,2)
    reads = 0;
    c.get(10, 2, 3);
    CHECK(reads == 0);
    c.get(10, 2, 2);
    CHECK(reads == 1);
    c.setDir("/tiles_light");
    reads = 0;
    c.get(10, 2, 2);
    CHECK(reads == 1);

    // composition: world pixel (2*256+10, 2*256+20) at screen (100, 50) in a 200x100 canvas
    static uint16_t px[200 * 100];
    Canvas cv(px, 200, 100);
    int found = map_compose(cv, c, 10, 2 * 256 + 10, 2 * 256 + 20, 100, 50, 0, 0, 200, 100, 0x1111, 0x2222);
    // the canvas spans world x 422..621 (tiles 1 and 2), y 502..601 (tiles 1 and 2): (1,1) and (2,2) exist
    CHECK(found == 2);
    CHECK(px[50 * 200 + 100] == (uint16_t)(0x2200 | 20)); // tile (2,2), row 20, column 10
    CHECK(px[0] == (uint16_t)(0x1100 | 226));              // tile (1,1), row 226, column 166
    CHECK(px[99 * 200 + 0] == 0x1111 || px[99 * 200 + 0] == 0x2222); // tile (1,2) missing: background or grid
}

static void test_gpx()
{
    static double st[2 * 8];
    GpxRoute r;
    r.begin(st, 8);
    const char *g =
        "<?xml version=\"1.0\"?><gpx><trk><trkseg>"
        "<trkpt lat=\"47.1\" lon=\"-0.5\"><ele>10</ele></trkpt>"
        "<trkpt lon='-0.6' lat='47.2'/>"
        "<trkpt lat=\"47.2\" lon=\"-0.6\"></trkpt>"   // duplicate: skipped
        "<wpt lat=\"1\" lon=\"2\"/>"                 // waypoint: ignored
        "<rtept lat=\"47.3\" lon=\"-0.7\"/>"
        "</trkseg></trk></gpx>";
    // feed in small pieces, as read from the card
    for (size_t i = 0; i < strlen(g); i += 7) r.feed(g + i, strlen(g) - i < 7 ? strlen(g) - i : 7);
    CHECK(r.count() == 3);
    CHECK_NEAR(r.lat(1), 47.2, 1e-9);
    CHECK_NEAR(r.lon(1), -0.6, 1e-9);
    CHECK_NEAR(r.lat(2), 47.3, 1e-9);
    // more points than room: thinned, first and last kept
    r.clear();
    char buf[80];
    for (int i = 0; i < 100; ++i) {
        snprintf(buf, sizeof(buf), "<trkpt lat=\"%f\" lon=\"1\"/>", 40.0 + i * 0.01);
        r.feed(buf, strlen(buf));
    }
    CHECK(r.count() <= 8 && r.count() >= 4);
    CHECK_NEAR(r.lat(0), 40.0, 1e-9);
    CHECK_NEAR(r.lat(r.count() - 1), 40.99, 1e-9);
}

static void test_touchcal()
{
    // a panel whose raw X follows the screen y (swapped) and raw Y decreases with the screen x
    auto raw = [](int sx, int sy, int16_t *rx, int16_t *ry) {
        *rx = (int16_t)(300 + sy * 15);
        *ry = (int16_t)(3800 - sx * 11);
    };
    int16_t rx[3], ry[3];
    raw(CAL_X0, CAL_Y0, &rx[0], &ry[0]);
    raw(CAL_X1, CAL_Y0, &rx[1], &ry[1]);
    raw(CAL_X0, CAL_Y1, &rx[2], &ry[2]);
    TouchCal c;
    CHECK(touchcal_solve(rx, ry, &c));
    CHECK(c.swap == 1 && c.valid == 1);
    int16_t a, b;
    raw(200, 120, &a, &b);
    int x, y;
    touchcal_map(c, a, b, 320, 240, &x, &y);
    CHECK(abs(x - 200) <= 1 && abs(y - 120) <= 1);
    touchcal_map(c, 0, 0, 320, 240, &x, &y); // clamped
    CHECK(x >= 0 && x < 320 && y >= 0 && y < 240);
    // from the edge readings (HomePlanner / LilyGO default for the T-HMI): raw 0x90 3754..622 = x 0..319
    TouchCal e = touchcal_from_edges(3754, 622, 570, 3576, true, 320, 240);
    CHECK(e.valid && e.swap);
    touchcal_map(e, 570, 3754, 320, 240, &x, &y);   // rawX (0xD0) = top, rawY (0x90) = left
    CHECK(x == 0 && y == 0);
    touchcal_map(e, 3576, 622, 320, 240, &x, &y);
    CHECK(x == 319 && y == 239);
    touchcal_map(e, (570 + 3576) / 2, (3754 + 622) / 2, 320, 240, &x, &y);
    CHECK(abs(x - 160) <= 1 && abs(y - 120) <= 1);
    // stylus slipped: same point three times
    int16_t sx[3] = {1000, 1005, 1002}, sy[3] = {2000, 2003, 1999};
    CHECK(!touchcal_solve(sx, sy, &c));
}

static void test_console()
{
    char l[128];
    strcpy(l, "bind my secret phrase\r\n");
    ConsoleCmd c = console_parse(l);
    uint8_t uid[6];
    uid_from_phrase("my secret phrase", uid);
    CHECK(c.op == CON_BIND && memcmp(c.uid, uid, 6) == 0);
    CHECK(strstr(l + 5, "secret") == nullptr); // phrase wiped
    char e[64];
    console_echo("  BIND my secret phrase", e, sizeof(e));
    CHECK(strcmp(e, "BIND ***") == 0);
    console_echo("BINDER x", e, sizeof(e));
    CHECK(strcmp(e, "BINDER x") == 0);
    strcpy(l, "UID a1:b2:c3:d4:e5:f6");
    c = console_parse(l);
    CHECK(c.op == CON_UID && c.uid[0] == 0xa1 && c.uid[5] == 0xf6);
    strcpy(l, "theme clair");
    CHECK(console_parse(l).op == CON_THEME);
    strcpy(l, "THEME LIGHT");
    c = console_parse(l);
    CHECK(c.op == CON_THEME && c.value == 1);
    strcpy(l, "bright 17");
    CHECK(console_parse(l).op == CON_ERROR);
    strcpy(l, "bright 9");
    c = console_parse(l);
    CHECK(c.op == CON_BRIGHT && c.value == 9);
    strcpy(l, "LOG off");
    c = console_parse(l);
    CHECK(c.op == CON_LOG && c.value == 0);
    strcpy(l, "page 1");
    c = console_parse(l);
    CHECK(c.op == CON_PAGE && c.value == 1);
    strcpy(l, "cells 6");
    c = console_parse(l);
    CHECK(c.op == CON_CELLS && c.value == 6);
    strcpy(l, "BIND");
    CHECK(console_parse(l).op == CON_ERROR);
    strcpy(l, "   ");
    CHECK(console_parse(l).op == CON_NONE);
    strcpy(l, "frobnicate");
    CHECK(console_parse(l).op == CON_ERROR);
    const char *simple[] = {"HELP", "stat", "UNBIND", "cal", "last", "home", "reset", "reboot"};
    ConsoleOp ops[] = {CON_HELP, CON_STAT, CON_UNBIND, CON_CAL, CON_LAST, CON_HOME, CON_RESET, CON_REBOOT};
    for (int i = 0; i < 8; ++i) {
        strcpy(l, simple[i]);
        CHECK(console_parse(l).op == ops[i]);
    }
}

static void test_settings_and_format()
{
    Settings s;
    memset(&s, 0xAB, sizeof(s));
    CHECK(!settings_check(&s));
    CHECK(s.magic == SETTINGS_MAGIC && s.bright == 16 && s.zoom == 15 && s.log == 1 && !s.has_uid);
    s.bright = 0;
    s.zoom = 40;
    s.page = 9;
    CHECK(settings_check(&s) && s.bright == 16 && s.zoom == 15 && s.page == 0);
    char b[32], u[4];
    fmt_duration(b, sizeof(b), 247000);
    CHECK(strcmp(b, "4:07") == 0);
    fmt_duration(b, sizeof(b), 3723000);
    CHECK(strcmp(b, "1:02:03") == 0);
    fmt_dist(b, sizeof(b), u, sizeof(u), 850.4f);
    CHECK(strcmp(b, "850") == 0 && strcmp(u, "m") == 0);
    fmt_dist(b, sizeof(b), u, sizeof(u), 1250);
    CHECK(strcmp(b, "1.25") == 0 && strcmp(u, "km") == 0);
    fmt_coord(b, sizeof(b), 47.123456, -2.5);
    CHECK(strcmp(b, "47.12346 N  2.50000 O") == 0);

    Telemetry t;
    FEED(t, f_gps(f, 47.0, -1.5, 36.2f, 90, 40, 9), 1000);
    FEED(t, f_mode(f, "AN,GL"), 1000);
    char line[256];
    int n = flightlog_line(line, sizeof(line), t, 1500);
    CHECK(n > 20 && line[n - 1] == '\n');
    int commas = 0, hc = 0;
    for (int i = 0; i < n; ++i) commas += line[i] == ',';
    for (const char *p = FLIGHTLOG_HEADER; *p; ++p) hc += *p == ',';
    CHECK(commas == hc); // same number of columns, the comma in the mode is replaced
    CHECK(strstr(line, "47.0000000,-1.5000000,9,40,") != nullptr);
    struct Ctx {
        int existing;
    } ctx = {3};
    char name[32];
    flightlog_name(name, sizeof(name), [](void *c, const char *p) {
        int k = atoi(p + 8);
        return k <= ((Ctx *)c)->existing;
    }, &ctx);
    CHECK(strcmp(name, "/fpvlog/0004.csv") == 0);
}

static void test_canvas()
{
    static uint16_t px[64 * 48];
    Canvas cv(px, 64, 48);
    cv.fill(0);
    CHECK(blend565(0xFFFF, 0, 255) == 0xFFFF && blend565(0xFFFF, 0, 0) == 0);
    uint16_t half = blend565(0xFFFF, 0, 128);
    CHECK(((half >> 11) & 31) >= 15 && ((half >> 11) & 31) <= 16);
    // a filled rectangle polygon covers exactly its pixels
    float r[8] = {10, 10, 30, 10, 30, 20, 10, 20};
    cv.fillPoly(r, 4, 0xFFFF);
    int full = 0, partial = 0;
    for (int i = 0; i < 64 * 48; ++i) {
        if (px[i] == 0xFFFF) ++full;
        else if (px[i]) ++partial;
    }
    CHECK(full == 200 && partial == 0);
    // a circle: area close to pi r^2, edges anti-aliased
    cv.fill(0);
    cv.fillCircle(32, 24, 10, 0xFFFF);
    double area = 0;
    for (int i = 0; i < 64 * 48; ++i) area += ((px[i] >> 11) & 31) / 31.0;
    CHECK_NEAR(area, M_PI * 100, 6.0);
    // a ring leaves its centre empty
    cv.fill(0);
    cv.ring(32, 24, 12, 3, 0xFFFF);
    CHECK(px[24 * 64 + 32] == 0 && px[24 * 64 + 44] != 0);
    // clipping
    cv.fill(0);
    cv.setClip(0, 0, 10, 10);
    cv.fillRect(0, 0, 64, 48, 0xFFFF);
    CHECK(px[9 * 64 + 9] == 0xFFFF && px[10 * 64 + 10] == 0 && px[0 * 64 + 20] == 0);
    cv.resetClip();
    // text: measured, drawn, UTF-8 accents found
    const char *s = "Données é°";
    const char *p = s;
    int cps = 0;
    while (utf8_next(&p)) ++cps;
    CHECK(cps == 10);
    cv.fill(0);
    int w = cv.text(ui_font(UF_BODY), 2, 20, "Hé", 0xFFFF);
    CHECK(w > 10 && w < 40);
    int lit = 0;
    for (int i = 0; i < 64 * 48; ++i) lit += px[i] != 0;
    CHECK(lit > 20);
}

static void test_ui_touch()
{
    Settings s;
    settings_defaults(&s);
    Telemetry t;
    UiState u;
    u.settings = &s;
    u.telem = &t;
    // tabs
    ui_touch(u, TP_DOWN, 100, 230);
    UiAction a = ui_touch(u, TP_UP, 100, 230);
    CHECK(u.page == PG_MAP && a.save && s.page == PG_MAP);
    // zoom buttons
    ui_touch(u, TP_DOWN, 300, 40);
    a = ui_touch(u, TP_UP, 300, 40);
    CHECK(s.zoom == 16 && a.save);
    ui_touch(u, TP_DOWN, 300, 80);
    ui_touch(u, TP_UP, 300, 80);
    CHECK(s.zoom == 15);
    // drag: stops following
    FEED(t, f_gps(f, 47.0, -1.5, 0, 0, 40, 9), 10);
    ui_touch(u, TP_DOWN, 100, 100);
    ui_touch(u, TP_MOVE, 160, 100);
    ui_touch(u, TP_UP, 160, 100);
    CHECK(!u.follow && u.viewLon < -1.5);
    ui_touch(u, TP_DOWN, 300, 120);
    ui_touch(u, TP_UP, 300, 120);
    CHECK(u.follow);
    // settings page
    u.page = PG_SETUP;
    ui_touch(u, TP_DOWN, 260, 30);
    a = ui_touch(u, TP_UP, 260, 30);
    CHECK(s.theme == THEME_LIGHT && a.theme && a.save);
    ui_touch(u, TP_DOWN, 170, 70);
    a = ui_touch(u, TP_UP, 170, 70);
    CHECK(s.bright == 15 && a.brightness);
    ui_touch(u, TP_DOWN, 260, 100);
    a = ui_touch(u, TP_UP, 260, 100);
    CHECK(s.log == 0 && a.log);
    ui_touch(u, TP_DOWN, 200, 140);
    a = ui_touch(u, TP_UP, 200, 140);
    CHECK(a.calibrate);
    ui_touch(u, TP_DOWN, 280, 140);
    a = ui_touch(u, TP_UP, 280, 140);
    CHECK(a.prep && !a.calibrate);
    ui_touch(u, TP_DOWN, 50, 140);
    a = ui_touch(u, TP_UP, 50, 140);
    CHECK(a.setHome);
    // the info lines open the firmware update panel (and check at once)
    ui_touch(u, TP_DOWN, 200, 200);
    a = ui_touch(u, TP_UP, 200, 200);
    CHECK(u.fw.open && a.fwCheck);
    ui_touch(u, TP_DOWN, 160, 200);
    a = ui_touch(u, TP_UP, 160, 200);
    CHECK(!a.fwInstall); // nothing to install yet
    u.fw.canInstall = true;
    ui_touch(u, TP_DOWN, 160, 200);
    a = ui_touch(u, TP_UP, 160, 200);
    CHECK(a.fwInstall);
    u.fw.busy = true;
    ui_touch(u, TP_DOWN, 260, 200);
    a = ui_touch(u, TP_UP, 260, 200);
    CHECK(u.fw.open && !a.fwClose); // not while busy
    u.fw.busy = false;
    ui_touch(u, TP_DOWN, 260, 200);
    a = ui_touch(u, TP_UP, 260, 200);
    CHECK(!u.fw.open && a.fwClose);
    u.fw = FwView();
    ui_next_page(u, 1);
    CHECK(u.page == PG_HUD);
    ui_next_page(u, -1);
    CHECK(u.page == PG_SETUP);
}

static void test_tracker_routing()
{
    CHECK(route_to_tracker("PING"));
    CHECK(route_to_tracker("status"));
    CHECK(route_to_tracker("HOME DRONE"));
    CHECK(route_to_tracker("HOME 47.1 -1.5 40"));
    CHECK(!route_to_tracker("HOME"));          // display: home = drone position now
    CHECK(!route_to_tracker("  home  \r"));
    CHECK(route_to_tracker("CAL MAG START"));
    CHECK(!route_to_tracker("CAL"));           // display: touch calibration
    CHECK(route_to_tracker("SET offset 12"));
    CHECK(route_to_tracker("MODE AUTO") && route_to_tracker("AIM 90 10") && route_to_tracker("SAVE") && route_to_tracker("FACTORY"));
    CHECK(!route_to_tracker("BIND my phrase"));
    CHECK(!route_to_tracker("UID a1b2c3d4e5f6"));
    CHECK(!route_to_tracker("HELP") && !route_to_tracker("REBOOT") && !route_to_tracker("THEME DARK"));
    CHECK(!route_to_tracker("SETTINGS x"));    // not the SET verb
    CHECK(!route_to_tracker(""));
    char l[32];
    strcpy(l, "servo pca");
    ConsoleCmd c = console_parse(l);
    CHECK(c.op == CON_SERVO && c.value == SERVO_PCA);
    strcpy(l, "SERVO gpio");
    CHECK(console_parse(l).value == SERVO_GPIO);
    strcpy(l, "SERVO maybe");
    CHECK(console_parse(l).op == CON_ERROR);
    strcpy(l, "PAGE 5");
    c = console_parse(l);
    CHECK(c.op == CON_PAGE && c.value == 5);
    CHECK(strcmp(servo_out_name(SERVO_PCA), "PCA9685") == 0 && strcmp(servo_out_name(9), "auto") == 0);
    Settings st;
    settings_defaults(&st);
    CHECK(st.servo_out == SERVO_AUTO);
    st.servo_out = 7;
    st.page = 5;
    CHECK(settings_check(&st) && st.servo_out == SERVO_AUTO && st.page == 5);

    // tracker page buttons
    Settings ss;
    settings_defaults(&ss);
    Telemetry t;
    UiState u;
    u.settings = &ss;
    u.telem = &t;
    u.page = PG_TRACKER;
    int by = SCR_H - TAB_H - 20;
    UiAction a;
    ui_touch(u, TP_DOWN, 30, by);
    a = ui_touch(u, TP_UP, 30, by);
    CHECK(strcmp(a.cmd, "HOME DRONE") == 0);
    ui_touch(u, TP_DOWN, 95, by);
    a = ui_touch(u, TP_UP, 95, by);
    CHECK(strcmp(a.cmd, "MODE MANUAL") == 0);
    u.trk.manual = true;
    a = ui_touch(u, TP_UP, 95, by);
    CHECK(strcmp(a.cmd, "MODE AUTO") == 0);
    a = ui_touch(u, TP_UP, 160, by);           // no compass
    CHECK(a.cmd[0] == 0);
    u.trk.mag = "QMC5883L";
    a = ui_touch(u, TP_UP, 160, by);
    CHECK(strcmp(a.cmd, "CAL MAG START") == 0);
    u.trk.cal = 2;
    a = ui_touch(u, TP_UP, 160, by);
    CHECK(strcmp(a.cmd, "CAL MAG STOP") == 0);
    a = ui_touch(u, TP_UP, 220, by);
    CHECK(a.servoOut && a.save && ss.servo_out == SERVO_GPIO);
    a = ui_touch(u, TP_UP, 290, by);
    CHECK(strcmp(a.cmd, "SAVE") == 0);
    a = ui_touch(u, TP_UP, 160, 60);           // not on a button
    CHECK(a.cmd[0] == 0 && !a.save);
    // sixth tab
    ui_touch(u, TP_DOWN, 300, 230);
    ui_touch(u, TP_UP, 300, 230);
    CHECK(u.page == PG_SETUP);
    ui_touch(u, TP_DOWN, 230, 230);
    ui_touch(u, TP_UP, 230, 230);
    CHECK(u.page == PG_TRACKER);
}

static bool onlyOsm(void *, const char *path, uint8_t *dst)
{
    ++reads;
    if (strncmp(path, "/tiles_osm/", 11) != 0) return false;
    memset(dst, 0x12, TILE_BYTES);
    return true;
}

static void test_tile_prep()
{
    // visible tiles: same set as map_compose, nearest first
    TileXY v[16];
    int n = map_visible_tiles(10, 2 * 256 + 10, 2 * 256 + 20, 100, 50, 0, 0, 200, 100, v, 16);
    CHECK(n == 4);
    CHECK(v[0].z == 10 && v[0].x == 2 && v[0].y == 2); // the centre's tile first
    bool has11 = false;
    for (int i = 0; i < n; ++i) has11 = has11 || (v[i].x == 1 && v[i].y == 1);
    CHECK(has11);
    CHECK(map_visible_tiles(1, 10, 10, 100, 50, 0, 0, 200, 100, v, 16) == 1); // world edge: no x/y < 0
    CHECK(map_visible_tiles(15, 1e5, 1e5, 160, 117, 0, 20, 320, 194, v, 2) == 2); // capped
    char url[240];
    TileXY t = {16, 32665, 22922};
    char tm[200];
    CHECK(tile_template(" http://192.168.1.20:8080/\r\n", tm, sizeof(tm)));
    CHECK(strcmp(tm, "http://192.168.1.20:8080/styles/bikecopilot-{theme}/{z}/{x}/{y}.png") == 0);
    CHECK(tile_themed(tm) && !tile_forbidden(tm));
    CHECK(tile_url(url, sizeof(url), tm, t, true));
    CHECK(strcmp(url, "http://192.168.1.20:8080/styles/bikecopilot-light/16/32665/22922.png") == 0);
    CHECK(tile_template("https://t.example.net/{z}/{x}/{y}.png?k=1", tm, sizeof(tm)) && !tile_themed(tm));
    CHECK(tile_url(url, sizeof(url), tm, t, false));
    CHECK(strcmp(url, "https://t.example.net/16/32665/22922.png?k=1") == 0);
    CHECK(!tile_url(url, 16, tm, t, false));
    CHECK(!tile_template("ftp://x/{z}/{x}/{y}", tm, sizeof(tm)) && !tile_template("  ", tm, sizeof(tm)));
    CHECK(tile_template("https://tile.openstreetmap.org/{z}/{x}/{y}.png", tm, sizeof(tm)) && tile_forbidden(tm));
    CHECK(tile_template("https://b.tile-cyclosm.openstreetmap.fr/cyclosm/{z}/{x}/{y}.png", tm, sizeof(tm)) &&
          tile_forbidden(tm));
    CHECK(tile_template("http://notopenstreetmap.org/{z}/{x}/{y}.png", tm, sizeof(tm)) && !tile_forbidden(tm));
    CHECK(strstr(TILE_PREP_UA, "esp-tracker") && strstr(TILE_PREP_UA, "github.com/lstux/FPVTools"));

    // queue: one at a time, nearest first, list replaced as the view moves, retries after 30 s
    TilePrep q;
    TileXY a[3] = {{15, 1, 1}, {15, 2, 1}, {15, 1, 1}};
    q.want(a, 3, 0);
    CHECK(q.queued() == 2);                 // duplicate dropped
    TileXY got;
    CHECK(q.next(&got, 0) && tile_eq(got, a[0]));
    CHECK(!q.next(&got, 0));                // one download at a time
    q.want(a, 3, 10);                       // view unchanged: the one being fetched is not queued again
    CHECK(q.queued() == 1);
    q.done(got, true, 100);
    CHECK(q.fetched == 1);
    CHECK(q.next(&got, 100) && got.x == 2);
    q.done(got, false, 200);                // failed: not retried before 30 s
    q.want(a + 1, 1, 300);
    CHECK(!q.next(&got, 300));
    CHECK(q.next(&got, 30300) && got.x == 2);
    q.done(got, false, 30400);
    TileXY b[1] = {{15, 9, 9}};
    q.want(b, 1, 30500);                    // moved away: old tiles forgotten
    CHECK(q.queued() == 1 && q.next(&got, 30500) && got.x == 9);
    q.stop("OSM refuse (HTTP 429)");
    CHECK(q.stopped() && !q.next(&got, 40000) && strstr(q.why(), "429"));
    q.reset();
    q.want(b, 1, 40000);
    CHECK(!q.stopped() && q.next(&got, 40000));

    // console: Wi-Fi, preparation, go to
    char l[96];
    strcpy(l, "WIFI MaBox mot de passe");
    ConsoleCmd cc = console_parse(l);
    CHECK(cc.op == CON_WIFI && strcmp(cc.ssid, "MaBox") == 0 && strcmp(cc.pass, "mot de passe") == 0);
    CHECK(strstr(l + 5, "passe") == nullptr); // wiped
    strcpy(l, "wifi \"Mon iPhone\" s3cr3t");
    cc = console_parse(l);
    CHECK(cc.op == CON_WIFI && strcmp(cc.ssid, "Mon iPhone") == 0 && strcmp(cc.pass, "s3cr3t") == 0);
    strcpy(l, "WIFI OpenNet");
    cc = console_parse(l);
    CHECK(cc.op == CON_WIFI && strcmp(cc.ssid, "OpenNet") == 0 && cc.pass[0] == 0);
    strcpy(l, "WIFI \"oops");
    CHECK(console_parse(l).op == CON_ERROR);
    strcpy(l, "WIFI");
    CHECK(console_parse(l).op == CON_WIFI_SHOW);
    strcpy(l, "wifi clear");
    CHECK(console_parse(l).op == CON_WIFI_CLEAR);
    char e[64];
    console_echo("WIFI MaBox secret", e, sizeof(e));
    CHECK(strcmp(e, "WIFI ***") == 0);
    console_echo("WIFI CLEAR", e, sizeof(e));
    CHECK(strcmp(e, "WIFI CLEAR") == 0);
    strcpy(l, "PREP on");
    cc = console_parse(l);
    CHECK(cc.op == CON_PREP && cc.value == 1);
    strcpy(l, "GOTO 47.4784 -0.5632");
    cc = console_parse(l);
    CHECK(cc.op == CON_GOTO && fabs(cc.lat - 47.4784) < 1e-9 && fabs(cc.lon + 0.5632) < 1e-9);
    strcpy(l, "GOTO 47.4");
    CHECK(console_parse(l).op == CON_ERROR);
    strcpy(l, "GOTO 95 3");
    CHECK(console_parse(l).op == CON_ERROR);
    CHECK(!route_to_tracker("WIFI x y") && !route_to_tracker("PREP ON") && !route_to_tracker("GOTO 1 2"));
    strcpy(l, "TILES http://192.168.1.20:8080");
    cc = console_parse(l);
    CHECK(cc.op == CON_TILES && strcmp(cc.url, "http://192.168.1.20:8080") == 0);
    strcpy(l, "TILES https://tile.openstreetmap.org/{z}/{x}/{y}.png");
    CHECK(console_parse(l).op == CON_ERROR);
    strcpy(l, "TILES pas-une-adresse");
    CHECK(console_parse(l).op == CON_ERROR);
    strcpy(l, "TILES");
    CHECK(console_parse(l).op == CON_TILES_SHOW);
    strcpy(l, "tiles clear");
    CHECK(console_parse(l).op == CON_TILES_CLEAR);
    CHECK(!route_to_tracker("TILES http://x"));

    // fallback folders: a tile only in /tiles_osm is used; forget() makes it read again
    static uint8_t bufs[2 * TILE_BYTES];
    TileCache c;
    c.begin(bufs, 2, onlyOsm, nullptr);
    c.setDir("/tiles_dark");
    c.setFallbacks("/tiles_light", TILE_PREP_DIR);
    reads = 0;
    const uint16_t *px = c.get(12, 5, 5);
    CHECK(px && px[0] == 0x1212 && reads == 3);  // dark, light, osm
    c.get(12, 5, 5);
    CHECK(reads == 3);
    c.forget(12, 5, 5);
    c.get(12, 5, 5);
    CHECK(reads == 6);
}

static void test_fw_manifest()
{
    FwManifest m;
    const char *j = "{\n  \"name\": \"esp-tracker display (thmi)\",\n  \"version\": \"0.1.0+abc1234\",\n"
                    "  \"ota\": {\"path\": \"firmware.bin\", \"md5\": \"0123456789abcdef0123456789abcdef\", \"size\": 1234567},\n"
                    "  \"builds\": [{\"chipFamily\": \"ESP32-S3\", \"parts\": [{\"path\": \"factory.bin\", \"offset\": 0}]}]\n}";
    CHECK(fw_parse_manifest(j, &m));
    CHECK(strcmp(m.version, "0.1.0+abc1234") == 0);
    CHECK(strcmp(m.md5, "0123456789abcdef0123456789abcdef") == 0 && m.size == 1234567);
    CHECK(fw_parse_manifest("{\"version\":\"1\"}", &m) && m.size == 0 && !m.md5[0]); // no ota part: still a version
    CHECK(!fw_parse_manifest("{\"name\":\"x\"}", &m));
    CHECK(!fw_parse_manifest("", &m));
    char l[32];
    strcpy(l, "UPDATE");
    CHECK(console_parse(l).op == CON_UPDATE);
    strcpy(l, "update install");
    CHECK(console_parse(l).op == CON_UPDATE_INSTALL);
    strcpy(l, "UPDATE now");
    CHECK(console_parse(l).op == CON_ERROR);
    CHECK(!route_to_tracker("UPDATE"));
}

int main()
{
    test_armed();
    test_telemetry();
    test_map_math();
    test_tiles();
    test_gpx();
    test_touchcal();
    test_console();
    test_settings_and_format();
    test_canvas();
    test_ui_touch();
    test_tracker_routing();
    test_tile_prep();
    test_fw_manifest();
    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
