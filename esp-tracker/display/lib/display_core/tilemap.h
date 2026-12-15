// Map tiles from the SD card, in the format of the BikeCopilot project (github.com/lstux/CYD-BikeCopilot,
// OSM-tiles/make_tiles.py), so the same card works in both:
//
//   /tiles_dark/<z>/<x>/<y>.raw   and   /tiles_light/<z>/<x>/<y>.raw
//   256 x 256 pixels, RGB565 big-endian, 131072 bytes, Web Mercator (OpenStreetMap numbering)
//
//   /tiles_osm/<z>/<x>/<y>.raw    same, OpenStreetMap's own colours: written by the T-HMI's preparation mode
//                                 (Wi-Fi, tiles fetched as you look at the map), used when no themed tile exists
// plus an optional /route.gpx drawn over the map. This file has no hardware access: the firmware gives the
// cache a function that reads a file, the PC tests give it one that reads a folder.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "canvas.h"

static const int TILE_PX = 256;
static const int TILE_BYTES = TILE_PX * TILE_PX * 2;
static const int MAP_ZMIN = 13, MAP_ZMAX = 17; // zooms that make_tiles.py proposes; others are tried too

// Web Mercator: position in "world pixels" at zoom z (256-pixel tiles).
void map_world_px(double lat, double lon, int z, double *x, double *y);
void map_latlon(double x, double y, int z, double *lat, double *lon);
// Ground metres per screen pixel at a latitude.
double map_m_per_px(double lat, int z);
// "/tiles_dark/16/33017/22786.raw"
void map_tile_path(char *out, size_t n, const char *dir, int z, int x, int y);

// Reads exactly TILE_BYTES bytes of the file at `path` into `dst`; returns false if absent or short.
typedef bool (*TileReadFn)(void *ctx, const char *path, uint8_t *dst);

// LRU cache of whole tiles, converted to native RGB565 once when loaded. Each slot is 128 KiB: on the
// T-HMI they live in PSRAM. Missing tiles are remembered too, so the SD is not searched again every frame.
class TileCache {
public:
    // `buffers`: `slots` areas of TILE_BYTES bytes each.
    void begin(uint8_t *buffers, int slots, TileReadFn fn, void *ctx);
    void setDir(const char *dir);  // "/tiles_dark" ...; empties the cache
    // Folders tried, in order, when the tile is not in dir() (up to 2), e.g. "/tiles_light", "/tiles_osm".
    void setFallbacks(const char *a, const char *b = nullptr);
    const char *dir() const { return dir_; }
    // Forget what is known about one tile (it was just written to the card): read again next time.
    void forget(int z, int x, int y);
    // Native RGB565 pixels of a tile, or nullptr if it is not on the card.
    const uint16_t *get(int z, int x, int y);
    void clear();
    uint32_t loads = 0, misses = 0;

private:
    struct Slot {
        int32_t z = -1, x = 0, y = 0;
        bool ok = false;
        uint32_t used = 0;
    };
    static const int MAX_SLOTS = 48;
    Slot slots_[MAX_SLOTS];
    uint8_t *buf_ = nullptr;
    int n_ = 0;
    TileReadFn fn_ = nullptr;
    void *ctx_ = nullptr;
    char dir_[24] = "/tiles_dark";
    char fb_[2][24] = {"", ""};
    uint32_t tick_ = 0;
};

// Draws the map so that world pixel (wx, wy) at zoom z lands on screen point (sx, sy), inside the canvas'
// rectangle (x, y, w, h). Missing tiles are filled with `bg` and a faint grid. Returns the number of
// tiles found.
int map_compose(Canvas &cv, TileCache &cache, int z, double wx, double wy, int sx, int sy, int x, int y, int w, int h,
                uint16_t bg, uint16_t grid);

// Scale bar: a round length (1, 2, 5 x 10^n m) that is at most `maxPx` pixels long.
void map_scale(double mPerPx, int maxPx, int *px, char *label, size_t n);

// Route from a GPX file (track or route points), simplified to at most `cap` points.
class GpxRoute {
public:
    void begin(double *storage, int cap) { pts_ = storage; cap_ = cap; clear(); }
    void clear() { n_ = 0; state_ = 0; tag_ = 0; attr_[0] = 0; }
    // Feed the file a chunk at a time.
    void feed(const char *data, size_t n);
    int count() const { return n_; }
    double lat(int i) const { return pts_[2 * i]; }
    double lon(int i) const { return pts_[2 * i + 1]; }

private:
    double *pts_ = nullptr;
    int cap_ = 0, n_ = 0;
    int state_ = 0;      // 0 text, 1 inside a tag
    int tag_ = 0;        // length of attr_
    char attr_[160];
    void endTag();
    void add(double la, double lo);
};
