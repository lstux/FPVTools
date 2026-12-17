// Firmware update: the parts without hardware (tested on the PC): reading the site's manifest.json.
#pragma once
#include <stddef.h>

struct FwManifest {
    char version[40];
    char md5[33];
    long size;
};

// Reads "version" and the "ota" object (md5, size) of firmware/<env>/manifest.json. false: no version.
bool fw_parse_manifest(const char *json, FwManifest *out);
