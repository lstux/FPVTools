#include "prep_wifi.h"

#include <Arduino.h>
#include <FS.h>
#include <HTTPClient.h>
#include <SD_MMC.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <string.h>

static TileCache *cache = nullptr;
static TilePrep queue;                 // shared with the task: always under `lock`
static SemaphoreHandle_t lock = nullptr;
static volatile bool active = false;
static char ssidCopy[33] = "";
static uint32_t enteredAt = 0;
static char stateText[64] = "";
static char lastErr[48] = "";          // why the last tile failed (under `lock`), shown on the map
static char errText[48] = "";          // copy for the UI (main loop)
static char tmpl[200] = "";            // tile URL template (tile_template), under `lock`
static bool lightTheme = false;        // {theme} = light, and themed tiles go to /tiles_light

static const int DONE_MAX = 16;        // finished tiles waiting for the main loop (cache refresh)
static TileXY doneTiles[DONE_MAX];
static int doneCount = 0;

static uint8_t *pngBuf = nullptr;      // PSRAM: downloaded PNG
static const size_t PNG_MAX = 120 * 1024;
static uint8_t *rawBuf = nullptr;      // PSRAM: converted tile
static void *pngWork = nullptr;        // PSRAM: decoder state

// HTTP body -> PSRAM buffer
class BufStream : public Stream {
public:
    size_t len = 0;
    bool overflow = false;
    size_t write(uint8_t b) override
    {
        if (len >= PNG_MAX) {
            overflow = true;
            return 0;
        }
        pngBuf[len++] = b;
        return 1;
    }
    size_t write(const uint8_t *b, size_t n) override
    {
        if (len + n > PNG_MAX) {
            overflow = true;
            n = PNG_MAX - len;
        }
        memcpy(pngBuf + len, b, n);
        len += n;
        return n;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
};

static bool ensureDir(const char *p)
{
    return SD_MMC.exists(p) || SD_MMC.mkdir(p);
}

static bool writeTile(const TileXY &t, const char *root)
{
    char dir[48], path[64], tmp[64];
    snprintf(dir, sizeof(dir), "%s/%d", root, t.z);
    if (!ensureDir(root) || !ensureDir(dir)) return false;
    snprintf(dir, sizeof(dir), "%s/%d/%ld", root, t.z, (long)t.x);
    if (!ensureDir(dir)) return false;
    snprintf(path, sizeof(path), "%s/%ld.raw", dir, (long)t.y);
    snprintf(tmp, sizeof(tmp), "%s/%ld.tmp", dir, (long)t.y);
    File f = SD_MMC.open(tmp, FILE_WRITE);
    if (!f) return false;
    size_t n = f.write(rawBuf, TILE_BYTES);
    f.close();
    if (n != (size_t)TILE_BYTES) {
        SD_MMC.remove(tmp);
        return false;
    }
    SD_MMC.remove(path);
    return SD_MMC.rename(tmp, path); // a half-written tile is never seen by the map
}

static void downloadTask(void *)
{
    WiFiClientSecure tls;
    tls.setInsecure(); // map pictures: no secret to protect; a home server often has its own certificate
    WiFiClient plain;
    HTTPClient http;
    http.setReuse(true); // keep the connection between tiles
    http.setUserAgent(TILE_PREP_UA);
    http.setTimeout(15000);
    for (;;) {
        if (!active || WiFi.status() != WL_CONNECTED) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        TileXY t;
        char tm[200];
        xSemaphoreTake(lock, portMAX_DELAY);
        bool got = queue.next(&t, millis());
        snprintf(tm, sizeof(tm), "%s", tmpl);
        bool light = lightTheme;
        xSemaphoreGive(lock);
        if (!got) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        char url[240];
        tile_url(url, sizeof(url), tm, t, light);
        // a server that draws the theme: straight into the theme's folder; otherwise /tiles_osm
        const char *root = tile_themed(tm) ? (light ? "/tiles_light" : "/tiles_dark") : TILE_PREP_DIR;
        bool ok = false;
        int code = -1;
        char why[48] = "adresse invalide";
        bool began = strncmp(url, "https://", 8) == 0 ? http.begin(tls, url) : http.begin(plain, url);
        if (began) {
            code = http.GET();
            if (code == 200) {
                BufStream body;
                http.writeToStream(&body);
                const char *err = "";
                if (body.overflow) snprintf(why, sizeof(why), "tuile trop grosse");
                else if (body.len == 0) snprintf(why, sizeof(why), "réponse vide");
                else if (!tilepng_decode(pngWork, pngBuf, (int)body.len, rawBuf, &err)) snprintf(why, sizeof(why), "%s", err);
                else if (!(ok = writeTile(t, root))) snprintf(why, sizeof(why), "écriture SD impossible");
            } else if (code > 0) {
                snprintf(why, sizeof(why), "HTTP %d", code);
            } else {
                snprintf(why, sizeof(why), "réseau : %s", HTTPClient::errorToString(code).c_str());
            }
            http.end();
        }
        if (!ok) Serial.printf("preparation : %s -> %s\n", url, why);
        xSemaphoreTake(lock, portMAX_DELAY);
        queue.done(t, ok, millis());
        if (code == 403 || code == 418 || code == 429) {
            char why[48];
            snprintf(why, sizeof(why), "serveur : refus (HTTP %d)", code);
            queue.stop(why);
        }
        if (ok && doneCount < DONE_MAX) doneTiles[doneCount++] = t;
        if (!ok) snprintf(lastErr, sizeof(lastErr), "%s", why);
        xSemaphoreGive(lock);
        vTaskDelay(pdMS_TO_TICKS(ok ? 50 : 500)); // one request at a time, never in a tight loop
    }
}

void prep_setup(TileCache *tiles)
{
    cache = tiles;
    lock = xSemaphoreCreateMutex();
    pngBuf = (uint8_t *)heap_caps_malloc(PNG_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    rawBuf = (uint8_t *)heap_caps_malloc(TILE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    pngWork = heap_caps_malloc(tilepng_work_size(), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pngBuf && rawBuf && pngWork) xTaskCreatePinnedToCore(downloadTask, "tiles", 12288, nullptr, 1, nullptr, 0);
}

bool prep_enter(const char *ssid, const char *pass, const char *urlTemplate)
{
    if (!pngBuf || !rawBuf || !pngWork || !ssid || !*ssid) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    snprintf(tmpl, sizeof(tmpl), "%s", urlTemplate);
    xSemaphoreGive(lock);
    snprintf(ssidCopy, sizeof(ssidCopy), "%s", ssid);
    WiFi.disconnect(true);
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, pass);
    xSemaphoreTake(lock, portMAX_DELAY);
    queue.reset();
    lastErr[0] = 0;
    doneCount = 0;
    xSemaphoreGive(lock);
    enteredAt = millis();
    active = true;
    return true;
}

void prep_exit()
{
    active = false;
    delay(50);
    WiFi.disconnect(true);
}

bool prep_active() { return active; }

void prep_theme(bool light)
{
    if (!lock) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    lightTheme = light;
    xSemaphoreGive(lock);
}

void prep_want(const TileXY *t, int n, uint32_t now)
{
    if (!active) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    queue.want(t, n, now);
    xSemaphoreGive(lock);
}

void prep_poll(uint32_t now, PrepView &view)
{
    view.on = active;
    if (!active) {
        view.online = false;
        return;
    }
    bool online = WiFi.status() == WL_CONNECTED;
    char s[64];
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < doneCount; ++i) cache->forget(doneTiles[i].z, doneTiles[i].x, doneTiles[i].y);
    doneCount = 0;
    snprintf(errText, sizeof(errText), "%s", lastErr);
    view.lastErr = errText;
    view.fetched = queue.fetched;
    view.failed = queue.failed;
    view.queued = queue.queued();
    if (queue.stopped()) snprintf(s, sizeof(s), "%s", queue.why());
    else if (online) snprintf(s, sizeof(s), "Wi-Fi %s", ssidCopy);
    else if (now - enteredAt > 20000) snprintf(s, sizeof(s), "Wi-Fi %s introuvable", ssidCopy);
    else snprintf(s, sizeof(s), "connexion à %s…", ssidCopy);
    snprintf(stateText, sizeof(stateText), "%s", s);
    bool stopped = queue.stopped();
    xSemaphoreGive(lock);
    view.state = stateText; // read by the UI from the main loop only
    view.online = online && !stopped;
}
