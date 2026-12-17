#include "fwupdate.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFiClientSecure.h>
#include <esp_ota_ops.h>
#include <string.h>

#include "board.h"
#include "rootcas.h"
#include "fwmanifest.h"

#ifndef FW_VALID_AFTER_MS
#define FW_VALID_AFTER_MS 60000
#endif

// The framework validates a new firmware as soon as it starts: we would rather wait until it has run a while.
extern "C" bool verifyRollbackLater() { return true; }

FwInfo fw_info;
static char md5[33] = "";
static long fwSize = 0;

static bool runningPending()
{
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    return run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

void fw_begin()
{
    fw_info.pending = runningPending();
    Preferences p;
    p.begin("fwup", false);
    char tried[40] = "";
    p.getString("try", tried, sizeof(tried));
    if (tried[0] && !fw_info.pending && strcmp(tried, FW_FULL) != 0) {
        snprintf(fw_info.rolledBack, sizeof(fw_info.rolledBack), "%s", tried);
        Serial.printf("mise a jour : %s est revenue en arriere\n", tried);
    }
    if (tried[0] && !fw_info.pending) p.remove("try");
    p.end();
    if (fw_info.pending) Serial.println("mise a jour : nouveau firmware, valide apres une minute de fonctionnement");
}

void fw_tick(uint32_t now)
{
    if (!fw_info.pending || now < FW_VALID_AFTER_MS) return;
    esp_ota_mark_app_valid_cancel_rollback();
    fw_info.pending = false;
    Preferences p;
    p.begin("fwup", false);
    p.remove("try");
    p.end();
    Serial.println("mise a jour : nouveau firmware valide");
}

static bool fetch(HTTPClient &http, WiFiClientSecure &tls, const char *file, int &code)
{
    tls.setCACert(UPDATE_ROOT_CAS);
    http.setConnectTimeout(8000);
    http.setTimeout(15000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    char url[160];
    snprintf(url, sizeof(url), "%s%s", UPDATE_URL, file);
    if (!http.begin(tls, url)) {
        code = -1;
        return false;
    }
    http.setUserAgent("esp-tracker-display/" FW_FULL);
    code = http.GET();
    return code == 200;
}

bool fw_check()
{
    WiFiClientSecure tls;
    HTTPClient http;
    int code = 0;
    fw_info.err[0] = 0;
    if (!fetch(http, tls, "manifest.json", code)) {
        if (code > 0) snprintf(fw_info.err, sizeof(fw_info.err), "site : erreur %d", code);
        else snprintf(fw_info.err, sizeof(fw_info.err), "site injoignable");
        http.end();
        return false;
    }
    String body = http.getString();
    http.end();
    FwManifest m;
    if (!fw_parse_manifest(body.c_str(), &m)) {
        snprintf(fw_info.err, sizeof(fw_info.err), "manifest illisible");
        return false;
    }
    snprintf(fw_info.latest, sizeof(fw_info.latest), "%s", m.version);
    snprintf(md5, sizeof(md5), "%s", m.md5);
    fwSize = m.size;
    fw_info.differs = strcmp(m.version, FW_FULL) != 0;
    fw_info.checked = true;
    Serial.printf("mise a jour : publiee %s, installee %s\n", fw_info.latest, FW_FULL);
    return true;
}

static void (*progressCb)(int) = nullptr;
static int lastPct = -1;

bool fw_install(void (*progress)(int))
{
    if (!fw_info.checked && !fw_check()) return false;
    WiFiClientSecure tls;
    HTTPClient http;
    int code = 0;
    if (!fetch(http, tls, "firmware.bin", code)) {
        snprintf(fw_info.err, sizeof(fw_info.err), "telechargement : erreur %d", code);
        http.end();
        return false;
    }
    int len = http.getSize();
    if (len < 100000 || (fwSize && len != fwSize)) {
        snprintf(fw_info.err, sizeof(fw_info.err), "taille inattendue");
        http.end();
        return false;
    }
    if (!Update.begin(len)) {
        snprintf(fw_info.err, sizeof(fw_info.err), "pas de place pour la mise a jour");
        http.end();
        return false;
    }
    if (strlen(md5) == 32) Update.setMD5(md5);
    progressCb = progress;
    lastPct = -1;
    Update.onProgress([](size_t done, size_t total) {
        int pct = total ? (int)(done * 100 / total) : 0;
        if (pct != lastPct && progressCb) progressCb(pct);
        lastPct = pct;
    });
    size_t written = Update.writeStream(*http.getStreamPtr());
    http.end();
    if (written != (size_t)len || !Update.end()) {
        snprintf(fw_info.err, sizeof(fw_info.err), "ecriture : erreur %d", (int)Update.getError());
        Update.abort();
        return false;
    }
    Preferences p;
    p.begin("fwup", false);
    p.putString("try", fw_info.latest); // if it rolls back, we will know at the next start
    p.end();
    Serial.println("mise a jour : installee, redemarrage");
    delay(500);
    ESP.restart();
    return true;
}
