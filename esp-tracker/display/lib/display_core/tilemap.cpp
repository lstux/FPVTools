#include "tilemap.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void map_world_px(double lat, double lon, int z, double *x, double *y)
{
    double n = 256.0 * (double)(1UL << z);
    if (lat > 85.05) lat = 85.05;
    if (lat < -85.05) lat = -85.05;
    *x = (lon + 180.0) / 360.0 * n;
    double s = sin(lat * M_PI / 180.0);
    *y = (0.5 - log((1.0 + s) / (1.0 - s)) / (4.0 * M_PI)) * n;
}

void map_latlon(double x, double y, int z, double *lat, double *lon)
{
    double n = 256.0 * (double)(1UL << z);
    *lon = x / n * 360.0 - 180.0;
    double m = M_PI * (1.0 - 2.0 * y / n);
    *lat = atan(sinh(m)) * 180.0 / M_PI;
}

double map_m_per_px(double lat, int z)
{
    return 156543.03392 * cos(lat * M_PI / 180.0) / (double)(1UL << z);
}

void map_tile_path(char *out, size_t n, const char *dir, int z, int x, int y)
{
    snprintf(out, n, "%s/%d/%d/%d.raw", dir, z, x, y);
}

// ---- cache ------------------------------------------------------------------------------------------

void TileCache::begin(uint8_t *buffers, int slots, TileReadFn fn, void *ctx)
{
    buf_ = buffers;
    n_ = slots > MAX_SLOTS ? MAX_SLOTS : slots;
    fn_ = fn;
    ctx_ = ctx;
    clear();
}

void TileCache::clear()
{
    for (int i = 0; i < MAX_SLOTS; ++i) {
        slots_[i].z = -1;
        slots_[i].ok = false;
        slots_[i].used = 0;
    }
}

void TileCache::setDir(const char *dir)
{
    if (strcmp(dir, dir_) == 0) return;
    snprintf(dir_, sizeof(dir_), "%s", dir);
    clear();
}

void TileCache::setFallbacks(const char *a, const char *b)
{
    char na[24], nb[24];
    snprintf(na, sizeof(na), "%s", a ? a : "");
    snprintf(nb, sizeof(nb), "%s", b ? b : "");
    if (strcmp(na, fb_[0]) == 0 && strcmp(nb, fb_[1]) == 0) return;
    memcpy(fb_[0], na, sizeof(na));
    memcpy(fb_[1], nb, sizeof(nb));
    clear();
}

void TileCache::forget(int z, int x, int y)
{
    for (int i = 0; i < n_; ++i) {
        Slot &s = slots_[i];
        if (s.z == z && s.x == x && s.y == y) {
            s.z = -1;
            s.ok = false;
            s.used = 0;
        }
    }
}

const uint16_t *TileCache::get(int z, int x, int y)
{
    if (!n_ || !fn_) return nullptr;
    int max = 1 << z;
    if (x < 0 || y < 0 || x >= max || y >= max) return nullptr;
    ++tick_;
    Slot *victim = &slots_[0];
    for (int i = 0; i < n_; ++i) {
        Slot &s = slots_[i];
        if (s.z == z && s.x == x && s.y == y) {
            s.used = tick_;
            return s.ok ? (const uint16_t *)(buf_ + (size_t)i * TILE_BYTES) : nullptr;
        }
        if (s.used < victim->used) victim = &s;
    }
    int idx = (int)(victim - slots_);
    uint8_t *dst = buf_ + (size_t)idx * TILE_BYTES;
    char path[64];
    victim->z = z;
    victim->x = x;
    victim->y = y;
    victim->used = tick_;
    map_tile_path(path, sizeof(path), dir_, z, x, y);
    victim->ok = fn_(ctx_, path, dst);
    for (int f = 0; f < 2 && !victim->ok; ++f) {
        if (!fb_[f][0]) continue;
        map_tile_path(path, sizeof(path), fb_[f], z, x, y);
        victim->ok = fn_(ctx_, path, dst);
    }
    if (victim->ok) {
        ++loads;
        // big-endian on the card -> native order in memory
        uint16_t *p = (uint16_t *)dst;
        for (int i = 0; i < TILE_PX * TILE_PX; ++i) p[i] = (uint16_t)((dst[2 * i] << 8) | dst[2 * i + 1]);
    } else {
        ++misses;
    }
    return victim->ok ? (const uint16_t *)dst : nullptr;
}

// ---- composition -------------------------------------------------------------------------------------

int map_compose(Canvas &cv, TileCache &cache, int z, double wx, double wy, int sx, int sy, int x, int y, int w, int h,
                uint16_t bg, uint16_t grid)
{
    // world pixel of the canvas rectangle's top-left corner
    double ox = wx - (sx - x), oy = wy - (sy - y);
    long wx0 = (long)floor(ox), wy0 = (long)floor(oy);
    long tx0 = (long)floor(wx0 / (double)TILE_PX), ty0 = (long)floor(wy0 / (double)TILE_PX);
    long tx1 = (long)floor((wx0 + w - 1) / (double)TILE_PX), ty1 = (long)floor((wy0 + h - 1) / (double)TILE_PX);
    int found = 0;
    uint16_t *px = cv.pixels();
    int W = cv.width(), H = cv.height();
    for (long ty = ty0; ty <= ty1; ++ty) {
        for (long tx = tx0; tx <= tx1; ++tx) {
            // intersection of this tile with the rectangle, in screen coordinates
            long sx0 = tx * TILE_PX - wx0 + x, sy0 = ty * TILE_PX - wy0 + y;
            long ax = sx0 < x ? x : sx0, ay = sy0 < y ? y : sy0;
            long bx = sx0 + TILE_PX > x + w ? x + w : sx0 + TILE_PX;
            long by = sy0 + TILE_PX > y + h ? y + h : sy0 + TILE_PX;
            if (ax < 0) ax = 0;
            if (ay < 0) ay = 0;
            if (bx > W) bx = W;
            if (by > H) by = H;
            if (ax >= bx || ay >= by) continue;
            const uint16_t *t = cache.get(z, (int)tx, (int)ty);
            if (t) {
                ++found;
                for (long j = ay; j < by; ++j)
                    memcpy(px + j * W + ax, t + (j - sy0) * TILE_PX + (ax - sx0), (size_t)(bx - ax) * 2);
            } else {
                for (long j = ay; j < by; ++j) {
                    uint16_t *row = px + j * W;
                    bool gl = ((j - sy0) % 64) == 0;
                    for (long i = ax; i < bx; ++i) row[i] = (gl || ((i - sx0) % 64) == 0) ? grid : bg;
                }
            }
        }
    }
    return found;
}

void map_scale(double mPerPx, int maxPx, int *px, char *label, size_t n)
{
    double maxM = mPerPx * maxPx;
    double p = pow(10.0, floor(log10(maxM)));
    double v = p;
    if (5 * p <= maxM)
        v = 5 * p;
    else if (2 * p <= maxM)
        v = 2 * p;
    *px = (int)(v / mPerPx + 0.5);
    if (v >= 1000)
        snprintf(label, n, "%g km", v / 1000.0);
    else
        snprintf(label, n, "%g m", v);
}

// ---- GPX -----------------------------------------------------------------------------------------------

static bool attrValue(const char *s, const char *name, double *out)
{
    size_t k = strlen(name);
    for (const char *p = s; (p = strstr(p, name)) != nullptr; p += k) {
        if (p != s && p[-1] != ' ' && p[-1] != '\t' && p[-1] != '\n' && p[-1] != '\r') continue;
        const char *q = p + k;
        while (*q == ' ') ++q;
        if (*q != '=') continue;
        ++q;
        while (*q == ' ') ++q;
        if (*q != '"' && *q != '\'') continue;
        ++q;
        char *end;
        double v = strtod(q, &end);
        if (end == q) return false;
        *out = v;
        return true;
    }
    return false;
}

void GpxRoute::add(double la, double lo)
{
    if (!pts_ || cap_ < 2) return;
    if (n_ && fabs(pts_[2 * (n_ - 1)] - la) < 1e-5 && fabs(pts_[2 * (n_ - 1) + 1] - lo) < 1e-5) return; // ~1 m
    if (n_ == cap_) { // full: keep every other point (the last one stays)
        int m = 0;
        for (int i = 0; i < n_; i += 2, ++m) {
            pts_[2 * m] = pts_[2 * i];
            pts_[2 * m + 1] = pts_[2 * i + 1];
        }
        n_ = m;
    }
    pts_[2 * n_] = la;
    pts_[2 * n_ + 1] = lo;
    ++n_;
}

void GpxRoute::endTag()
{
    attr_[tag_] = 0;
    // <trkpt ...> or <rtept ...> (closing tags and others are ignored)
    if (strncmp(attr_, "trkpt", 5) == 0 || strncmp(attr_, "rtept", 5) == 0) {
        double la, lo;
        if (attrValue(attr_, "lat", &la) && attrValue(attr_, "lon", &lo) && fabs(la) <= 90 && fabs(lo) <= 180) add(la, lo);
    }
}

void GpxRoute::feed(const char *data, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        char c = data[i];
        if (state_ == 0) {
            if (c == '<') {
                state_ = 1;
                tag_ = 0;
            }
        } else if (c == '>') {
            endTag();
            state_ = 0;
        } else if (tag_ < (int)sizeof(attr_) - 1) {
            attr_[tag_++] = c;
        }
    }
}
