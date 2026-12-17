#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "fonts_b612.h"

// ---- palette (same meaning as the web cockpit: green normal, amber caution, red warning, cyan target,
//      magenta home, yellow own aircraft) ----------------------------------------------------------------
namespace C {
const uint16_t BG = rgb565(5, 7, 10);
const uint16_t PANEL = rgb565(14, 19, 25);
const uint16_t BORDER = rgb565(32, 42, 54);
const uint16_t BTN = rgb565(26, 35, 46);
const uint16_t TXT = rgb565(243, 246, 249);
const uint16_t SEC = rgb565(142, 153, 166);
const uint16_t TER = rgb565(90, 101, 114);
const uint16_t GREEN = rgb565(46, 230, 107);
const uint16_t AMBER = rgb565(255, 176, 32);
const uint16_t RED = rgb565(255, 77, 46);
const uint16_t CYAN = rgb565(25, 211, 255);
const uint16_t MAGENTA = rgb565(255, 79, 216);
const uint16_t YELLOW = rgb565(255, 225, 77);
const uint16_t SKY = rgb565(28, 92, 168);
const uint16_t SKY_DIM = rgb565(40, 52, 66);
const uint16_t GROUND = rgb565(112, 72, 38);
const uint16_t GROUND_DIM = rgb565(48, 44, 40);
const uint16_t BLACK = 0;
const uint16_t WHITE = 0xFFFF;
const uint16_t MAP_BG = rgb565(10, 15, 20);
const uint16_t MAP_GRID = rgb565(24, 32, 40);
const uint16_t MAP_BG_L = rgb565(236, 238, 240);
const uint16_t MAP_GRID_L = rgb565(214, 218, 222);
const uint16_t ROUTE = rgb565(42, 107, 255);
} // namespace C

static const float DEG = 0.0174532925f;

const Font &ui_font(UiFont f)
{
    switch (f) {
    case UF_SMALL: return FONT_SMALL;
    case UF_BODY: return FONT_BODY;
    case UF_NUM: return FONT_NUM;
    default: return FONT_BIG;
    }
}

void ui_toast(UiState &u, const char *msg, uint32_t ms)
{
    snprintf(u.toast, sizeof(u.toast), "%s", msg);
    u.toastUntil = u.now + ms;
}

void ui_next_page(UiState &u, int dir)
{
    u.page = (uint8_t)((u.page + PG_COUNT + dir) % PG_COUNT);
}

// ---- small helpers -------------------------------------------------------------------------------------

static uint16_t cellColor(float cv)
{
    if (cv <= 0.5f) return C::SEC;
    if (cv < 3.3f) return C::RED;
    if (cv < 3.5f) return C::AMBER;
    return C::GREEN;
}

static uint16_t lqColor(int lq) { return lq >= 70 ? C::GREEN : (lq >= 50 ? C::AMBER : C::RED); }

// Up-pointing arrow (triangle with a notch), centred on (x, y), rotated by `deg` clockwise.
static void arrow(Canvas &cv, float x, float y, float size, float deg, uint16_t fill, uint16_t outline)
{
    const float shape[8] = {0, -1.0f, 0.72f, 0.85f, 0, 0.45f, -0.72f, 0.85f};
    float s = sinf(deg * DEG), c = cosf(deg * DEG);
    float pts[8], big[8];
    for (int i = 0; i < 4; ++i) {
        float px = shape[2 * i] * size, py = shape[2 * i + 1] * size;
        pts[2 * i] = x + px * c - py * s;
        pts[2 * i + 1] = y + px * s + py * c;
        float bx = shape[2 * i] * (size + 2.2f), by = shape[2 * i + 1] * (size + 2.2f);
        big[2 * i] = x + bx * c - by * s;
        big[2 * i + 1] = y + bx * s + by * c;
    }
    cv.fillPoly(big, 4, outline);
    cv.fillPoly(pts, 4, fill);
}

// House icon (home point).
static void homeIcon(Canvas &cv, float x, float y, float r, uint16_t c, uint16_t outline)
{
    cv.fillCircle(x, y, r + 1.5f, outline);
    cv.fillCircle(x, y, r, c);
    float h = r * 0.55f;
    float roof[6] = {x - h * 1.15f, y - h * 0.05f, x, y - h * 1.1f, x + h * 1.15f, y - h * 0.05f};
    cv.fillPoly(roof, 3, outline);
    cv.fillRect((int)(x - h * 0.75f), (int)(y - h * 0.1f), (int)(h * 1.5f + 1), (int)(h * 1.0f + 1), outline);
}

static void button(Canvas &cv, int x, int y, int w, int h, const char *label, bool active = false)
{
    cv.fillRoundRect(x, y, w, h, 7, active ? C::CYAN : C::BTN);
    cv.roundRect(x, y, w, h, 7, 1, active ? C::CYAN : C::BORDER);
    int ty = y + h / 2 + 5;
    cv.text(FONT_BODY, x + w / 2, ty, label, active ? C::BG : C::TXT, AL_CENTER);
}

static bool inRect(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && x < rx + rw && y >= ry && y < ry + rh; }

static float heading(const Telemetry &t, uint32_t now)
{
    if (t.fresh(t.t_att, now)) return fmodf(t.att.yaw_deg + 360.0f, 360.0f);
    return t.gps.heading_deg;
}

// ---- status bar and tabs -----------------------------------------------------------------------------

struct AlertText {
    uint16_t bit;
    const char *text;
    bool red;
};
static const AlertText ALERTS[] = {
    {AL_NO_LINK, "PAS DE LIAISON", true},       {AL_TLM_LOST, "TÉLÉMÉTRIE PERDUE", true},
    {AL_BATT_CRIT, "BATTERIE CRITIQUE", true},  {AL_LQ_LOW, "LIEN FAIBLE", false},
    {AL_BATT_LOW, "BATTERIE FAIBLE", false},    {AL_RSSI_LOW, "SIGNAL FAIBLE", false},
    {AL_GPS_LOW, "GPS : PEU DE SATELLITES", false},
};

static void statusBar(Canvas &cv, const UiState &u)
{
    const Telemetry &t = *u.telem;
    uint32_t now = u.now;
    cv.fillRect(0, 0, SCR_W, BAR_H, C::PANEL);
    cv.hline(0, BAR_H - 1, SCR_W, C::BORDER);
    char b[32];
    const int base = 15;

    // left: armed state + flight mode
    int left = 6;
    if (t.fresh(t.t_mode, now, 5000)) {
        uint16_t c = t.armed == 1 ? C::GREEN : C::SEC;
        cv.fillCircle(8, 10, 3.5f, c);
        char m[16];
        snprintf(m, sizeof(m), "%s", t.mode);
        size_t n = strlen(m);
        if (n && m[n - 1] == '*') m[n - 1] = 0;
        left = 18 + cv.text(FONT_BODY, 16, base, m, t.armed == 1 ? C::GREEN : C::TXT);
    } else {
        left = 10 + cv.text(FONT_SMALL, 6, base - 1, "—", C::TER);
    }

    // right: battery, LQ, satellites
    int x = SCR_W - 4;
    if (t.fresh(t.t_gps, now)) {
        snprintf(b, sizeof(b), "%u sat", t.gps.sats);
        x -= cv.text(FONT_SMALL, x, base - 1, b, t.gps.sats >= t.th.min_sats ? C::TXT : C::AMBER, AL_RIGHT) + 8;
    }
    if (t.fresh(t.t_link, now)) {
        snprintf(b, sizeof(b), "LQ %u", t.link.up_lq);
        x -= cv.text(FONT_SMALL, x, base - 1, b, lqColor(t.link.up_lq), AL_RIGHT) + 8;
    }
    if (t.fresh(t.t_batt, now)) {
        snprintf(b, sizeof(b), "%.1f V", t.batt.volts);
        x -= cv.text(FONT_BODY, x, base, b, cellColor(t.cellV()), AL_RIGHT) + 8;
    }

    // centre: most important alert, else the flight timer
    uint16_t al = t.alerts(now);
    const AlertText *show = nullptr;
    for (const AlertText &a : ALERTS)
        if (al & a.bit) {
            show = &a;
            break;
        }
    // the free space between the two sides
    int right = x + 4;
    int mid = (left + right) / 2, room = right - left;
    if (mid > 160 && 160 - left > room / 2) mid = 160; // stay centred when there is room
    const char *msg = nullptr;
    bool red = false, info = false;
    if (u.prep.on) { // no telemetry expected while the radio is on Wi-Fi
        msg = "PRÉPARATION";
        info = true;
    } else if (!u.settings->has_uid) {
        msg = "PAS D'UID : BIND";
    } else if (show) {
        msg = show->text;
        red = show->red;
    }
    if (msg) {
        int w = Canvas::textWidth(FONT_SMALL, msg) + 14;
        if (w > room - 4) w = room - 4;
        bool blink = red && ((now / 500) & 1);
        cv.setClip(mid - w / 2, 0, w, BAR_H);
        if (blink)
            cv.roundRect(mid - w / 2, 2, w, BAR_H - 4, 4, 1.5f, C::RED);
        else
            cv.fillRoundRect(mid - w / 2, 2, w, BAR_H - 4, 4, red ? C::RED : info ? C::CYAN : C::AMBER);
        cv.text(FONT_SMALL, mid, base - 1, msg, blink ? C::RED : C::BG, AL_CENTER);
        cv.resetClip();
    } else {
        fmt_duration(b, sizeof(b), t.flightTime(now));
        cv.text(FONT_BODY, mid, base, b, t.armed == 1 ? C::TXT : C::SEC, AL_CENTER);
    }
}

static void tabs(Canvas &cv, const UiState &u)
{
    static const char *const names[PG_COUNT] = {"HUD", "Carte", "Données", "Lien", "Tracker", "Réglages"};
    int y = SCR_H - TAB_H;
    cv.fillRect(0, y, SCR_W, TAB_H, C::PANEL);
    cv.hline(0, y, SCR_W, C::BORDER);
    for (int i = 0; i < PG_COUNT; ++i) {
        int x = i * TAB_W;
        bool on = i == u.page;
        if (i) cv.vline(x, y + 5, TAB_H - 10, C::BORDER);
        cv.text(FONT_SMALL, x + TAB_W / 2, y + 16, names[i], on ? C::CYAN : C::SEC, AL_CENTER);
        if (on) cv.fillRoundRect(x + 8, SCR_H - 3, TAB_W - 16, 3, 1.5f, C::CYAN);
    }
}

// ---- HUD ------------------------------------------------------------------------------------------------

static void hudHorizon(Canvas &cv, const Telemetry &t, uint32_t now, float cx, float cy)
{
    bool ok = t.fresh(t.t_att, now);
    float pitch = ok ? t.att.pitch_deg : 0, roll = ok ? t.att.roll_deg : 0;
    const float ppd = 3.4f; // pixels per degree of pitch
    float r = roll * DEG;
    float dx = cosf(r), dy = -sinf(r);  // along the horizon
    float nx = sinf(r), ny = cosf(r);   // towards the ground
    float hx = cx + nx * pitch * ppd, hy = cy + ny * pitch * ppd;

    cv.fillRect(0, CONTENT_Y, SCR_W, CONTENT_H, ok ? C::SKY : C::SKY_DIM);
    float g[8] = {hx - dx * 600, hy - dy * 600, hx + dx * 600, hy + dy * 600,
                  hx + dx * 600 + nx * 600, hy + dy * 600 + ny * 600, hx - dx * 600 + nx * 600, hy - dy * 600 + ny * 600};
    cv.fillPoly(g, 4, ok ? C::GROUND : C::GROUND_DIM);
    cv.line(hx - dx * 600, hy - dy * 600, hx + dx * 600, hy + dy * 600, 1.6f, C::WHITE);

    if (!ok) {
        cv.textOutlined(FONT_BODY, (int)cx, (int)cy - 24, "Pas d'attitude", C::SEC, C::BLACK, AL_CENTER);
        return;
    }
    // pitch ladder, limited to a window around the centre
    cv.setClip((int)cx - 84, (int)cy - 66, 168, 132);
    for (int p = -60; p <= 60; p += 5) {
        if (p == 0) continue;
        float off = (pitch - (float)p) * ppd;
        float lx = cx + nx * off, ly = cy + ny * off;
        float half = (p % 10 == 0) ? 26.0f : 12.0f;
        if (p < 0) { // below the horizon: dashed
            for (int s = 0; s < 3; ++s) {
                float a0 = -half + s * (2 * half / 3), a1 = a0 + 2 * half / 3 * 0.6f;
                cv.line(lx + dx * a0, ly + dy * a0, lx + dx * a1, ly + dy * a1, 1.4f, C::WHITE);
            }
        } else {
            cv.line(lx - dx * half, ly - dy * half, lx + dx * half, ly + dy * half, 1.4f, C::WHITE);
        }
        if (p % 10 == 0) {
            char b[12];
            snprintf(b, sizeof(b), "%d", p < 0 ? -p : p);
            float tx = lx + dx * (half + 11), ty = ly + dy * (half + 11);
            cv.textOutlined(FONT_SMALL, (int)tx, (int)ty + 4, b, C::WHITE, C::BLACK, AL_CENTER);
            tx = lx - dx * (half + 11);
            ty = ly - dy * (half + 11);
            cv.textOutlined(FONT_SMALL, (int)tx, (int)ty + 4, b, C::WHITE, C::BLACK, AL_CENTER);
        }
    }
    cv.resetClip();

    // roll scale (fixed) and pointer
    const float rr = 78;
    cv.arc(cx, cy, rr, 1.4f, -60, 60, C::WHITE);
    static const int ticks[] = {-60, -45, -30, -20, -10, 10, 20, 30, 45, 60};
    for (int a : ticks) {
        float len = (a % 30 == 0) ? 9.0f : 5.0f;
        float s = sinf(a * DEG), c = cosf(a * DEG);
        cv.line(cx + s * rr, cy - c * rr, cx + s * (rr + len), cy - c * (rr + len), 1.4f, C::WHITE);
    }
    float zero[6] = {cx, cy - rr - 1, cx - 5, cy - rr - 9, cx + 5, cy - rr - 9};
    cv.fillPoly(zero, 3, C::WHITE);
    float pa = -roll * DEG, ps = sinf(pa), pc = cosf(pa);
    float tip = rr - 2, base = rr - 11;
    float ptr[6] = {cx + ps * tip, cy - pc * tip, cx + ps * base + pc * 5.5f, cy - pc * base + ps * 5.5f,
                    cx + ps * base - pc * 5.5f, cy - pc * base - ps * 5.5f};
    cv.fillPoly(ptr, 3, C::YELLOW);
}

static void aircraftSymbol(Canvas &cv, float cx, float cy)
{
    const uint16_t k = C::BLACK, y = C::YELLOW;
    cv.fillRect((int)cx - 46, (int)cy - 2, 30, 5, k);
    cv.fillRect((int)cx + 16, (int)cy - 2, 30, 5, k);
    cv.fillRect((int)cx - 45, (int)cy - 1, 28, 3, y);
    cv.fillRect((int)cx + 17, (int)cy - 1, 28, 3, y);
    float w[12] = {cx - 14, cy, cx, cy + 9, cx + 14, cy, cx + 14, cy + 4, cx, cy + 13, cx - 14, cy + 4};
    float wo[12] = {cx - 16, cy - 2, cx, cy + 7, cx + 16, cy - 2, cx + 16, cy + 6, cx, cy + 15, cx - 16, cy + 6};
    cv.fillPoly(wo, 6, k);
    cv.fillPoly(w, 6, y);
    cv.fillCircle(cx, cy, 2.2f, y);
}

// Vertical tape (speed or altitude). `right`: ticks on the left side of a tape placed at the right.
static void tape(Canvas &cv, int x, int y, int w, int h, float value, bool valid, float ppu, int step, int label,
                 bool right, const char *unit, uint16_t color)
{
    cv.blendRect(x, y, w, h, C::BLACK, 120);
    float mid = y + h / 2.0f;
    cv.setClip(x, y, w, h);
    if (valid) {
        int first = (int)floorf((value - (h / 2.0f) / ppu) / step) * step;
        for (int v = first; v <= value + (h / 2.0f) / ppu + step; v += step) {
            float py = mid - (v - value) * ppu;
            bool major = v % label == 0;
            int len = major ? 8 : 4;
            if (right)
                cv.hline(x, (int)py, len, C::WHITE);
            else
                cv.hline(x + w - len, (int)py, len, C::WHITE);
            if (major) {
                char b[8];
                snprintf(b, sizeof(b), "%d", v);
                if (right)
                    cv.text(FONT_SMALL, x + 11, (int)py + 4, b, C::TXT);
                else
                    cv.text(FONT_SMALL, x + w - 11, (int)py + 4, b, C::TXT, AL_RIGHT);
            }
        }
    }
    cv.resetClip();
    // value box with a pointer towards the centre
    int bh = 24, bw = w + 4, bx = right ? x - 6 : x + 2;
    int by = (int)mid - bh / 2;
    float tri[6];
    if (right) {
        tri[0] = bx; tri[1] = mid; tri[2] = bx + 7; tri[3] = mid - 6; tri[4] = bx + 7; tri[5] = mid + 6;
    } else {
        tri[0] = bx + bw - 2; tri[1] = mid; tri[2] = bx + bw - 9; tri[3] = mid - 6; tri[4] = bx + bw - 9; tri[5] = mid + 6;
    }
    cv.fillRoundRect(right ? bx + 6 : bx, by, bw - 6, bh, 3, C::BLACK);
    cv.fillPoly(tri, 3, C::BLACK);
    cv.roundRect(right ? bx + 6 : bx, by, bw - 6, bh, 3, 1, color);
    char b[10];
    if (valid)
        snprintf(b, sizeof(b), "%d", (int)lroundf(value));
    else
        snprintf(b, sizeof(b), "---");
    cv.text(FONT_NUM, right ? bx + 6 + (bw - 6) / 2 : bx + (bw - 6) / 2, by + 19, b, valid ? C::TXT : C::TER, AL_CENTER);
    cv.textOutlined(FONT_SMALL, right ? x + w / 2 : x + w / 2, y + 12, unit, C::SEC, C::BLACK, AL_CENTER);
}

static void headingTape(Canvas &cv, float hdg, bool valid, float homeBrg, bool home, int y)
{
    const int h = 20, x0 = 60, w = 200;
    const float ppd = 2.4f;
    cv.blendRect(x0, y, w, h, C::BLACK, 130);
    cv.setClip(x0, y, w, h);
    float mid = x0 + w / 2.0f;
    if (valid) {
        int first = (int)floorf((hdg - w / 2 / ppd) / 5) * 5;
        for (int a = first; a <= hdg + w / 2 / ppd + 5; a += 5) {
            float px = mid + (a - hdg) * ppd;
            int an = ((a % 360) + 360) % 360;
            if (an % 30 == 0) {
                cv.vline((int)px, y + h - 6, 6, C::WHITE);
                char b[6];
                const char *lab = an == 0 ? "N" : an == 90 ? "E" : an == 180 ? "S" : an == 270 ? "O" : nullptr;
                if (!lab) {
                    snprintf(b, sizeof(b), "%d", an / 10);
                    lab = b;
                }
                cv.text(FONT_SMALL, (int)px, y + 11, lab, an % 90 == 0 ? C::CYAN : C::TXT, AL_CENTER);
            } else if (an % 10 == 0) {
                cv.vline((int)px, y + h - 4, 4, C::WHITE);
            } else {
                cv.vline((int)px, y + h - 2, 2, C::SEC);
            }
        }
        if (home) {
            float d = fmodf(homeBrg - hdg + 540.0f, 360.0f) - 180.0f;
            float px = mid + d * ppd;
            if (px < x0 + 6) px = x0 + 6;
            if (px > x0 + w - 6) px = x0 + w - 6;
            float m[6] = {px, (float)y + h - 1, px - 5, (float)y + h - 8, px + 5, (float)y + h - 8};
            cv.fillPoly(m, 3, C::MAGENTA);
        }
    }
    cv.resetClip();
    char b[8];
    snprintf(b, sizeof(b), valid ? "%03d" : "---", valid ? ((int)lroundf(hdg) % 360) : 0);
    cv.fillRoundRect((int)mid - 22, y, 44, h + 2, 3, C::BLACK);
    cv.roundRect((int)mid - 22, y, 44, h + 2, 3, 1, C::TXT);
    cv.text(FONT_BODY, (int)mid, y + 16, b, valid ? C::TXT : C::TER, AL_CENTER);
}

static void pageHud(Canvas &cv, UiState &u)
{
    const Telemetry &t = *u.telem;
    uint32_t now = u.now;
    float cx = SCR_W / 2.0f, cy = CONTENT_Y + 104.0f;
    hudHorizon(cv, t, now, cx, cy);
    aircraftSymbol(cv, cx, cy);

    bool gps = t.fresh(t.t_gps, now);
    bool alt = t.fresh(t.t_baro, now) || (gps && t.hasHome);
    float hdg = heading(t, now);
    bool hdgOk = t.fresh(t.t_att, now) || gps;
    headingTape(cv, hdg, hdgOk, t.bearingToHome, t.hasHome && gps, CONTENT_Y + 2);
    tape(cv, 0, CONTENT_Y + 26, 52, 136, gps ? t.gps.groundspeed_kmh : 0, gps, 1.6f, 5, 20, false, "km/h", C::GREEN);
    tape(cv, SCR_W - 52, CONTENT_Y + 26, 52, 136, t.altRel, alt, 1.6f, 5, 20, true, "m", C::GREEN);

    // vertical speed under the altitude tape
    char b[24];
    if (alt || t.fresh(t.t_vspeed, now)) {
        snprintf(b, sizeof(b), "%+.1f", t.vspeed);
        cv.textOutlined(FONT_BODY, SCR_W - 26, CONTENT_Y + 178, b, fabsf(t.vspeed) < 0.3f ? C::SEC : C::TXT, C::BLACK, AL_CENTER);
    }

    // bottom left: home arrow and distance
    int by = CONTENT_Y + CONTENT_H - 6;
    if (t.hasHome && gps) {
        float rel = t.bearingToHome - (hdgOk ? hdg : 0);
        arrow(cv, 70, by - 9, 9, rel, C::MAGENTA, C::BLACK);
        char unit[4];
        fmt_dist(b, sizeof(b), unit, sizeof(unit), t.distHome);
        int w = cv.textOutlined(FONT_NUM, 84, by, b, C::TXT, C::BLACK);
        cv.textOutlined(FONT_SMALL, 86 + w, by, unit, C::SEC, C::BLACK);
    }
    // bottom right: consumption
    if (t.fresh(t.t_batt, now)) {
        snprintf(b, sizeof(b), "%lu mAh", (unsigned long)t.batt.mah);
        cv.textOutlined(FONT_SMALL, SCR_W - 62, by, b, C::TXT, C::BLACK, AL_RIGHT);
    }
}

// ---- map ---------------------------------------------------------------------------------------------------

bool ui_map_center(const UiState &u, double *lat, double *lon)
{
    const Telemetry &t = *u.telem;
    if (!u.follow) {
        *lat = u.viewLat;
        *lon = u.viewLon;
        return true;
    }
    if (t.hasLast) {
        *lat = t.lastLat;
        *lon = t.lastLon;
        return true;
    }
    if (t.hasHome) {
        *lat = t.homeLat;
        *lon = t.homeLon;
        return true;
    }
    return false;
}

static const int MAP_BTN_X = SCR_W - 40, MAP_BTN_W = 34;
static const int MAP_PLUS_Y = CONTENT_Y + 6, MAP_MINUS_Y = CONTENT_Y + 46, MAP_CENTER_Y = CONTENT_Y + 86;

static void pageMap(Canvas &cv, UiState &u)
{
    const Telemetry &t = *u.telem;
    Settings &s = *u.settings;
    uint32_t now = u.now;
    bool light = s.theme == THEME_LIGHT;
    int z = s.zoom;
    float cx = SCR_W / 2.0f, cy = CONTENT_Y + CONTENT_H / 2.0f;
    double clat, clon;
    bool have = ui_map_center(u, &clat, &clon);
    if (!have) {
        clat = 46.6;
        clon = 2.4; // France, until a position arrives
    }
    double wx, wy;
    map_world_px(clat, clon, z, &wx, &wy);
    cv.setClip(0, CONTENT_Y, SCR_W, CONTENT_H);
    if (u.tiles && u.sdOk)
        u.tilesFound = map_compose(cv, *u.tiles, z, wx, wy, (int)cx, (int)cy, 0, CONTENT_Y, SCR_W, CONTENT_H,
                                   light ? C::MAP_BG_L : C::MAP_BG, light ? C::MAP_GRID_L : C::MAP_GRID);
    else {
        u.tilesFound = 0;
        cv.fillRect(0, CONTENT_Y, SCR_W, CONTENT_H, light ? C::MAP_BG_L : C::MAP_BG);
        for (int gx = 0; gx < SCR_W; gx += 64) cv.vline(gx, CONTENT_Y, CONTENT_H, light ? C::MAP_GRID_L : C::MAP_GRID);
        for (int gy = CONTENT_Y; gy < CONTENT_Y + CONTENT_H; gy += 64) cv.hline(0, gy, SCR_W, light ? C::MAP_GRID_L : C::MAP_GRID);
    }
    auto toScreen = [&](double la, double lo, float *sx, float *sy) {
        double px, py;
        map_world_px(la, lo, z, &px, &py);
        *sx = (float)(px - wx + cx);
        *sy = (float)(py - wy + cy);
    };

    // route from the SD card
    if (u.route && u.route->count() > 1) {
        float prevx = 0, prevy = 0;
        for (int i = 0; i < u.route->count(); ++i) {
            float sx, sy;
            toScreen(u.route->lat(i), u.route->lon(i), &sx, &sy);
            if (i) {
                bool vis = !((prevx < -50 && sx < -50) || (prevx > SCR_W + 50 && sx > SCR_W + 50) ||
                             (prevy < -50 && sy < -50) || (prevy > SCR_H + 50 && sy > SCR_H + 50));
                if (vis && fabsf(sx - prevx) < 4000 && fabsf(sy - prevy) < 4000)
                    cv.line(prevx, prevy, sx, sy, 3.0f, C::ROUTE, 200);
            }
            prevx = sx;
            prevy = sy;
        }
    }
    // breadcrumb trail
    if (t.trailCount > 1) {
        float px = 0, py = 0;
        for (int i = 0; i < t.trailCount; ++i) {
            const TrailPoint &p = t.trailAt(i);
            float sx, sy;
            toScreen(p.lat, p.lon, &sx, &sy);
            if (i && fabsf(sx - px) < 2000 && fabsf(sy - py) < 2000) cv.line(px, py, sx, sy, 2.0f, light ? C::RED : C::YELLOW, 170);
            px = sx;
            py = sy;
        }
    }
    float hx = 0, hy = 0, dxs = 0, dys = 0;
    if (t.hasHome) toScreen(t.homeLat, t.homeLon, &hx, &hy);
    if (t.hasLast) toScreen(t.lastLat, t.lastLon, &dxs, &dys);
    if (t.hasHome && t.hasLast) { // dashed line home -> drone
        float ddx = dxs - hx, ddy = dys - hy, len = sqrtf(ddx * ddx + ddy * ddy);
        if (len > 20 && len < 3000) {
            int n = (int)(len / 8);
            for (int i = 0; i < n; i += 2) {
                float a = (float)i / n, b = (float)(i + 1) / n;
                cv.line(hx + ddx * a, hy + ddy * a, hx + ddx * b, hy + ddy * b, 1.5f, C::MAGENTA, 200);
            }
        }
    }
    if (t.hasHome) {
        const float mx0 = 14, mx1 = MAP_BTN_X - 14, my0 = CONTENT_Y + 14, my1 = CONTENT_Y + CONTENT_H - 40;
        if (hx >= mx0 - 7 && hx <= mx1 + 7 && hy >= my0 - 7 && hy <= my1 + 7) {
            homeIcon(cv, hx, hy, 7, C::MAGENTA, C::BLACK);
        } else { // off screen: pointer on the edge, in the direction of home
            float vx = hx - cx, vy = hy - cy;
            float k = 1e9f;
            if (vx > 0) k = fminf(k, (mx1 - cx) / vx);
            if (vx < 0) k = fminf(k, (mx0 - cx) / vx);
            if (vy > 0) k = fminf(k, (my1 - cy) / vy);
            if (vy < 0) k = fminf(k, (my0 - cy) / vy);
            float ex = cx + vx * k, ey = cy + vy * k;
            arrow(cv, ex, ey, 8, atan2f(vx, -vy) / DEG, C::MAGENTA, C::BLACK);
        }
    }
    if (t.hasLast) {
        bool live = t.fresh(t.t_gps, now);
        float hdg = t.gps.heading_deg;
        if (live)
            arrow(cv, dxs, dys, 11, hdg, C::YELLOW, C::BLACK);
        else { // last known position
            cv.fillCircle(dxs, dys, 9, C::BLACK);
            cv.fillCircle(dxs, dys, 7, C::RED);
            cv.text(FONT_BODY, (int)dxs, (int)dys + 5, "?", C::WHITE, AL_CENTER);
        }
    }

    // scale bar
    int spx;
    char lab[16];
    map_scale(map_m_per_px(clat, z), 90, &spx, lab, sizeof(lab));
    int sy = CONTENT_Y + CONTENT_H - 34;
    uint16_t ink = light ? C::BLACK : C::WHITE, halo = light ? C::WHITE : C::BLACK;
    cv.fillRect(7, sy - 1, spx + 2, 5, halo);
    cv.fillRect(8, sy, spx, 3, ink);
    cv.textOutlined(FONT_SMALL, 10 + spx, sy + 5, lab, ink, halo);

    // info strip
    int iy = CONTENT_Y + CONTENT_H - 22;
    cv.blendRect(0, iy, SCR_W, 22, C::BLACK, 170);
    char b[40], unit[4];
    int x = 6;
    if (t.hasHome && t.hasLast) {
        homeIcon(cv, x + 6, iy + 11, 5, C::MAGENTA, C::BLACK);
        fmt_dist(b, sizeof(b), unit, sizeof(unit), t.distHome);
        x += 15;
        x += cv.text(FONT_BODY, x, iy + 16, b, C::TXT) + 2;
        x += cv.text(FONT_SMALL, x, iy + 16, unit, C::SEC) + 10;
    }
    if (t.fresh(t.t_baro, now) || (t.hasHome && t.fresh(t.t_gps, now))) {
        snprintf(b, sizeof(b), "%d", (int)lroundf(t.altRel));
        x += cv.text(FONT_BODY, x, iy + 16, b, C::TXT) + 2;
        x += cv.text(FONT_SMALL, x, iy + 16, "m", C::SEC) + 10;
    }
    if (t.fresh(t.t_gps, now)) {
        snprintf(b, sizeof(b), "%d", (int)lroundf(t.gps.groundspeed_kmh));
        x += cv.text(FONT_BODY, x, iy + 16, b, C::TXT) + 2;
        x += cv.text(FONT_SMALL, x, iy + 16, "km/h", C::SEC) + 10;
    } else if (t.hasLast) {
        x += cv.text(FONT_SMALL, x, iy + 15, "dernière position", C::AMBER) + 10;
    }
    snprintf(b, sizeof(b), "z%d", z);
    cv.text(FONT_SMALL, SCR_W - 6, iy + 15, b, C::SEC, AL_RIGHT);
    cv.textOutlined(FONT_SMALL, SCR_W - 4, iy - 4, "© OpenStreetMap", ink, halo, AL_RIGHT);

    if (u.prep.on) {
        char m[72];
        int k = snprintf(m, sizeof(m), "%s", u.prep.state);
        if (u.prep.fetched || u.prep.queued || u.prep.failed)
            k += snprintf(m + k, sizeof(m) - k, " · %lu gardée%s", (unsigned long)u.prep.fetched, u.prep.fetched > 1 ? "s" : "");
        if (u.prep.queued) snprintf(m + k, sizeof(m) - k, " · %d en file", u.prep.queued);
        int w = Canvas::textWidth(FONT_SMALL, m) + 14;
        if (w > MAP_BTN_X - 12) w = MAP_BTN_X - 12;
        cv.fillRoundRect(6, CONTENT_Y + 6, w, 20, 5, C::BLACK, 200);
        cv.setClip(6, CONTENT_Y + 6, w - 4, 20);
        cv.text(FONT_SMALL, 13, CONTENT_Y + 20, m, u.prep.online ? C::CYAN : C::AMBER);
        cv.setClip(0, CONTENT_Y, SCR_W, CONTENT_H);
        if (u.prep.failed && u.prep.lastErr && u.prep.lastErr[0]) { // why the tiles do not come
            snprintf(m, sizeof(m), "%lu échec%s : %s", (unsigned long)u.prep.failed, u.prep.failed > 1 ? "s" : "", u.prep.lastErr);
            w = Canvas::textWidth(FONT_SMALL, m) + 14;
            if (w > MAP_BTN_X - 12) w = MAP_BTN_X - 12;
            cv.fillRoundRect(6, CONTENT_Y + 30, w, 20, 5, C::BLACK, 200);
            cv.setClip(6, CONTENT_Y + 30, w - 4, 20);
            cv.text(FONT_SMALL, 13, CONTENT_Y + 44, m, C::AMBER);
            cv.setClip(0, CONTENT_Y, SCR_W, CONTENT_H);
        }
    } else if (!u.sdOk || u.tilesFound == 0) {
        const char *m = !u.sdOk ? "Pas de carte SD" : "Pas de tuiles ici";
        cv.fillRoundRect(6, CONTENT_Y + 6, Canvas::textWidth(FONT_SMALL, m) + 14, 20, 5, C::BLACK, 190);
        cv.text(FONT_SMALL, 13, CONTENT_Y + 20, m, C::AMBER);
    } else if (!have) {
        cv.fillRoundRect(6, CONTENT_Y + 6, 136, 20, 5, C::BLACK, 190);
        cv.text(FONT_SMALL, 13, CONTENT_Y + 20, "En attente du GPS", C::AMBER);
    }
    cv.resetClip();

    // buttons
    button(cv, MAP_BTN_X, MAP_PLUS_Y, MAP_BTN_W, 34, "+");
    button(cv, MAP_BTN_X, MAP_MINUS_Y, MAP_BTN_W, 34, "-");
    if (!u.follow) {
        button(cv, MAP_BTN_X, MAP_CENTER_Y, MAP_BTN_W, 34, "", true);
        cv.ring(MAP_BTN_X + 17, MAP_CENTER_Y + 17, 7, 2, C::BG);
        cv.fillCircle(MAP_BTN_X + 17, MAP_CENTER_Y + 17, 2.5f, C::BG);
    }
}

// ---- data -----------------------------------------------------------------------------------------------------

static void card(Canvas &cv, int x, int y, int w, int h, const char *label, const char *value, const char *unit,
                 uint16_t color, const char *sub = nullptr)
{
    cv.fillRoundRect(x, y, w, h, 6, C::PANEL);
    cv.roundRect(x, y, w, h, 6, 1, C::BORDER);
    cv.text(FONT_SMALL, x + 7, y + 14, label, C::SEC);
    if (sub) cv.text(FONT_SMALL, x + w - 6, y + 14, sub, C::SEC, AL_RIGHT);
    int vw = cv.text(FONT_NUM, x + 7, y + h - 9, value, color);
    if (unit && *unit) cv.text(FONT_SMALL, x + 10 + vw, y + h - 9, unit, C::SEC);
}

static void pageData(Canvas &cv, UiState &u)
{
    const Telemetry &t = *u.telem;
    uint32_t now = u.now;
    cv.fillRect(0, CONTENT_Y, SCR_W, CONTENT_H, C::BG);
    const int cw = 102, ch = 46, gx = 4, x0 = 4, y0 = CONTENT_Y + 4;
    char v[24], unit[8], sub[16];
    bool gps = t.fresh(t.t_gps, now);
    bool alt = t.fresh(t.t_baro, now) || (gps && t.hasHome);
    bool bat = t.fresh(t.t_batt, now);
    const char *dash = "---";

    // row 1
    snprintf(v, sizeof(v), "%d", (int)lroundf(t.altRel));
    card(cv, x0, y0, cw, ch, "Altitude", alt ? v : dash, "m", alt ? C::TXT : C::TER, alt ? (t.altFromBaro ? "baro" : "GPS") : nullptr);
    snprintf(v, sizeof(v), "%d", (int)lroundf(t.gps.groundspeed_kmh));
    card(cv, x0 + cw + gx, y0, cw, ch, "Vitesse", gps ? v : dash, "km/h", gps ? C::TXT : C::TER);
    fmt_dist(v, sizeof(v), unit, sizeof(unit), t.distHome);
    card(cv, x0 + 2 * (cw + gx), y0, cw, ch, "Distance", (gps && t.hasHome) ? v : dash, unit, (gps && t.hasHome) ? C::TXT : C::TER);
    // row 2
    int y1 = y0 + ch + 4;
    snprintf(v, sizeof(v), "%+.1f", t.vspeed);
    card(cv, x0, y1, cw, ch, "Vario", alt ? v : dash, "m/s", alt ? C::TXT : C::TER);
    snprintf(v, sizeof(v), "%03d", (int)lroundf(t.bearingToHome) % 360);
    snprintf(sub, sizeof(sub), "%s", compass8(t.bearingToHome));
    card(cv, x0 + cw + gx, y1, cw, ch, "Cap retour", (gps && t.hasHome) ? v : dash, "°", (gps && t.hasHome) ? C::MAGENTA : C::TER,
         (gps && t.hasHome) ? sub : nullptr);
    fmt_duration(v, sizeof(v), t.flightTime(now));
    card(cv, x0 + 2 * (cw + gx), y1, cw, ch, "Chrono", v, "", t.armed == 1 ? C::GREEN : C::TXT);
    // row 3
    int y2 = y1 + ch + 4;
    // per cell is what matters; the pack voltage goes in the corner
    bool pc = bat && t.cells;
    snprintf(v, sizeof(v), pc ? "%.2f" : "%.1f", pc ? t.cellV() : t.batt.volts);
    snprintf(sub, sizeof(sub), "%.1f V", t.batt.volts);
    card(cv, x0, y2, cw, ch, "Batterie", bat ? v : dash, pc ? "V/él" : "V", bat ? cellColor(t.cellV()) : C::TER, pc ? sub : nullptr);
    snprintf(v, sizeof(v), "%lu", (unsigned long)t.batt.mah);
    snprintf(sub, sizeof(sub), "%.1f A", t.batt.amps);
    card(cv, x0 + cw + gx, y2, cw, ch, "Conso.", bat ? v : dash, "mAh", bat ? C::TXT : C::TER, bat ? sub : nullptr);
    snprintf(v, sizeof(v), "%u", t.gps.sats);
    card(cv, x0 + 2 * (cw + gx), y2, cw, ch, "Satellites", gps ? v : dash, "", gps ? (t.gps.sats >= t.th.min_sats ? C::TXT : C::AMBER) : C::TER);

    // maxima and last position
    int ly = y2 + ch + 15;
    char m1[16], u1[4], m2[16], u2[4];
    fmt_dist(m1, sizeof(m1), u1, sizeof(u1), t.maxDist);
    fmt_dist(m2, sizeof(m2), u2, sizeof(u2), t.travelled);
    char line[96];
    snprintf(line, sizeof(line), "Max  %d m · %s %s · %d km/h · total %s %s", (int)lroundf(t.maxAlt), m1, u1,
             (int)lroundf(t.maxSpeed), m2, u2);
    cv.text(FONT_SMALL, 6, ly, line, C::SEC);
    if (t.hasLast) {
        char c[48];
        fmt_coord(c, sizeof(c), t.lastLat, t.lastLon);
        uint32_t age = (now - t.t_last) / 1000;
        if (gps)
            snprintf(line, sizeof(line), "Position  %s", c);
        else if (!t.t_last)
            snprintf(line, sizeof(line), "Dernière  %s  (mémorisée)", c);
        else if (age < 120)
            snprintf(line, sizeof(line), "Dernière  %s  (%lu s)", c, (unsigned long)age);
        else
            snprintf(line, sizeof(line), "Dernière  %s  (%lu min)", c, (unsigned long)(age / 60));
        cv.text(FONT_SMALL, 6, ly + 15, line, gps ? C::SEC : C::AMBER);
    }
}

// ---- link -------------------------------------------------------------------------------------------------------

static void pageLink(Canvas &cv, UiState &u)
{
    const Telemetry &t = *u.telem;
    uint32_t now = u.now;
    cv.fillRect(0, CONTENT_Y, SCR_W, CONTENT_H, C::BG);
    bool l = t.fresh(t.t_link, now);
    char b[48];
    int y = CONTENT_Y + 4;

    // big LQ and RSSI
    cv.fillRoundRect(4, y, 150, 96, 6, C::PANEL);
    cv.roundRect(4, y, 150, 96, 6, 1, C::BORDER);
    cv.text(FONT_SMALL, 12, y + 15, "Qualité du lien", C::SEC);
    snprintf(b, sizeof(b), "%u", t.link.up_lq);
    int w = cv.text(FONT_BIG, 12, y + 50, l ? b : "---", l ? lqColor(t.link.up_lq) : C::TER);
    cv.text(FONT_BODY, 16 + w, y + 50, "%", C::SEC);
    int rssi = t.link.antenna ? t.link.up_rssi2_dbm : t.link.up_rssi1_dbm;
    snprintf(b, sizeof(b), "%d dBm", rssi);
    cv.text(FONT_SMALL, 12, y + 70, "RSSI", C::SEC);
    cv.text(FONT_BODY, 50, y + 72, l ? b : "---", l ? (rssi < t.th.rssi_low ? C::AMBER : C::TXT) : C::TER);
    snprintf(b, sizeof(b), "SNR %d dB  ant. %u", t.link.up_snr, t.link.antenna + 1);
    cv.text(FONT_SMALL, 12, y + 90, l ? b : "", C::SEC);

    // details
    int x = 162;
    cv.fillRoundRect(x, y, 154, 96, 6, C::PANEL);
    cv.roundRect(x, y, 154, 96, 6, 1, C::BORDER);
    struct Row {
        const char *k;
        char v[24];
    } rows[5];
    rows[0].k = "Puissance TX";
    snprintf(rows[0].v, sizeof(rows[0].v), l ? "%u mW" : "---", crsf_tx_power_mw(t.link.tx_power_idx));
    rows[1].k = "Mode RF";
    snprintf(rows[1].v, sizeof(rows[1].v), l ? "%u" : "---", t.link.rf_mode);
    rows[2].k = "RSSI 1/2";
    snprintf(rows[2].v, sizeof(rows[2].v), l ? "%d/%d" : "---", t.link.up_rssi1_dbm, t.link.up_rssi2_dbm);
    rows[3].k = "Retour";
    snprintf(rows[3].v, sizeof(rows[3].v), l ? "%d dBm %u%%" : "---", t.link.dn_rssi_dbm, t.link.dn_lq);
    rows[4].k = "ESP-NOW";
    snprintf(rows[4].v, sizeof(rows[4].v), "%u paq/s", t.rxRate);
    for (int i = 0; i < 5; ++i) {
        cv.text(FONT_SMALL, x + 8, y + 17 + i * 18, rows[i].k, C::SEC);
        cv.text(FONT_SMALL, x + 146, y + 17 + i * 18, rows[i].v, C::TXT, AL_RIGHT);
    }

    // history: LQ (bars) and RSSI (line), last 60 s
    int gy = y + 102, gh = CONTENT_H - 110, gw = 312, gx = 4;
    cv.fillRoundRect(gx, gy, gw, gh, 6, C::PANEL);
    cv.roundRect(gx, gy, gw, gh, 6, 1, C::BORDER);
    cv.text(FONT_SMALL, gx + 8, gy + 14, "LQ et RSSI, 60 s", C::SEC);
    int px0 = gx + 8, pw = gw - 16, py0 = gy + 20, ph = gh - 26;
    cv.hline(px0, py0 + ph / 2, pw, C::BORDER);
    float bw = (float)pw / Telemetry::HIST;
    int off = Telemetry::HIST - t.histCount;
    float prevx = -1, prevy = 0;
    for (int i = 0; i < t.histCount; ++i) {
        float bx = px0 + (off + i) * bw;
        int lq = t.lqHist[i];
        int hgt = lq * ph / 100;
        if (hgt) cv.fillRect((int)bx, py0 + ph - hgt, (int)bw > 1 ? (int)bw - 1 : 1, hgt, lqColor(lq));
        int r = t.rssiHist[i];
        if (r > -128) {
            float ry = py0 + ph * (float)(-r - 30) / 100.0f; // -30 dBm top, -130 dBm bottom
            if (ry < py0) ry = py0;
            if (ry > py0 + ph) ry = py0 + ph;
            float rx = bx + bw / 2;
            if (prevx >= 0) cv.line(prevx, prevy, rx, ry, 1.6f, C::CYAN);
            prevx = rx;
            prevy = ry;
        } else {
            prevx = -1;
        }
    }
}

// ---- tracker -----------------------------------------------------------------------------------------------------

static const int TRK_BTN_Y = CONTENT_Y + CONTENT_H - 36, TRK_BTN_H = 32, TRK_BTN_W = 60, TRK_BTN_GAP = 3;

static const char *trkButtonLabel(const TrackerView &k, int i)
{
    switch (i) {
    case 0: return "Départ";
    case 1: return k.manual ? "Manuel" : "Auto";
    case 2: return k.cal == 2 ? "Fin cal." : "Calib.";
    case 3: return "Servos";
    default: return "Sauver";
    }
}

static void pageTracker(Canvas &cv, UiState &u)
{
    const TrackerView &k = u.trk;
    cv.fillRect(0, CONTENT_Y, SCR_W, CONTENT_H, C::BG);
    char b[48];

    // top view: where the drone is (cyan) and the antenna's zero direction (offset, grey)
    const float cx = 64, cy = CONTENT_Y + 70, r = 46;
    cv.ring(cx, cy, r, 1.5f, C::BORDER);
    for (int a = 0; a < 360; a += 30) {
        float s = sinf(a * DEG), c = cosf(a * DEG), len = a % 90 ? 4.0f : 7.0f;
        cv.line(cx + s * (r - len), cy - c * (r - len), cx + s * r, cy - c * r, 1.4f, a % 90 ? C::TER : C::SEC);
    }
    static const char *const card[4] = {"N", "E", "S", "O"};
    for (int i = 0; i < 4; ++i) {
        float s = sinf(i * 90 * DEG), c = cosf(i * 90 * DEG);
        cv.text(FONT_SMALL, (int)(cx + s * (r + 9)), (int)(cy - c * (r + 9)) + 4, card[i], i ? C::SEC : C::CYAN, AL_CENTER);
    }
    {
        float s = sinf(k.offset * DEG), c = cosf(k.offset * DEG);
        cv.line(cx, cy, cx + s * (r - 10), cy - c * (r - 10), 1.2f, C::TER);
    }
    if (k.geo) {
        float s = sinf(k.az * DEG), c = cosf(k.az * DEG);
        cv.line(cx, cy, cx + s * (r - 4), cy - c * (r - 4), 2.4f, C::CYAN);
        arrow(cv, cx + s * (r - 6), cy - c * (r - 6), 6, k.az, C::CYAN, C::BG);
    }
    cv.fillCircle(cx, cy, 4, k.home ? C::MAGENTA : C::TER);

    // readout
    int x = 128, y = CONTENT_Y + 16;
    const int dy = 17;
    auto row = [&](const char *key, const char *val, uint16_t col) {
        cv.text(FONT_SMALL, x, y, key, C::SEC);
        cv.text(FONT_SMALL, SCR_W - 6, y, val, col, AL_RIGHT);
        y += dy;
    };
    const char *state = k.manual ? "manuel" : (k.tracking ? "suivi" : (!k.home ? "pas de départ" : "attente GPS drone"));
    row("État", state, k.tracking ? C::GREEN : (k.manual ? C::CYAN : C::AMBER));
    if (k.geo) snprintf(b, sizeof(b), "%03.0f°  %.1f°", k.az, k.el); else snprintf(b, sizeof(b), "---");
    row("Azimut / élévation", b, k.geo ? C::TXT : C::TER);
    if (k.geo) {
        char unit[4], v[16];
        fmt_dist(v, sizeof(v), unit, sizeof(unit), k.dist);
        snprintf(b, sizeof(b), "%s %s", v, unit);
    } else snprintf(b, sizeof(b), "---");
    row("Distance", b, k.geo ? C::TXT : C::TER);
    snprintf(b, sizeof(b), "%.0f° / %.0f°%s", k.pan, k.tilt, k.flipped ? " (retourné)" : "");
    row("Pan / tilt", b, C::TXT);
    snprintf(b, sizeof(b), "%u / %u µs", k.panUs, k.tiltUs);
    row("Servos", b, C::SEC);
    snprintf(b, sizeof(b), "%s%s", k.output, k.servoOut == SERVO_AUTO ? " (auto)" : "");
    row("Sortie", b, *k.output && strcmp(k.output, "aucune") ? C::TXT : C::AMBER);
    if (k.home) snprintf(b, sizeof(b), "%s", strcmp(k.homeSrc, "drone") == 0 ? "position du drone" : strcmp(k.homeSrc, "gps") == 0 ? "GPS du tracker" : "saisi");
    else snprintf(b, sizeof(b), "non défini");
    row("Départ", b, k.home ? C::TXT : C::AMBER);
    if (!*k.mag) snprintf(b, sizeof(b), "absente");
    else if (k.cal == 2) snprintf(b, sizeof(b), "calibration %u %%", k.calCov);
    else if (k.heading) snprintf(b, sizeof(b), "%03.0f°%s%s", k.headingDeg, k.cal ? "" : " non calibrée", k.northAuto ? " (nord auto)" : "");
    else snprintf(b, sizeof(b), "%s", k.mag);
    row("Boussole", b, *k.mag ? (k.cal == 1 ? C::TXT : C::AMBER) : C::TER);

    // under the rose: GPS of the tracker
    if (k.tgps) snprintf(b, sizeof(b), "GPS tracker %u sat", k.tsats); else snprintf(b, sizeof(b), "nord = %03.0f°", k.offset);
    cv.text(FONT_SMALL, (int)cx, CONTENT_Y + 148, b, C::SEC, AL_CENTER);

    for (int i = 0; i < 5; ++i)
        button(cv, 4 + i * (TRK_BTN_W + TRK_BTN_GAP), TRK_BTN_Y, TRK_BTN_W, TRK_BTN_H, trkButtonLabel(k, i), i == 1 && k.manual);
}

// ---- settings ---------------------------------------------------------------------------------------------------

static const int SET_ROW_H = 34, SET_Y0 = CONTENT_Y + 4;

static const int FW_BTN_Y = CONTENT_Y + CONTENT_H - 36;

static void pageFirmware(Canvas &cv, UiState &u)
{
    const FwView &f = u.fw;
    cv.fillRect(0, CONTENT_Y, SCR_W, CONTENT_H, C::BG);
    int y = CONTENT_Y + 24;
    cv.text(FONT_BODY, 8, y, "Mise à jour du firmware", C::TXT);
    y += 26;
    char b[64];
    snprintf(b, sizeof(b), "Installée : %s", u.version);
    cv.text(FONT_SMALL, 8, y, b, C::SEC);
    y += 20;
    cv.text(FONT_SMALL, 8, y, f.line1, C::TXT);
    y += 20;
    cv.text(FONT_SMALL, 8, y, f.line2, f.warn ? C::AMBER : C::CYAN);
    y += 16;
    if (f.pct >= 0) {
        cv.fillRoundRect(8, y, SCR_W - 16, 10, 3, C::BTN);
        cv.fillRoundRect(8, y, (SCR_W - 16) * (f.pct > 100 ? 100 : f.pct) / 100, 10, 3, C::CYAN);
    } else {
        cv.text(FONT_SMALL, 8, y + 10, "Par le Wi-Fi enregistré (console WIFI).", C::SEC);
        cv.text(FONT_SMALL, 8, y + 26, "Pas de télémétrie pendant la mise à jour.", C::SEC);
    }
    button(cv, 6, FW_BTN_Y, 98, 30, "Vérifier");
    button(cv, 110, FW_BTN_Y, 98, 30, "Installer", f.canInstall && !f.busy);
    button(cv, 216, FW_BTN_Y, 98, 30, "Fermer");
}

static void pageSetup(Canvas &cv, UiState &u)
{
    if (u.fw.open) {
        pageFirmware(cv, u);
        return;
    }
    Settings &s = *u.settings;
    const Telemetry &t = *u.telem;
    cv.fillRect(0, CONTENT_Y, SCR_W, CONTENT_H, C::BG);
    char b[64];
    int y = SET_Y0;
    // row 0: theme
    cv.text(FONT_BODY, 8, y + 21, "Tuiles", C::TXT);
    button(cv, 150, y + 2, 80, 28, "Sombres", s.theme == THEME_DARK);
    button(cv, 234, y + 2, 80, 28, "Claires", s.theme == THEME_LIGHT);
    y += SET_ROW_H;
    // row 1: brightness
    cv.text(FONT_BODY, 8, y + 21, "Luminosité", C::TXT);
    button(cv, 150, y + 2, 44, 28, "-");
    snprintf(b, sizeof(b), "%u", s.bright);
    cv.text(FONT_NUM, 232, y + 24, b, C::TXT, AL_CENTER);
    button(cv, 270, y + 2, 44, 28, "+");
    y += SET_ROW_H;
    // row 2: log
    cv.text(FONT_BODY, 8, y + 21, "Journal SD", C::TXT);
    button(cv, 150, y + 2, 80, 28, "Oui", s.log == 1);
    button(cv, 234, y + 2, 80, 28, "Non", s.log == 0);
    y += SET_ROW_H;
    // row 3: actions
    button(cv, 6, y + 2, 74, 28, "Départ");
    button(cv, 84, y + 2, 74, 28, "Zéro");
    button(cv, 162, y + 2, 74, 28, "Tactile");
    button(cv, 240, y + 2, 74, 28, "Préparer", u.prep.on);
    y += SET_ROW_H + 2;
    // info
    cv.hline(6, y, SCR_W - 12, C::BORDER);
    y += 14;
    if (s.has_uid)
        snprintf(b, sizeof(b), "UID %02x%02x%02x%02x%02x%02x  ESP-NOW %s", s.uid[0], s.uid[1], s.uid[2], s.uid[3], s.uid[4],
                 s.uid[5], u.espnowOn ? "actif" : "erreur");
    else
        snprintf(b, sizeof(b), "Pas d'UID : console USB, BIND <phrase>");
    cv.text(FONT_SMALL, 8, y, b, s.has_uid ? C::SEC : C::AMBER);
    y += 15;
    if (!u.sdOk)
        snprintf(b, sizeof(b), "SD absente");
    else
        snprintf(b, sizeof(b), "SD ok  %s  trace %d pts  %s", u.tiles ? u.tiles->dir() + 1 : "", u.route ? u.route->count() : 0,
                 u.logging ? u.logName : "");
    cv.text(FONT_SMALL, 8, y, b, u.sdOk ? C::SEC : C::AMBER);
    y += 15;
    // version, board battery, cells; "Mise à jour" on the right (the info lines open the update panel)
    static const char MAJ[] = "Mise à jour";
    int room = SCR_W - 16 - Canvas::textWidth(FONT_SMALL, MAJ) - 10;
    for (int detail = 2; detail >= 0; --detail) {
        int k = snprintf(b, sizeof(b), "Version %s", u.version);
        if (detail >= 1 && u.boardVolts > 0.5f) k += snprintf(b + k, sizeof(b) - k, "  écran %.2f V", u.boardVolts);
        if (detail >= 2 && t.cells) snprintf(b + k, sizeof(b) - k, "  %uS", t.cells);
        if (Canvas::textWidth(FONT_SMALL, b) <= room) break;
    }
    cv.text(FONT_SMALL, 8, y, b, C::SEC);
    cv.text(FONT_SMALL, SCR_W - 8, y, MAJ, C::CYAN, AL_RIGHT);
}

// ---- screen ---------------------------------------------------------------------------------------------------

void ui_draw(Canvas &cv, UiState &u)
{
    cv.resetClip();
    switch (u.page) {
    case PG_HUD: pageHud(cv, u); break;
    case PG_MAP: pageMap(cv, u); break;
    case PG_DATA: pageData(cv, u); break;
    case PG_LINK: pageLink(cv, u); break;
    case PG_TRACKER: pageTracker(cv, u); break;
    default: pageSetup(cv, u); break;
    }
    cv.resetClip();
    statusBar(cv, u);
    tabs(cv, u);
    if (u.toast[0] && (int32_t)(u.toastUntil - u.now) > 0) {
        int w = Canvas::textWidth(FONT_BODY, u.toast) + 28;
        int x = (SCR_W - w) / 2, y = SCR_H - TAB_H - 44;
        cv.fillRoundRect(x, y, w, 32, 8, C::BLACK, 225);
        cv.roundRect(x, y, w, 32, 8, 1, C::CYAN);
        cv.text(FONT_BODY, SCR_W / 2, y + 21, u.toast, C::TXT, AL_CENTER);
    }
}

void ui_draw_calibration(Canvas &cv, int step, const char *msg)
{
    cv.resetClip();
    cv.fill(C::BG);
    cv.text(FONT_BODY, SCR_W / 2, 100, "Calibration du tactile", C::TXT, AL_CENTER);
    cv.text(FONT_SMALL, SCR_W / 2, 124, "Appuie au centre de la croix avec le stylet", C::SEC, AL_CENTER);
    if (msg && *msg) cv.text(FONT_SMALL, SCR_W / 2, 146, msg, C::AMBER, AL_CENTER);
    const int xs[3] = {CAL_X0, CAL_X1, CAL_X0}, ys[3] = {CAL_Y0, CAL_Y0, CAL_Y1};
    for (int i = 0; i < 3; ++i) {
        uint16_t c = i == step ? C::AMBER : (i < step ? C::GREEN : C::TER);
        cv.line(xs[i] - 14.0f, ys[i] + 0.5f, xs[i] + 14.0f, ys[i] + 0.5f, 1.5f, c);
        cv.line(xs[i] + 0.5f, ys[i] - 14.0f, xs[i] + 0.5f, ys[i] + 14.0f, 1.5f, c);
        cv.ring(xs[i] + 0.5f, ys[i] + 0.5f, 7, 1.5f, c);
    }
}

void ui_draw_splash(Canvas &cv, const char *version, const char *line1, const char *line2)
{
    cv.resetClip();
    cv.fill(C::BG);
    float cx = SCR_W / 2.0f, cy = 86;
    cv.ring(cx, cy, 34, 3, C::CYAN);
    arrow(cv, cx, cy, 18, 35, C::YELLOW, C::BG);
    cv.text(FONT_NUM, SCR_W / 2, 150, "esp-tracker display", C::TXT, AL_CENTER);
    char b[32];
    snprintf(b, sizeof(b), "version %s", version);
    cv.text(FONT_SMALL, SCR_W / 2, 170, b, C::SEC, AL_CENTER);
    if (line1) cv.text(FONT_SMALL, SCR_W / 2, 196, line1, C::SEC, AL_CENTER);
    if (line2) cv.text(FONT_SMALL, SCR_W / 2, 212, line2, C::AMBER, AL_CENTER);
}

// ---- touch --------------------------------------------------------------------------------------------------------

static void mapZoom(UiState &u, int dz)
{
    int z = u.settings->zoom + dz;
    if (z < 3) z = 3;
    if (z > 19) z = 19;
    u.settings->zoom = (uint8_t)z;
}

UiAction ui_touch(UiState &u, TouchPhase ph, int x, int y)
{
    UiAction a;
    Settings &s = *u.settings;
    // tabs
    if (y >= SCR_H - TAB_H) {
        if (ph == TP_UP && !u.dragMoved) {
            int p = x / TAB_W;
            if (p >= 0 && p < PG_COUNT && p != u.page) {
                u.page = (uint8_t)p;
                s.page = u.page;
                a.save = true;
            }
        }
        if (ph == TP_UP) u.dragging = false;
        return a;
    }
    if (u.page == PG_MAP) {
        bool onBtn = x >= MAP_BTN_X - 4;
        if (ph == TP_DOWN) {
            u.dragging = !onBtn && y >= CONTENT_Y;
            u.dragMoved = false;
            u.dragX = x;
            u.dragY = y;
            double la, lo;
            if (!ui_map_center(u, &la, &lo)) {
                la = 46.6;
                lo = 2.4;
            }
            u.dragLat = la;
            u.dragLon = lo;
            return a;
        }
        if (ph == TP_MOVE && u.dragging) {
            int dx = x - u.dragX, dy = y - u.dragY;
            if (!u.dragMoved && dx * dx + dy * dy < 64) return a; // 8 px before it counts as a drag
            u.dragMoved = true;
            double wx, wy;
            map_world_px(u.dragLat, u.dragLon, s.zoom, &wx, &wy);
            map_latlon(wx - dx, wy - dy, s.zoom, &u.viewLat, &u.viewLon);
            u.follow = false;
            return a;
        }
        if (ph == TP_UP) {
            bool tap = !u.dragMoved;
            u.dragging = false;
            if (!tap) return a;
            if (inRect(x, y, MAP_BTN_X - 4, MAP_PLUS_Y - 3, MAP_BTN_W + 8, 40)) {
                mapZoom(u, +1);
                a.save = true;
            } else if (inRect(x, y, MAP_BTN_X - 4, MAP_MINUS_Y - 3, MAP_BTN_W + 8, 40)) {
                mapZoom(u, -1);
                a.save = true;
            } else if (!u.follow && inRect(x, y, MAP_BTN_X - 4, MAP_CENTER_Y - 3, MAP_BTN_W + 8, 40)) {
                u.follow = true;
                ui_toast(u, "Suivi du drone");
            }
        }
        return a;
    }
    if (ph == TP_DOWN) u.dragMoved = false;
    if (ph != TP_UP) return a;
    if (u.page == PG_TRACKER) {
        if (y < TRK_BTN_Y - 2 || y > TRK_BTN_Y + TRK_BTN_H + 2) return a;
        int i = (x - 4) / (TRK_BTN_W + TRK_BTN_GAP);
        if (i < 0 || i > 4) return a;
        const TrackerView &k = u.trk;
        switch (i) {
        case 0: snprintf(a.cmd, sizeof(a.cmd), "HOME DRONE"); break;
        case 1: snprintf(a.cmd, sizeof(a.cmd), k.manual ? "MODE AUTO" : "MODE MANUAL"); break;
        case 2:
            if (!*k.mag) { ui_toast(u, "Pas de boussole"); return a; }
            snprintf(a.cmd, sizeof(a.cmd), k.cal == 2 ? "CAL MAG STOP" : "CAL MAG START");
            if (k.cal != 2) ui_toast(u, "Tourne le tracker dans tous les sens", 3500);
            break;
        case 3: {
            s.servo_out = (uint8_t)((s.servo_out + 1) % 4);
            a.servoOut = a.save = true;
            char m[40];
            snprintf(m, sizeof(m), "Servos : %s", servo_out_name(s.servo_out));
            ui_toast(u, m);
            break;
        }
        default: snprintf(a.cmd, sizeof(a.cmd), "SAVE"); ui_toast(u, "Réglages du tracker enregistrés"); break;
        }
        return a;
    }
    if (u.page == PG_SETUP && u.fw.open) {
        if (y < FW_BTN_Y - 4) return a;
        if (x < 107) {
            if (!u.fw.busy) a.fwCheck = true;
        } else if (x < 212) {
            if (u.fw.canInstall && !u.fw.busy) a.fwInstall = true;
        } else if (!u.fw.busy) {
            u.fw.open = false;
            a.fwClose = true;
        }
        return a;
    }
    if (u.page == PG_SETUP) {
        int row = (y - SET_Y0) / SET_ROW_H;
        if (y < SET_Y0) return a;
        if (row >= 4) { // the info lines: firmware update
            u.fw.open = true;
            a.fwCheck = true;
            return a;
        }
        if (row == 0) {
            uint8_t th = x >= 232 ? (uint8_t)THEME_LIGHT : (x >= 148 ? (uint8_t)THEME_DARK : s.theme);
            if (th != s.theme) {
                s.theme = th;
                a.theme = a.save = true;
                ui_toast(u, th == THEME_LIGHT ? "Tuiles claires" : "Tuiles sombres");
            }
        } else if (row == 1) {
            int b = s.bright;
            if (x >= 148 && x < 196) --b;
            if (x >= 268) ++b;
            if (b < 1) b = 1;
            if (b > 16) b = 16;
            if (b != s.bright) {
                s.bright = (uint8_t)b;
                a.brightness = a.save = true;
            }
        } else if (row == 2) {
            uint8_t l = x >= 232 ? 0 : (x >= 148 ? 1 : s.log);
            if (l != s.log) {
                s.log = l;
                a.log = a.save = true;
                ui_toast(u, l ? "Journal activé" : "Journal arrêté");
            }
        } else if (row == 3) {
            if (x >= 238) {
                a.prep = true;
            } else if (x < 82) {
                if (u.telem->hasLast) {
                    a.setHome = true;
                    ui_toast(u, "Départ = position du drone");
                } else {
                    ui_toast(u, "Pas de position du drone");
                }
            } else if (x < 160) {
                a.resetStats = true;
                ui_toast(u, "Chrono et maxima à zéro");
            } else {
                a.calibrate = true;
            }
        }
    }
    return a;
}
