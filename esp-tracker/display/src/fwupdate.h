// Firmware update of the T-HMI from the project site (GitHub Pages): firmware/thmi/manifest.json gives the published
// version, size and md5 of firmware.bin (.github/pages/build-site.sh). Same principle as CYD-BikeCopilot
// (common/src/fwupdate.h).
//
// HTTPS checked against include/rootcas.h; size and md5 checked before switching. Roll back: the new firmware is
// kept only after FW_VALID_AFTER_MS of running; if it crashes before, the bootloader goes back to the previous one.
// Wi-Fi must be connected (main.cpp does it with the saved network).
#pragma once
#include <stdint.h>

struct FwInfo {
    bool checked = false;      // manifest read
    char latest[40] = "";      // published version
    bool differs = false;      // not the one running
    char err[48] = "";         // last error, in words
    bool pending = false;      // this firmware is not validated yet
    char rolledBack[40] = "";  // version that rolled back at the last start
};

extern FwInfo fw_info;

void fw_begin();                          // at start: pending validation? previous attempt rolled back?
void fw_tick(uint32_t now);               // in loop(): validates a new firmware once it has run long enough
bool fw_check();                          // reads the manifest; false: see fw_info.err
bool fw_install(void (*progress)(int));   // downloads, writes, restarts; returns only on failure (fw_info.err)
