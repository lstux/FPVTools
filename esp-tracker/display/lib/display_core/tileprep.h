// Preparation mode of the T-HMI: with Wi-Fi on, the map tiles you look at and that the card does not have are
// fetched from YOUR tile server and written to the card, so they are there at the field.
//
// The server is the one line of /tiles.url on the SD card (the same file as CYD-BikeCopilot, same card):
//   http://192.168.1.20:8080                        a CYD-BikeCopilot tileserver/ (styles bikecopilot-dark/-light)
//   http://host/path/{theme}/{z}/{x}/{y}.png        template; {theme} -> dark or light: tiles already themed,
//                                                   stored in /tiles_dark or /tiles_light
//   https://host/{z}/{x}/{y}.png?key=...            template without {theme}: stored as is in /tiles_osm
// OpenStreetMap's own servers are refused: their tile usage policy forbids keeping tiles for offline use.
// One request at a time, identifying User-Agent. This file has the parts without hardware: which tiles are on
// screen, in which order to fetch them, retries, URLs. The firmware does HTTP, PNG and SD.
#pragma once
#include <stddef.h>
#include <stdint.h>

static const char TILE_PREP_DIR[] = "/tiles_osm";  // tiles from a template without {theme}
static const char TILE_URL_FILE[] = "/tiles.url";
static const char TILE_PREP_UA[] = "esp-tracker-display/0.3 (+https://github.com/lstux/FPVTools; T-HMI telemetry screen)";

struct TileXY {
    int8_t z;
    int32_t x, y;
};
static inline bool tile_eq(const TileXY &a, const TileXY &b) { return a.z == b.z && a.x == b.x && a.y == b.y; }

// Tiles covering the canvas rectangle (x, y, w, h) when world pixel (wx, wy) at zoom z is at screen point (sx, sy):
// the same set map_compose() draws, nearest to (sx, sy) first. Returns how many were written (at most `max`).
int map_visible_tiles(int z, double wx, double wy, int sx, int sy, int x, int y, int w, int h, TileXY *out, int max);

// One line of /tiles.url -> URL template (spaces and line end removed; a bare server address gets the path of the
// tileserver/ styles). false: empty, or not http(s)://.
bool tile_template(const char *line, char *out, size_t n);
bool tile_themed(const char *tmpl);     // has {theme}: the server draws the theme, store in the theme's folder
bool tile_forbidden(const char *tmpl);  // an OpenStreetMap server (offline use not allowed)
// URL of a tile: {z} {x} {y} and {theme} (dark / light) replaced; false when it does not fit (never truncated)
bool tile_url(char *out, size_t n, const char *tmpl, const TileXY &t, bool light);

// What to fetch next. The firmware gives it the visible tiles the card lacks after each map frame; the download
// task asks for the next one and reports the result.
class TilePrep {
public:
    static const int WANT = 24, FAILED = 32;
    // Tiles wanted now (replaces the previous list: tiles that left the screen are no longer fetched).
    void want(const TileXY *t, int n, uint32_t now);
    // Next tile to fetch (not being fetched, not failed recently); false when there is nothing to do.
    bool next(TileXY *t, uint32_t now);
    void done(const TileXY &t, bool ok, uint32_t now); // after a download (ok = written to the card)
    void stop(const char *why);    // server refused (403 / 429...): nothing more until reset()
    void reset();
    bool stopped() const { return stopped_; }
    const char *why() const { return why_; }
    int queued() const { return nWant_; }
    uint32_t fetched = 0, failed = 0;

private:
    TileXY want_[WANT];
    int nWant_ = 0;
    struct Fail {
        TileXY t;
        uint32_t until;
    } fail_[FAILED];
    int nFail_ = 0;
    bool busy_ = false;
    TileXY current_ = {0, 0, 0};
    bool stopped_ = false;
    char why_[48] = "";
    bool recentlyFailed(const TileXY &t, uint32_t now) const;
};

// Converts a downloaded 256x256 PNG tile to the card format (RGB565 big-endian, TILE_BYTES bytes).
// `work` points to tilepng_work_size() bytes (the decoder's state, ~55 KB: PSRAM on the T-HMI).
// Implemented in tilepng.cpp, with the PNGdec library.
size_t tilepng_work_size();
bool tilepng_decode(void *work, const uint8_t *png, int len, uint8_t *raw, const char **err);
