// Preparation mode on the T-HMI: Wi-Fi instead of ESP-NOW, and the map tiles you look at are fetched from
// tile.openstreetmap.org into /tiles_osm on the card (see lib/display_core/tileprep.h for the rules).
// Downloads run in their own task so the screen stays responsive.
#pragma once
#include <stdint.h>

#include "tilemap.h"
#include "tileprep.h"
#include "ui.h"

void prep_setup(TileCache *tiles);                 // once, after the SD card and the tile cache
bool prep_enter(const char *ssid, const char *pass); // radio to Wi-Fi (the caller stops ESP-NOW first)
void prep_exit();                                  // Wi-Fi off; the caller restarts ESP-NOW
bool prep_active();
void prep_want(const TileXY *t, int n, uint32_t now); // visible tiles the card does not have
void prep_poll(uint32_t now, PrepView &view);      // results of the download task -> tile cache, screen
