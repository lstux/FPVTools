// esp-tracker display: a stand-alone screen for the ELRS telemetry, on a LilyGO T-HMI.
//
// The radio's TX Backpack sends the CRSF telemetry over ESP-NOW (same as for the antenna tracker, both can
// listen at the same time). This firmware decodes it and draws five pages: HUD, map (tiles from the SD card,
// same card as the BikeCopilot project), data, radio link and settings. No servo, no PC.
//
// Everything that does not touch the hardware is in lib/display_core and tested on a PC (tests/).

#include <Arduino.h>
#include <FS.h>
#include <Preferences.h>
#include <SD_MMC.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <math.h>
#include <string.h>

#include "app.h"
#include "board.h"
#include "canvas.h"
#include "md5.h"
#include "msp.h"
#include "telem.h"
#include "tilemap.h"
#include "fwupdate.h"
#include "prep_wifi.h"
#include "tileprep.h"
#include "tracker_node.h"
#include "ui.h"

static TFT_eSPI tft;
static SPIClass touchSPI(FSPI);
static Preferences prefs;

static uint16_t *fb = nullptr;        // frame buffer (PSRAM), pushed to the screen in one go
static uint8_t *tileMem = nullptr;    // tile cache (PSRAM)
static double *routeMem = nullptr;
static const int TILE_SLOTS = 24;     // 3 MiB
static const int ROUTE_POINTS = 3000;

static Settings settings;
static Telemetry telem;
static TileCache tiles;
static GpxRoute route;
static UiState ui;
static TrackerNode node;   // built-in antenna tracker + tracker protocol on USB

// ---- ESP-NOW ---------------------------------------------------------------------------------------------

struct NowPkt {
    uint8_t len;
    uint8_t data[250];
};
static QueueHandle_t rxQueue;
static uint8_t myMac[6];
static uint32_t dropped = 0;

static void onRecvCommon(const uint8_t *src, const uint8_t *data, int len)
{
    if (len <= 0 || len > (int)sizeof(NowPkt::data)) return;
    if (memcmp(src, myMac, 6) != 0) return; // only the bound Backpack (its MAC is the UID)
    NowPkt p;
    p.len = (uint8_t)len;
    memcpy(p.data, data, (size_t)len);
    if (xQueueSend(rxQueue, &p, 0) != pdTRUE) {
        ++dropped;
        node.onDropped();
    }
}
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
static void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) { onRecvCommon(info->src_addr, data, len); }
#else
static void onRecv(const uint8_t *mac, const uint8_t *data, int len) { onRecvCommon(mac, data, len); }
#endif

static bool startEspNow()
{
    uid_to_mac(settings.uid, myMac);
    WiFi.mode(WIFI_STA);
    esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_LR);
    WiFi.begin("network-name", "pass-to-network", ESPNOW_CHANNEL);
    WiFi.disconnect();
    if (esp_wifi_set_mac(WIFI_IF_STA, myMac) != ESP_OK) return false;
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
    if (esp_now_init() != ESP_OK) return false;
    esp_now_register_recv_cb(onRecv);
    return true;
}

static void handlePacket(const NowPkt &p, uint32_t now)
{
    static MspParser parser;
    MspPacket msp;
    telem.onEspNowPacket(now);
    node.onEspNowPacket(now);
    parser.reset(); // each ESP-NOW payload holds whole MSP packets
    for (uint8_t i = 0; i < p.len; ++i) {
        if (!parser.feed(p.data[i], &msp)) continue;
        node.onMsp(true);
        if (msp.function != MSP_ELRS_BACKPACK_CRSF_TLM) continue;
        telem.onCrsf(msp.payload, msp.size, now);
        node.onCrsf(msp.payload, msp.size, now);
    }
}

// Home = the drone's position now (display menu, HOME command): for the screen and the tracker alike.
static bool homeFromDrone()
{
    if (!telem.hasLast) return false;
    telem.homeLat = telem.lastLat;
    telem.homeLon = telem.lastLon;
    telem.homeAlt = telem.lastAlt;
    telem.hasHome = telem.homeLocked = true;
    node.setHome(telem.lastLat, telem.lastLon, telem.lastAlt, HOME_SRC_DRONE);
    return true;
}

// One home for the screen and the tracker. The tracker's (saved with SAVE, set from the cockpit, its GPS...) wins;
// without one, the home the screen takes by itself at arming is given to the tracker.
static bool trackerHadHome = false;
static void syncHome()
{
    TrackerConfig &c = node.tracker().cfg;
    if (c.home_valid) {
        telem.homeLat = c.home_lat;
        telem.homeLon = c.home_lon;
        telem.homeAlt = c.home_alt;
        telem.hasHome = telem.homeLocked = true;
    } else if (trackerHadHome) {
        telem.resetHome(); // HOME CLEAR
    } else if (telem.hasHome && telem.homeLocked) {
        node.setHome(telem.homeLat, telem.homeLon, telem.homeAlt, HOME_SRC_DRONE);
    }
    trackerHadHome = c.home_valid;
}

// ---- settings and last position (NVS) -------------------------------------------------------------------

struct LastPos {
    uint32_t magic;
    double lat, lon;
    float alt;
};
static const uint32_t LAST_MAGIC = 0x4C415354;

static void saveSettings()
{
    prefs.putBytes("cfg", &settings, sizeof(settings));
}

static void loadSettings()
{
    settings_defaults(&settings);
    if (prefs.getBytesLength("cfg") == sizeof(settings)) prefs.getBytes("cfg", &settings, sizeof(settings));
    settings_check(&settings);
    telem.th.cells_override = settings.cells;
    LastPos lp;
    if (prefs.getBytesLength("last") == sizeof(lp) && prefs.getBytes("last", &lp, sizeof(lp)) == sizeof(lp) &&
        lp.magic == LAST_MAGIC) {
        telem.hasLast = true;
        telem.lastLat = lp.lat;
        telem.lastLon = lp.lon;
        telem.lastAlt = lp.alt;
        telem.t_last = 0; // remembered from before the restart
    }
}

static double savedLat = 0, savedLon = 0;
static uint32_t lastSaveMs = 0;
static void saveLastPosition(uint32_t now, bool force)
{
    if (!telem.hasLast || !telem.t_last) return;
    if (!force && now - lastSaveMs < 10000) return; // NVS wear: at most every 10 s
    if (fabs(telem.lastLat - savedLat) < 2e-5 && fabs(telem.lastLon - savedLon) < 2e-5) return; // ~2 m
    LastPos lp = {LAST_MAGIC, telem.lastLat, telem.lastLon, telem.lastAlt};
    prefs.putBytes("last", &lp, sizeof(lp));
    savedLat = lp.lat;
    savedLon = lp.lon;
    lastSaveMs = now;
}

// ---- screen ------------------------------------------------------------------------------------------------

static void push()
{
    tft.pushImage(0, 0, SCR_W, SCR_H, fb);
}

// Backlight: PWM (as in HomePlanner), 1..16 -> duty on a curve so that the low steps stay usable.
static const uint8_t BL_CHANNEL = 0;
static void setBrightness(uint8_t value)
{
    if (value > 16) value = 16;
    uint32_t duty = value ? (uint32_t)(255.0f * powf(value / 16.0f, 1.8f) + 0.5f) : 0;
    if (value && duty < 4) duty = 4;
    ledcWrite(BL_CHANNEL, duty);
}

// ---- touch (XPT2046) ------------------------------------------------------------------------------------------

static uint16_t xptRead(uint8_t cmd)
{
    touchSPI.transfer(cmd);
    return (uint16_t)(touchSPI.transfer16(0) >> 3);
}

// Raw reading while pressed (median of 5); false when not pressed.
static bool touchRaw(int *rx, int *ry)
{
    if (digitalRead(PIN_TOUCH_IRQ) != LOW) return false;
    int xs[5], ys[5];
    // same commands as HomePlanner: 0xD0 and 0x90, power-down (IRQ enabled) between conversions
    touchSPI.beginTransaction(SPISettings(2000000, MSBFIRST, SPI_MODE0));
    digitalWrite(PIN_TOUCH_CS, LOW);
    for (int i = 0; i < 5; ++i) {
        xs[i] = xptRead(0xD0);
        ys[i] = xptRead(0x90);
    }
    digitalWrite(PIN_TOUCH_CS, HIGH);
    touchSPI.endTransaction();
    for (int i = 0; i < 5; ++i)
        for (int j = i + 1; j < 5; ++j) {
            if (xs[j] < xs[i]) { int t = xs[i]; xs[i] = xs[j]; xs[j] = t; }
            if (ys[j] < ys[i]) { int t = ys[i]; ys[i] = ys[j]; ys[j] = t; }
        }
    *rx = xs[2];
    *ry = ys[2];
    if (*rx < 50 || *ry < 50 || *rx > 4045 || *ry > 4045) return false; // contact too light
    return true;
}

static bool bootPressed() { return digitalRead(PIN_BTN_BOOT) == LOW; }

// Three crosses; BOOT skips (touch then ignored until calibrated). Returns true if calibrated.
static bool calibrateTouch()
{
    Canvas cv(fb, SCR_W, SCR_H);
    int16_t rx[3], ry[3];
    const char *msg = "BOOT : passer";
    for (int step = 0; step < 3;) {
        ui_draw_calibration(cv, step, msg);
        push();
        // wait for a press
        int x = 0, y = 0;
        while (!touchRaw(&x, &y)) {
            if (bootPressed()) {
                while (bootPressed()) delay(10);
                return false;
            }
            delay(10);
        }
        // average while held
        long sx = 0, sy = 0;
        int n = 0;
        uint32_t t0 = millis();
        while (touchRaw(&x, &y) && millis() - t0 < 1500) {
            if (millis() - t0 > 80) { // skip the first, unsteady readings
                sx += x;
                sy += y;
                ++n;
            }
            delay(10);
        }
        while (digitalRead(PIN_TOUCH_IRQ) == LOW) delay(10);
        delay(150);
        if (n < 3) continue;
        rx[step] = (int16_t)(sx / n);
        ry[step] = (int16_t)(sy / n);
        Serial.printf("cal %d: raw %d %d\n", step, rx[step], ry[step]);
        ++step;
        if (step == 3) {
            TouchCal c;
            if (touchcal_solve(rx, ry, &c)) {
                settings.cal = c;
                saveSettings();
                return true;
            }
            msg = "Mesures incohérentes, on recommence";
            step = 0;
        }
    }
    return false;
}

// ---- SD card ---------------------------------------------------------------------------------------------------

static bool sdReadTile(void *, const char *path, uint8_t *dst)
{
    File f = SD_MMC.open(path, FILE_READ);
    if (!f) return false;
    size_t n = f.read(dst, TILE_BYTES);
    f.close();
    return n == (size_t)TILE_BYTES;
}

static void chooseTileDir()
{
    // themed folder first, then the other theme, then the tiles kept by the preparation mode
    const char *want = settings.theme == THEME_LIGHT ? "/tiles_light" : "/tiles_dark";
    const char *other = settings.theme == THEME_LIGHT ? "/tiles_dark" : "/tiles_light";
    tiles.setDir(want);
    tiles.setFallbacks(other, TILE_PREP_DIR);
    prep_theme(settings.theme == THEME_LIGHT);  // preparation: tiles of a themed server follow the map
}

static void loadRoute()
{
    route.clear();
    if (!ui.sdOk) return;
    File f = SD_MMC.open("/route.gpx", FILE_READ);
    if (!f) return;
    char buf[512];
    int n;
    while ((n = f.read((uint8_t *)buf, sizeof(buf))) > 0) route.feed(buf, (size_t)n);
    f.close();
}

// flight log
static File logFile;
static uint32_t logLastMs = 0, logFlushMs = 0, logStopAt = 0;

static bool sdExists(void *, const char *p) { return SD_MMC.exists(p); }

static void logStart()
{
    if (!ui.sdOk || logFile) return;
    if (!SD_MMC.exists("/fpvlog")) SD_MMC.mkdir("/fpvlog");
    flightlog_name(ui.logName, sizeof(ui.logName), sdExists, nullptr);
    logFile = SD_MMC.open(ui.logName, FILE_WRITE);
    if (!logFile) {
        ui_toast(ui, "Journal : écriture impossible");
        return;
    }
    logFile.print(FLIGHTLOG_HEADER);
    ui.logging = true;
}

static void logStop()
{
    if (!logFile) return;
    logFile.close();
    ui.logging = false;
}

static void logPoll(uint32_t now)
{
    bool want = settings.log && ui.sdOk && telem.armed == 1;
    if (want) {
        logStopAt = now + 10000; // keep writing 10 s after disarming (or losing the link)
        logStart();
    }
    if (!logFile) return;
    if (!want && (int32_t)(now - logStopAt) > 0) {
        logStop();
        return;
    }
    if (now - logLastMs >= 200) {
        logLastMs = now;
        char line[256];
        int n = flightlog_line(line, sizeof(line), telem, now);
        logFile.write((const uint8_t *)line, (size_t)n);
    }
    if (now - logFlushMs >= 2000) {
        logFlushMs = now;
        logFile.flush();
    }
}

// ---- preparation mode (Wi-Fi, tiles to the card) -----------------------------------------------------------------

// /tiles.url on the card -> URL template; false: why (for the screen and the console)
static bool readTileServer(char *tm, size_t n, const char **why)
{
    if (!ui.sdOk) {
        *why = "Pas de carte SD";
        return false;
    }
    File f = SD_MMC.open(TILE_URL_FILE, FILE_READ);
    if (!f) {
        *why = "Pas de serveur de tuiles : TILES <adresse>";
        return false;
    }
    char line[200];
    int l = f.readBytes(line, sizeof(line) - 1);
    f.close();
    line[l < 0 ? 0 : l] = 0;
    if (!tile_template(line, tm, n)) {
        *why = "/tiles.url : adresse http(s) attendue";
        return false;
    }
    if (tile_forbidden(tm)) {
        *why = "Serveur OSM refusé : hors ligne interdit";
        return false;
    }
    return true;
}

static void prepStart()
{
    char tm[200];
    const char *why = "";
    if (!readTileServer(tm, sizeof(tm), &why)) {
        ui_toast(ui, why, 4000);
        Serial.printf("%s (voir HELP : TILES)\n", why);
        return;
    }
    char ssid[33] = "", pass[65] = "";
    prefs.getString("wssid", ssid, sizeof(ssid));
    prefs.getString("wpass", pass, sizeof(pass));
    if (!ssid[0]) {
        ui_toast(ui, "Pas de Wi-Fi : WIFI <ssid> <mdp> (console)", 4000);
        Serial.println("pas de Wi-Fi enregistre : WIFI <ssid> <mot de passe>");
        return;
    }
    if (!ui.sdOk) {
        ui_toast(ui, "Pas de carte SD");
        return;
    }
    if (ui.espnowOn) esp_now_deinit(); // same radio: no telemetry while on Wi-Fi
    ui.espnowOn = false;
    prep_theme(settings.theme == THEME_LIGHT);
    if (!prep_enter(ssid, pass, tm)) {
        ui_toast(ui, "Préparation impossible (mémoire)");
        ui.espnowOn = settings.has_uid && startEspNow();
        return;
    }
    memset(pass, 0, sizeof(pass));
    // look at the map from where we are (or were)
    double la, lo;
    if (ui_map_center(ui, &la, &lo)) {
        ui.viewLat = la;
        ui.viewLon = lo;
    } else {
        ui.viewLat = 46.6;
        ui.viewLon = 2.4;
        if (settings.zoom > 6) settings.zoom = 6; // France: zoom in on the field
    }
    ui.follow = false;
    ui.page = PG_MAP;
    ui_toast(ui, "Préparation : promène-toi sur la carte", 3000);
    Serial.printf("preparation : Wi-Fi, les tuiles affichees viennent de %s\n", tm);
}

static void prepStop()
{
    if (!prep_active()) return;
    prep_exit();
    ui.espnowOn = settings.has_uid && startEspNow();
    ui.follow = true;
    ui_toast(ui, "Préparation terminée");
    Serial.println("preparation terminee, ESP-NOW relance");
}

// After a map frame in preparation: the visible tiles the card does not have go to the download task.
static void prepWantVisible(uint32_t now)
{
    if (!prep_active() || ui.page != PG_MAP) return;
    double la, lo;
    if (!ui_map_center(ui, &la, &lo)) {
        la = 46.6;
        lo = 2.4;
    }
    double wx, wy;
    map_world_px(la, lo, settings.zoom, &wx, &wy);
    TileXY vis[16], missing[16];
    int n = map_visible_tiles(settings.zoom, wx, wy, SCR_W / 2, CONTENT_Y + CONTENT_H / 2, 0, CONTENT_Y, SCR_W, CONTENT_H, vis, 16);
    int m = 0;
    for (int i = 0; i < n; ++i)
        if (!tiles.get(vis[i].z, vis[i].x, vis[i].y)) missing[m++] = vis[i];
    prep_want(missing, m, now);
}

// ---- console ------------------------------------------------------------------------------------------------------

static char lineBuf[160];
static size_t lineLen = 0;

static void printStat(uint32_t now)
{
    Serial.printf("version %s  uid %s  espnow %s  paquets %lu (%u/s)  trames %lu  perdus %lu\n", FW_FULL,
                  settings.has_uid ? "oui" : "non", ui.espnowOn ? "actif" : "arret", (unsigned long)telem.packets,
                  telem.rxRate, (unsigned long)telem.frames, (unsigned long)dropped);
    Serial.printf("sd %s  tuiles %s (%lu lues, %lu absentes)  trace %d pts  journal %s\n", ui.sdOk ? "ok" : "absente",
                  tiles.dir(), (unsigned long)tiles.loads, (unsigned long)tiles.misses, route.count(),
                  ui.logging ? ui.logName : "-");
    Serial.printf("gps %s  sats %u  alt %.1f m  depart %s  dist %.0f m  alertes 0x%04x\n",
                  telem.fresh(telem.t_gps, now) ? "ok" : "-", telem.gps.sats, telem.altRel, telem.hasHome ? "oui" : "non",
                  telem.distHome, telem.alerts(now));
}

static void fwCheckNow();
static void fwInstallNow();
static void fwRelease();

static void runCommand(char *line, uint32_t now)
{
    char echo[64];
    console_echo(line, echo, sizeof(echo));
    Serial.printf("> %s\n", echo);
    ConsoleCmd c = console_parse(line);
    switch (c.op) {
    case CON_NONE: break;
    case CON_ERROR: Serial.printf("erreur : %s\n", c.error); break;
    case CON_HELP:
        Serial.print(CONSOLE_HELP);
        node.command("HELP", now);
        break;
    case CON_STAT: printStat(now); break;
    case CON_BIND:
    case CON_UID:
        memcpy(settings.uid, c.uid, 6);
        settings.has_uid = 1;
        saveSettings();
        node.announceAck(c.op == CON_BIND ? "BIND" : "UID");
        Serial.printf("UID %02x%02x%02x%02x%02x%02x enregistre, redemarrage\n", c.uid[0], c.uid[1], c.uid[2], c.uid[3],
                      c.uid[4], c.uid[5]);
        delay(200);
        ESP.restart();
        break;
    case CON_UNBIND:
        settings.has_uid = 0;
        memset(settings.uid, 0, 6);
        saveSettings();
        Serial.println("UID oublie, redemarrage");
        delay(200);
        ESP.restart();
        break;
    case CON_THEME:
        settings.theme = (uint8_t)c.value;
        saveSettings();
        chooseTileDir();
        Serial.println("ok");
        break;
    case CON_BRIGHT:
        settings.bright = (uint8_t)c.value;
        setBrightness(settings.bright);
        saveSettings();
        Serial.println("ok");
        break;
    case CON_LOG:
        settings.log = (uint8_t)c.value;
        if (!settings.log) logStop();
        saveSettings();
        Serial.println("ok");
        break;
    case CON_CELLS:
        settings.cells = (uint8_t)c.value;
        telem.th.cells_override = settings.cells;
        telem.cells = settings.cells;
        saveSettings();
        Serial.println("ok");
        break;
    case CON_PAGE:
        ui.page = (uint8_t)c.value;
        Serial.println("ok");
        break;
    case CON_CAL:
        calibrateTouch();
        break;
    case CON_LAST:
        if (telem.hasLast) {
            char b[48];
            fmt_coord(b, sizeof(b), telem.lastLat, telem.lastLon);
            Serial.printf("derniere position : %s  alt %.0f m (GPS)  https://www.openstreetmap.org/?mlat=%.6f&mlon=%.6f#map=17/%.6f/%.6f\n",
                          b, telem.lastAlt, telem.lastLat, telem.lastLon, telem.lastLat, telem.lastLon);
        } else {
            Serial.println("pas de position connue");
        }
        break;
    case CON_HOME:
        Serial.println(homeFromDrone() ? "ok" : "pas de position du drone");
        break;
    case CON_WIFI:
        prefs.putString("wssid", c.ssid);
        prefs.putString("wpass", c.pass);
        memset(c.pass, 0, sizeof(c.pass));
        Serial.printf("Wi-Fi \"%s\" enregistre (PREP ON ou Reglages > Preparer)\n", c.ssid);
        break;
    case CON_WIFI_SHOW: {
        char ssid[33] = "";
        prefs.getString("wssid", ssid, sizeof(ssid));
        if (ssid[0])
            Serial.printf("Wi-Fi : \"%s\" (mot de passe enregistre, non affiche)\n", ssid);
        else
            Serial.println("Wi-Fi : aucun (WIFI <ssid> <mot de passe>)");
        break;
    }
    case CON_WIFI_CLEAR:
        prefs.remove("wssid");
        prefs.remove("wpass");
        Serial.println("Wi-Fi oublie");
        break;
    case CON_PREP:
        if (c.value) prepStart(); else prepStop();
        break;
    case CON_UPDATE:
        fwCheckNow();
        if (!ui.fw.open) fwRelease();
        break;
    case CON_UPDATE_INSTALL:
        fwCheckNow();
        if (ui.fw.canInstall) fwInstallNow();
        if (!ui.fw.open) fwRelease();
        break;
    case CON_TILES: {
        File f = ui.sdOk ? SD_MMC.open(TILE_URL_FILE, FILE_WRITE) : File();
        if (!f) {
            Serial.println("pas de carte SD");
            break;
        }
        f.printf("%s\n", c.url);
        f.close();
        Serial.printf("serveur de tuiles : %s (dans %s)\n", c.url, TILE_URL_FILE);
        break;
    }
    case CON_TILES_SHOW: {
        char tm[200];
        const char *why = "";
        if (readTileServer(tm, sizeof(tm), &why)) Serial.printf("tuiles : %s\n", tm);
        else Serial.println(why);
        break;
    }
    case CON_TILES_CLEAR:
        if (ui.sdOk) SD_MMC.remove(TILE_URL_FILE);
        Serial.println("serveur de tuiles oublie");
        break;
    case CON_GOTO:
        ui.follow = false;
        ui.viewLat = c.lat;
        ui.viewLon = c.lon;
        ui.page = PG_MAP;
        Serial.println("ok");
        break;
    case CON_SERVO:
        settings.servo_out = (uint8_t)c.value;
        saveSettings();
        node.setServoOut(settings.servo_out);
        Serial.printf("servos : %s\n", servo_out_name(settings.servo_out));
        break;
    case CON_RESET:
        telem.resetStats();
        Serial.println("ok");
        break;
    case CON_REBOOT:
        ESP.restart();
        break;
    }
}

static void pollSerial(uint32_t now)
{
    while (Serial.available()) {
        int c = Serial.read();
        if (c < 0) break;
        if (c == '\n' || c == '\r') {
            if (lineLen) {
                lineBuf[lineLen] = 0;
                if (route_to_tracker(lineBuf))
                    node.command(lineBuf, now);
                else
                    runCommand(lineBuf, now);
                memset(lineBuf, 0, sizeof(lineBuf)); // the bind phrase must not linger
                lineLen = 0;
            }
        } else if (lineLen < sizeof(lineBuf) - 1) {
            lineBuf[lineLen++] = (char)c;
        }
    }
}

// ---- input ----------------------------------------------------------------------------------------------------------

static bool touchDown = false;
static uint32_t lastTouchMs = 0;
static int lastX = 0, lastY = 0;

// ---- firmware update (Réglages → version line, console UPDATE) ----------------------------------------------

static bool fwWifiMine = false; // Wi-Fi turned on for the update (not by the preparation mode)
static char fwL1[64] = "", fwL2[64] = "";

static void drawNow()
{
    Canvas cv(fb, SCR_W, SCR_H);
    ui.now = millis();
    ui_draw(cv, ui);
    push();
}

static void fwShow(const char *l1, const char *l2, bool warn, bool busy)
{
    snprintf(fwL1, sizeof(fwL1), "%s", l1);
    snprintf(fwL2, sizeof(fwL2), "%s", l2);
    ui.fw.line1 = fwL1;
    ui.fw.line2 = fwL2;
    ui.fw.warn = warn;
    ui.fw.busy = busy;
    if (ui.fw.open) drawNow();
}

// Wi-Fi for the update: the preparation mode's, or the saved network (ESP-NOW stops: same radio)
static bool fwWifi()
{
    if (WiFi.status() == WL_CONNECTED) return true;
    char ssid[33] = "", pass[65] = "";
    prefs.getString("wssid", ssid, sizeof(ssid));
    prefs.getString("wpass", pass, sizeof(pass));
    if (!ssid[0]) {
        fwShow("Pas de Wi-Fi enregistré", "Console : WIFI <ssid> <mot de passe>", true, false);
        Serial.println("pas de Wi-Fi enregistre : WIFI <ssid> <mot de passe>");
        return false;
    }
    char b[64];
    snprintf(b, sizeof(b), "Connexion à %s…", ssid);
    fwShow(b, "", false, true);
    if (ui.espnowOn) esp_now_deinit();
    ui.espnowOn = false;
    fwWifiMine = true;
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, pass);
    memset(pass, 0, sizeof(pass));
    for (int i = 0; i < 150 && WiFi.status() != WL_CONNECTED; ++i) delay(100);
    if (WiFi.status() == WL_CONNECTED) return true;
    snprintf(b, sizeof(b), "Wi-Fi %s introuvable", ssid);
    fwShow(b, "Vérifie le réseau (console WIFI)", true, false);
    Serial.println(b);
    return false;
}

// Panel closed (or console command done): Wi-Fi off, ESP-NOW back, unless the preparation mode uses it
static void fwRelease()
{
    if (!fwWifiMine) return;
    fwWifiMine = false;
    if (prep_active()) return;
    WiFi.disconnect(true);
    ui.espnowOn = settings.has_uid && startEspNow();
}

static void fwCheckNow()
{
    ui.fw.canInstall = false;
    ui.fw.pct = -1;
    if (!fwWifi()) return;
    fwShow("Lecture du site…", "", false, true);
    if (!fw_check()) {
        fwShow("Vérification impossible", fw_info.err, true, false);
        Serial.printf("mise a jour : %s\n", fw_info.err);
        return;
    }
    char b[64];
    snprintf(b, sizeof(b), "Publiée : %s", fw_info.latest);
    ui.fw.canInstall = fw_info.differs;
    fwShow(b, fw_info.differs ? "Nouvelle version : Installer" : "Déjà à jour", false, false);
    Serial.printf("%s : %s\n", b, fw_info.differs ? "UPDATE INSTALL pour l'installer" : "deja a jour");
}

static void fwProgress(int pct)
{
    ui.fw.pct = pct;
    char b[64];
    snprintf(b, sizeof(b), "Téléchargement et écriture : %d %%", pct);
    fwShow(b, "Ne pas débrancher", false, true);
    if (pct % 10 == 0) Serial.printf("mise a jour : %d %%\n", pct);
}

static void fwInstallNow()
{
    if (!fwWifi()) return;
    fwShow("Téléchargement…", "Ne pas débrancher", false, true);
    fw_install(fwProgress); // restarts the board when it works
    ui.fw.pct = -1;
    fwShow("Échec : le firmware actuel reste en place", fw_info.err, true, false);
    Serial.printf("mise a jour : echec, %s\n", fw_info.err);
}

static void applyAction(const UiAction &a)
{
    if (a.fwCheck) fwCheckNow();
    if (a.fwInstall) fwInstallNow();
    if (a.fwClose) fwRelease();
    if (a.brightness) setBrightness(settings.bright);
    if (a.theme) chooseTileDir();
    if (a.log && !settings.log) logStop();
    if (a.setHome) homeFromDrone();
    if (a.resetStats) telem.resetStats();
    if (a.save) saveSettings();
    if (a.servoOut) node.setServoOut(settings.servo_out);
    if (a.prep) {
        if (prep_active()) prepStop(); else prepStart();
    }
    if (a.cmd[0]) {
        node.command(a.cmd, millis());
        if (!node.lastOk()) ui_toast(ui, node.lastResult(), 3000);
    }
    if (a.calibrate) calibrateTouch();
}

static bool pollTouch(uint32_t now)
{
    if (now - lastTouchMs < 15) return false;
    lastTouchMs = now;
    if (!settings.cal.valid) return false;
    int rx, ry;
    bool pressed = touchRaw(&rx, &ry);
    if (pressed) {
        int x, y;
        touchcal_map(settings.cal, rx, ry, SCR_W, SCR_H, &x, &y);
        if (!touchDown) {
            touchDown = true;
            ui.now = now;
            applyAction(ui_touch(ui, TP_DOWN, x, y));
        } else if (abs(x - lastX) + abs(y - lastY) >= 2) {
            ui.now = now;
            applyAction(ui_touch(ui, TP_MOVE, x, y));
        }
        lastX = x;
        lastY = y;
        return true;
    }
    if (touchDown) {
        touchDown = false;
        ui.now = now;
        applyAction(ui_touch(ui, TP_UP, lastX, lastY));
        return true;
    }
    return false;
}

struct Button {
    uint8_t pin;
    uint8_t activeLevel;
    bool down;
    uint32_t since;
    bool longDone;
};
static Button btnBoot = {PIN_BTN_BOOT, LOW, false, 0, false};
static Button btnOk = {PIN_BTN_OK, HIGH, false, 0, false};

// 0 nothing, 1 short press (on release), 2 long press (once, while held)
static int pollButton(Button &b, uint32_t now, uint32_t longMs)
{
    bool d = digitalRead(b.pin) == b.activeLevel;
    if (d && !b.down) {
        b.down = true;
        b.since = now;
        b.longDone = false;
        return 0;
    }
    if (d && b.down && !b.longDone && now - b.since >= longMs) {
        b.longDone = true;
        return 2;
    }
    if (!d && b.down) {
        b.down = false;
        if (!b.longDone && now - b.since >= 30) return 1;
    }
    return 0;
}

static void powerOff()
{
    Canvas cv(fb, SCR_W, SCR_H);
    ui_draw_splash(cv, FW_FULL, "Arrêt", "(sur USB, l'écran reste allumé)");
    push();
    logStop();
    saveLastPosition(millis(), true);
    delay(800);
    digitalWrite(PIN_PWR_ON, LOW);
}

// ---- setup / loop ---------------------------------------------------------------------------------------------------

void setup()
{
    pinMode(PIN_PWR_ON, OUTPUT);
    digitalWrite(PIN_PWR_ON, HIGH);
    pinMode(PIN_PWR_EN, OUTPUT);
    digitalWrite(PIN_PWR_EN, HIGH);
    ledcSetup(BL_CHANNEL, 5000, 8);
    ledcAttachPin(PIN_BL, BL_CHANNEL);
    ledcWrite(BL_CHANNEL, 0);
    pinMode(PIN_BTN_BOOT, INPUT_PULLUP);
    pinMode(PIN_BTN_OK, INPUT);
    pinMode(PIN_TOUCH_IRQ, INPUT_PULLUP);
    pinMode(PIN_TOUCH_CS, OUTPUT);
    digitalWrite(PIN_TOUCH_CS, HIGH);
    Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.setTxTimeoutMs(0); // never block when no terminal is open
#endif

    fb = (uint16_t *)heap_caps_malloc(SCR_W * SCR_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    tileMem = (uint8_t *)heap_caps_malloc((size_t)TILE_SLOTS * TILE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    routeMem = (double *)heap_caps_malloc(sizeof(double) * 2 * ROUTE_POINTS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    tft.begin();
    tft.setRotation(3); // landscape, 320 x 240 (MADCTL 0xA0, like HomePlanner; 1 = turned by 180 degrees)
    tft.setSwapBytes(true);
    tft.fillScreen(TFT_BLACK);
    if (!fb) { // no PSRAM: wrong board or wrong build options
        tft.setTextColor(TFT_RED, TFT_BLACK);
        tft.drawString("PSRAM absente : carte ou options de compilation ?", 4, 110, 2);
        setBrightness(16);
        Serial.println("erreur : PSRAM absente");
        while (true) delay(1000);
    }

    prefs.begin("display", false);
    loadSettings();
    if (!settings.cal.valid) // LilyGO's default calibration until the user makes one (Réglages -> Tactile)
        settings.cal = touchcal_from_edges(TOUCH_RAW90_LEFT, TOUCH_RAW90_RIGHT, TOUCH_RAWD0_TOP, TOUCH_RAWD0_BOTTOM, true,
                                           SCR_W, SCR_H);
    setBrightness(settings.bright);
    Canvas cv(fb, SCR_W, SCR_H);
    ui_draw_splash(cv, FW_FULL, "Démarrage…", nullptr);
    push();

    touchSPI.begin(PIN_TOUCH_SCLK, PIN_TOUCH_MISO, PIN_TOUCH_MOSI, PIN_TOUCH_CS);

    SD_MMC.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0);
    ui.sdOk = SD_MMC.begin("/sdcard", true); // 1-bit mode
    tiles.begin(tileMem, tileMem ? TILE_SLOTS : 0, sdReadTile, nullptr);
    route.begin(routeMem, routeMem ? ROUTE_POINTS : 0);
    chooseTileDir();
    loadRoute();
    prep_setup(&tiles);

    fw_begin();
    if (fw_info.rolledBack[0]) ui_toast(ui, "Mise à jour annulée : version précédente", 5000);
    rxQueue = xQueueCreate(16, sizeof(NowPkt));
    ui.espnowOn = settings.has_uid && startEspNow();
    node.begin(settings.servo_out, settings.uid, settings.has_uid, ui.espnowOn, millis());

    ui.settings = &settings;
    ui.telem = &telem;
    ui.tiles = &tiles;
    ui.route = &route;
    ui.version = FW_FULL;
    ui.page = settings.page;

    char l1[80], l2[64];
    snprintf(l1, sizeof(l1), "%s · SD %s · trace %d pts", settings.has_uid ? "UID ok" : "pas d'UID",
             ui.sdOk ? "ok" : "absente", route.count());
    snprintf(l2, sizeof(l2), "%s", settings.has_uid ? "" : "Console USB : BIND <phrase de liaison>");
    ui_draw_splash(cv, FW_FULL, l1, l2);
    push();
    Serial.printf("esp-tracker display %s  (HELP pour les commandes)\n", FW_FULL);
    delay(1200);
}

void loop()
{
    uint32_t now = millis();
    NowPkt p;
    for (int i = 0; i < 16 && xQueueReceive(rxQueue, &p, 0) == pdTRUE; ++i) handlePacket(p, now);
    telem.tick(now);
    pollSerial(now);
    bool touched = pollTouch(now);

    switch (pollButton(btnOk, now, 2000)) {
    case 1: ui_next_page(ui, 1); touched = true; break;
    case 2: powerOff(); break;
    default: break;
    }
    if (pollButton(btnBoot, now, 2000) == 1) {
        ui_next_page(ui, -1);
        touched = true;
    }

    node.poll(now);
    syncHome();
    logPoll(now);
    fw_tick(now);
    saveLastPosition(now, !telem.fresh(telem.t_gps, now)); // also right away when the GPS stops

    // board battery, every 2 s (0 on USB: the reading is then the charger's ~4.2-5 V)
    static uint32_t batMs = 0;
    if (now - batMs >= 2000) {
        batMs = now;
        float v = analogReadMilliVolts(PIN_BAT_ADC) * 2 / 1000.0f;
        ui.boardVolts = (v > 2.5f && v < 4.35f) ? v : 0;
    }

    // frame rate: HUD 20 fps, map 8 fps, other pages 4 fps; at once after a touch
    static uint32_t lastDraw = 0;
    uint32_t period = ui.page == PG_HUD ? 50 : (ui.page == PG_MAP ? 125 : 250);
    if (touched || now - lastDraw >= period) {
        lastDraw = now;
        ui.now = now;
        Canvas cv(fb, SCR_W, SCR_H);
        node.fillView(ui.trk, now);
        prep_poll(now, ui.prep);
        ui_draw(cv, ui);
        prepWantVisible(now);
        push();
    }
    delay(1);
}
