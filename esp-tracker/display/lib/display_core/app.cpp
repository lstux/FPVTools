#include "app.h"
#include "tileprep.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "md5.h"
#include "telem.h"

// ---- touch calibration ------------------------------------------------------------------------------------

bool touchcal_solve(const int16_t rx[3], const int16_t ry[3], TouchCal *out)
{
    // p0 = (X0, Y0), p1 = (X1, Y0): only the screen x changes between them
    int dx = abs(rx[1] - rx[0]), dy = abs(ry[1] - ry[0]);
    TouchCal c;
    memset(&c, 0, sizeof(c));
    c.swap = dy > dx ? 1 : 0;
    const int16_t *a = c.swap ? ry : rx; // channel giving the screen x
    const int16_t *b = c.swap ? rx : ry; // channel giving the screen y
    c.xr0 = (int16_t)((a[0] + a[2]) / 2);
    c.xr1 = a[1];
    c.yr0 = (int16_t)((b[0] + b[1]) / 2);
    c.yr1 = b[2];
    if (abs(c.xr1 - c.xr0) < 200 || abs(c.yr1 - c.yr0) < 200) return false;
    // the other channel must barely move along each edge (else the stylus slipped)
    if (abs(a[2] - a[0]) > abs(c.xr1 - c.xr0) / 4 || abs(b[1] - b[0]) > abs(c.yr1 - c.yr0) / 4) return false;
    c.valid = 1;
    *out = c;
    return true;
}

TouchCal touchcal_from_edges(int left, int right, int top, int bottom, bool swap, int w, int h)
{
    TouchCal c;
    memset(&c, 0, sizeof(c));
    c.swap = swap ? 1 : 0;
    c.xr0 = (int16_t)lroundf(left + (float)(right - left) * CAL_X0 / (w - 1));
    c.xr1 = (int16_t)lroundf(left + (float)(right - left) * CAL_X1 / (w - 1));
    c.yr0 = (int16_t)lroundf(top + (float)(bottom - top) * CAL_Y0 / (h - 1));
    c.yr1 = (int16_t)lroundf(top + (float)(bottom - top) * CAL_Y1 / (h - 1));
    c.valid = (c.xr0 != c.xr1 && c.yr0 != c.yr1) ? 1 : 0;
    return c;
}

void touchcal_map(const TouchCal &c, int rawX, int rawY, int w, int h, int *x, int *y)
{
    int a = c.swap ? rawY : rawX, b = c.swap ? rawX : rawY;
    float fx = CAL_X0 + (float)(a - c.xr0) * (CAL_X1 - CAL_X0) / (float)(c.xr1 - c.xr0);
    float fy = CAL_Y0 + (float)(b - c.yr0) * (CAL_Y1 - CAL_Y0) / (float)(c.yr1 - c.yr0);
    int ix = (int)lroundf(fx), iy = (int)lroundf(fy);
    *x = ix < 0 ? 0 : (ix >= w ? w - 1 : ix);
    *y = iy < 0 ? 0 : (iy >= h ? h - 1 : iy);
}

// ---- settings -----------------------------------------------------------------------------------------------

void settings_defaults(Settings *s)
{
    memset(s, 0, sizeof(*s));
    s->magic = SETTINGS_MAGIC;
    s->theme = THEME_DARK;
    s->bright = 16;
    s->log = 1;
    s->page = 0;
    s->zoom = 15;
}

bool settings_check(Settings *s)
{
    if (s->magic != SETTINGS_MAGIC) {
        settings_defaults(s);
        return false;
    }
    if (s->theme > THEME_LIGHT) s->theme = THEME_DARK;
    if (s->bright < 1 || s->bright > 16) s->bright = 16;
    if (s->log > 1) s->log = 1;
    if (s->cells > 14) s->cells = 0;
    if (s->page > 5) s->page = 0;
    if (s->servo_out > SERVO_OFF) s->servo_out = SERVO_AUTO;
    if (s->zoom < 3 || s->zoom > 19) s->zoom = 15;
    if (s->has_uid > 1) s->has_uid = 0;
    if (s->cal.valid && (s->cal.xr0 == s->cal.xr1 || s->cal.yr0 == s->cal.yr1)) s->cal.valid = 0;
    return true;
}

// ---- console ----------------------------------------------------------------------------------------------

const char CONSOLE_HELP[] =
    "Commandes (une par ligne) :\n"
    "  BIND <phrase>     phrase de liaison ELRS -> UID (la phrase n'est pas gardee)\n"
    "  UID <hex|octets>  UID directement (a1b2c3d4e5f6 ou 161,178,195,212,229,246)\n"
    "  UNBIND            oublie l'UID\n"
    "  STAT              etat : lien, telemetrie, SD, tuiles\n"
    "  THEME DARK|LIGHT  tuiles sombres ou claires\n"
    "  BRIGHT <1-16>     luminosite\n"
    "  LOG ON|OFF        journal de vol CSV sur la SD\n"
    "  CELLS <0-14>      nombre d'elements de la batterie (0 = deviner)\n"
    "  PAGE <0-5>        HUD, carte, donnees, lien, tracker, reglages\n"
    "  SERVO AUTO|GPIO|PCA|OFF  servos du tracker : PCA9685 (I2C) ou GPIO 15/16\n"
    "Tracker (comme esp-tracker/firmware) : PING, STATUS, HOME <lat lon alt>|DRONE|CLEAR|GPS,\n"
    "  MODE AUTO|MANUAL, AIM <pan> <tilt>, SET <cle> <valeur>, SAVE, FACTORY, CAL MAG START|STOP|CLEAR\n"
    "  CAL               recalibrer le tactile\n"
    "  WIFI <ssid> <mdp> Wi-Fi du mode preparation (\"ssid avec espaces\" entre guillemets) ; WIFI : voir ; WIFI CLEAR\n"
    "  PREP ON|OFF       mode preparation : Wi-Fi, les tuiles regardees sur la carte sont gardees sur la SD\n"
    "  GOTO <lat> <lon>  centre la carte (pour preparer un terrain)\n"
    "  UPDATE            version publiee du firmware (Wi-Fi enregistre) ; UPDATE INSTALL : l'installer\n"
    "  TILES <adresse>   serveur de tuiles du mode preparation (ex. http://192.168.1.20:8080), ecrit dans\n"
    "                    /tiles.url sur la SD ; TILES : voir ; TILES CLEAR\n"
    "  HOME              point de depart = position actuelle du drone\n"
    "  LAST              derniere position connue du drone\n"
    "  RESET             remet a zero chrono et maxima\n"
    "  REBOOT\n";

static bool ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return false;
    return *a == *b;
}

static ConsoleCmd err(const char *m)
{
    ConsoleCmd c;
    memset(&c, 0, sizeof(c));
    c.op = CON_ERROR;
    c.error = m;
    return c;
}

static bool onOff(const char *s, int *v)
{
    if (ieq(s, "ON") || ieq(s, "1") || ieq(s, "OUI")) { *v = 1; return true; }
    if (ieq(s, "OFF") || ieq(s, "0") || ieq(s, "NON")) { *v = 0; return true; }
    return false;
}

static bool number(const char *s, int lo, int hi, int *v)
{
    char *end;
    long x = strtol(s, &end, 10);
    if (end == s || *end || x < lo || x > hi) return false;
    *v = (int)x;
    return true;
}

ConsoleCmd console_parse(char *line)
{
    ConsoleCmd c;
    memset(&c, 0, sizeof(c));
    // trim
    size_t n = strlen(line);
    while (n && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' ' || line[n - 1] == '\t')) line[--n] = 0;
    char *p = line;
    while (*p == ' ' || *p == '\t') ++p;
    if (!*p) return c;
    char *arg = p;
    while (*arg && *arg != ' ' && *arg != '\t') ++arg;
    if (*arg) {
        *arg++ = 0;
        while (*arg == ' ' || *arg == '\t') ++arg;
    }
    if (ieq(p, "HELP") || ieq(p, "?")) { c.op = CON_HELP; return c; }
    if (ieq(p, "STAT")) { c.op = CON_STAT; return c; }
    if (ieq(p, "UNBIND")) { c.op = CON_UNBIND; return c; }
    if (ieq(p, "CAL")) { c.op = CON_CAL; return c; }
    if (ieq(p, "LAST")) { c.op = CON_LAST; return c; }
    if (ieq(p, "HOME")) { c.op = CON_HOME; return c; }
    if (ieq(p, "RESET")) { c.op = CON_RESET; return c; }
    if (ieq(p, "REBOOT")) { c.op = CON_REBOOT; return c; }
    if (ieq(p, "BIND")) {
        if (!*arg) return err("BIND : phrase manquante");
        if (!uid_from_phrase(arg, c.uid)) return err("BIND : phrase trop longue");
        memset(arg, 0, strlen(arg)); // do not keep the phrase in memory
        c.op = CON_BIND;
        return c;
    }
    if (ieq(p, "UID")) {
        if (!uid_parse(arg, c.uid)) return err("UID : 12 chiffres hexa ou 6 octets separes par des virgules");
        c.op = CON_UID;
        return c;
    }
    if (ieq(p, "THEME")) {
        if (ieq(arg, "DARK") || ieq(arg, "SOMBRE")) c.value = 0;
        else if (ieq(arg, "LIGHT") || ieq(arg, "CLAIR")) c.value = 1;
        else return err("THEME : DARK ou LIGHT");
        c.op = CON_THEME;
        return c;
    }
    if (ieq(p, "BRIGHT")) {
        if (!number(arg, 1, 16, &c.value)) return err("BRIGHT : 1 a 16");
        c.op = CON_BRIGHT;
        return c;
    }
    if (ieq(p, "LOG")) {
        if (!onOff(arg, &c.value)) return err("LOG : ON ou OFF");
        c.op = CON_LOG;
        return c;
    }
    if (ieq(p, "PAGE")) {
        if (!number(arg, 0, 5, &c.value)) return err("PAGE : 0 a 5");
        c.op = CON_PAGE;
        return c;
    }
    if (ieq(p, "CELLS")) {
        if (!number(arg, 0, 14, &c.value)) return err("CELLS : 0 a 14");
        c.op = CON_CELLS;
        return c;
    }
    if (ieq(p, "WIFI")) {
        if (!*arg) { c.op = CON_WIFI_SHOW; return c; }
        if (ieq(arg, "CLEAR")) { c.op = CON_WIFI_CLEAR; return c; }
        const char *q = arg;
        size_t sl = 0;
        if (*q == '"') { // "my network" password
            const char *e = strchr(q + 1, '"');
            if (!e) return err("WIFI : guillemet fermant manquant");
            sl = (size_t)(e - q - 1);
            if (sl >= sizeof(c.ssid)) return err("WIFI : SSID trop long (32 max)");
            memcpy(c.ssid, q + 1, sl);
            q = e + 1;
        } else {
            while (q[sl] && q[sl] != ' ' && q[sl] != '\t') ++sl;
            if (sl >= sizeof(c.ssid)) return err("WIFI : SSID trop long (32 max)");
            memcpy(c.ssid, q, sl);
            q += sl;
        }
        c.ssid[sl] = 0;
        while (*q == ' ' || *q == '\t') ++q;
        if (!c.ssid[0]) return err("WIFI : SSID vide");
        if (strlen(q) >= sizeof(c.pass)) return err("WIFI : mot de passe trop long (64 max)");
        snprintf(c.pass, sizeof(c.pass), "%s", q); // may be empty: open network
        memset(arg, 0, strlen(arg));               // do not keep the password in the line buffer
        c.op = CON_WIFI;
        return c;
    }
    if (ieq(p, "PREP")) {
        if (!onOff(arg, &c.value)) return err("PREP : ON ou OFF");
        c.op = CON_PREP;
        return c;
    }
    if (ieq(p, "GOTO")) {
        char *e1, *e2;
        c.lat = strtod(arg, &e1);
        c.lon = strtod(e1, &e2);
        while (*e2 == ' ') ++e2;
        if (e1 == arg || e2 == e1 || *e2 || c.lat < -85 || c.lat > 85 || c.lon < -180 || c.lon > 180)
            return err("GOTO : <latitude> <longitude> en degres decimaux");
        c.op = CON_GOTO;
        return c;
    }
    if (ieq(p, "UPDATE")) {
        if (!*arg) { c.op = CON_UPDATE; return c; }
        if (ieq(arg, "INSTALL")) { c.op = CON_UPDATE_INSTALL; return c; }
        return err("UPDATE ou UPDATE INSTALL");
    }
    if (ieq(p, "TILES")) {
        if (!*arg) { c.op = CON_TILES_SHOW; return c; }
        if (ieq(arg, "CLEAR")) { c.op = CON_TILES_CLEAR; return c; }
        char tm[200];
        if (strlen(arg) >= sizeof(c.url) || !tile_template(arg, tm, sizeof(tm)))
            return err("TILES : adresse http(s)://... (serveur, ou modele avec {z} {x} {y})");
        if (tile_forbidden(tm))
            return err("TILES : serveurs OpenStreetMap refuses (usage hors ligne interdit)");
        snprintf(c.url, sizeof(c.url), "%s", arg);
        c.op = CON_TILES;
        return c;
    }
    if (ieq(p, "SERVO")) {
        if (ieq(arg, "AUTO")) c.value = SERVO_AUTO;
        else if (ieq(arg, "GPIO")) c.value = SERVO_GPIO;
        else if (ieq(arg, "PCA") || ieq(arg, "PCA9685")) c.value = SERVO_PCA;
        else if (ieq(arg, "OFF")) c.value = SERVO_OFF;
        else return err("SERVO : AUTO, GPIO, PCA ou OFF");
        c.op = CON_SERVO;
        return c;
    }
    return err("commande inconnue (HELP)");
}

const char *servo_out_name(uint8_t v)
{
    switch (v) {
    case SERVO_GPIO: return "GPIO";
    case SERVO_PCA: return "PCA9685";
    case SERVO_OFF: return "off";
    default: return "auto";
    }
}

bool route_to_tracker(const char *line)
{
    while (*line == ' ' || *line == '\t') ++line;
    char verb[12] = {0};
    int n = 0;
    while (line[n] && line[n] != ' ' && line[n] != '\t' && line[n] != '\r' && line[n] != '\n' && n < 11) {
        verb[n] = line[n];
        ++n;
    }
    if (line[n] && line[n] != ' ' && line[n] != '\t' && line[n] != '\r' && line[n] != '\n') return false; // longer word
    const char *rest = line + n;
    while (*rest == ' ' || *rest == '\t') ++rest;
    bool hasArg = *rest && *rest != '\r' && *rest != '\n';
    static const char *const always[] = {"PING", "STATUS", "MODE", "AIM", "SET", "SAVE", "FACTORY"};
    for (const char *v : always)
        if (ieq(verb, v)) return true;
    if (ieq(verb, "HOME") || ieq(verb, "CAL")) return hasArg; // HOME / CAL alone: the display's
    return false;
}

void console_echo(const char *line, char *out, size_t n)
{
    const char *p = line;
    while (*p == ' ' || *p == '\t') ++p;
    char head[5] = {0};
    for (int i = 0; i < 4 && p[i]; ++i) head[i] = p[i];
    if (ieq(head, "BIND") && (p[4] == 0 || p[4] == ' ' || p[4] == '\t' || p[4] == '\r' || p[4] == '\n'))
        snprintf(out, n, "BIND ***");
    else if (ieq(head, "WIFI") && (p[4] == ' ' || p[4] == '\t') && !ieq(p + 5, "CLEAR"))
        snprintf(out, n, "WIFI ***");
    else
        snprintf(out, n, "%s", line);
}

// ---- flight log --------------------------------------------------------------------------------------------

const char FLIGHTLOG_HEADER[] =
    "t_s,armed,mode,lat,lon,sats,gps_alt_m,alt_m,vspeed_ms,speed_kmh,heading,pitch,roll,volts,amps,mah,"
    "rssi1,rssi2,lq,snr,tx_mw,dist_home_m\n";

int flightlog_line(char *out, size_t n, const Telemetry &t, uint32_t now)
{
    bool g = t.fresh(t.t_gps, now), a = t.fresh(t.t_att, now), b = t.fresh(t.t_batt, now), l = t.fresh(t.t_link, now);
    char mode[16];
    snprintf(mode, sizeof(mode), "%s", t.mode);
    for (char *p = mode; *p; ++p)
        if (*p == ',' || *p == '"') *p = ' ';
    int k = snprintf(out, n, "%.1f,%d,%s,", now / 1000.0, t.armed, mode);
    if (g)
        k += snprintf(out + k, n - k, "%.7f,%.7f,%u,%ld,", t.lat, t.lon, t.gps.sats, (long)t.gps.alt_m);
    else
        k += snprintf(out + k, n - k, ",,,,");
    k += snprintf(out + k, n - k, "%.1f,%.1f,", t.altRel, t.vspeed);
    if (g)
        k += snprintf(out + k, n - k, "%.1f,%.0f,", t.gps.groundspeed_kmh, t.gps.heading_deg);
    else
        k += snprintf(out + k, n - k, ",,");
    if (a)
        k += snprintf(out + k, n - k, "%.1f,%.1f,", t.att.pitch_deg, t.att.roll_deg);
    else
        k += snprintf(out + k, n - k, ",,");
    if (b)
        k += snprintf(out + k, n - k, "%.2f,%.1f,%lu,", t.batt.volts, t.batt.amps, (unsigned long)t.batt.mah);
    else
        k += snprintf(out + k, n - k, ",,,");
    if (l)
        k += snprintf(out + k, n - k, "%d,%d,%u,%d,%u,", t.link.up_rssi1_dbm, t.link.up_rssi2_dbm, t.link.up_lq,
                      t.link.up_snr, crsf_tx_power_mw(t.link.tx_power_idx));
    else
        k += snprintf(out + k, n - k, ",,,,,");
    if (t.hasHome && g)
        k += snprintf(out + k, n - k, "%.0f\n", t.distHome);
    else
        k += snprintf(out + k, n - k, "\n");
    return k < (int)n ? k : (int)n - 1;
}

void flightlog_name(char *out, size_t n, bool (*exists)(void *ctx, const char *path), void *ctx)
{
    for (int i = 1; i < 10000; ++i) {
        snprintf(out, n, "/fpvlog/%04d.csv", i);
        if (!exists(ctx, out)) return;
    }
    snprintf(out, n, "/fpvlog/9999.csv");
}

// ---- formatting ----------------------------------------------------------------------------------------------

void fmt_duration(char *out, size_t n, uint32_t ms)
{
    uint32_t s = ms / 1000;
    if (s >= 3600)
        snprintf(out, n, "%lu:%02lu:%02lu", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
    else
        snprintf(out, n, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
}

void fmt_dist(char *out, size_t n, char *unit, size_t un, float m)
{
    if (m < 1000) {
        snprintf(out, n, "%d", (int)lroundf(m));
        snprintf(unit, un, "m");
    } else if (m < 10000) {
        snprintf(out, n, "%.2f", m / 1000.0f);
        snprintf(unit, un, "km");
    } else {
        snprintf(out, n, "%.1f", m / 1000.0f);
        snprintf(unit, un, "km");
    }
}

void fmt_coord(char *out, size_t n, double lat, double lon)
{
    snprintf(out, n, "%.5f %s  %.5f %s", fabs(lat), lat >= 0 ? "N" : "S", fabs(lon), lon >= 0 ? "E" : "O");
}
