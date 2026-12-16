#include "tileprep.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "tilemap.h"

int map_visible_tiles(int z, double wx, double wy, int sx, int sy, int x, int y, int w, int h, TileXY *out, int max)
{
    double ox = wx - (sx - x), oy = wy - (sy - y); // world pixel of the rectangle's top-left corner
    long wx0 = (long)floor(ox), wy0 = (long)floor(oy);
    long tx0 = (long)floor(wx0 / (double)TILE_PX), ty0 = (long)floor(wy0 / (double)TILE_PX);
    long tx1 = (long)floor((wx0 + w - 1) / (double)TILE_PX), ty1 = (long)floor((wy0 + h - 1) / (double)TILE_PX);
    long lim = 1L << z;
    double cx = wx / TILE_PX, cy = wy / TILE_PX; // centre, in tiles
    int n = 0;
    double d[64];
    for (long ty = ty0; ty <= ty1; ++ty) {
        for (long tx = tx0; tx <= tx1; ++tx) {
            if (tx < 0 || ty < 0 || tx >= lim || ty >= lim || n >= max || n >= 64) continue;
            double dd = (tx + 0.5 - cx) * (tx + 0.5 - cx) + (ty + 0.5 - cy) * (ty + 0.5 - cy);
            int i = n++;
            while (i > 0 && d[i - 1] > dd) { // insertion: nearest first
                d[i] = d[i - 1];
                out[i] = out[i - 1];
                --i;
            }
            d[i] = dd;
            out[i].z = (int8_t)z;
            out[i].x = (int32_t)tx;
            out[i].y = (int32_t)ty;
        }
    }
    return n;
}

bool tile_template(const char *line, char *out, size_t n)
{
    while (*line == ' ' || *line == '\t') ++line;
    size_t l = strcspn(line, "\r\n");
    while (l > 0 && (line[l - 1] == ' ' || line[l - 1] == '\t')) --l;
    if (l == 0 || (strncmp(line, "http://", 7) != 0 && strncmp(line, "https://", 8) != 0)) return false;
    bool tmpl = false;
    for (size_t i = 0; i + 2 < l; ++i) tmpl = tmpl || strncmp(line + i, "{z}", 3) == 0;
    while (!tmpl && l > 0 && line[l - 1] == '/') --l;
    int w = snprintf(out, n, "%.*s%s", (int)l, line, tmpl ? "" : "/styles/bikecopilot-{theme}/{z}/{x}/{y}.png");
    return w > 0 && (size_t)w < n;
}

bool tile_themed(const char *tmpl) { return strstr(tmpl, "{theme}") != nullptr; }

bool tile_forbidden(const char *tmpl)
{
    const char *h = strstr(tmpl, "://");
    if (!h) return true;
    h += 3;
    size_t hl = strcspn(h, "/:?");
    static const char *const NO[] = {"openstreetmap.org", "openstreetmap.fr", "openstreetmap.de", "osm.org"};
    for (const char *d : NO) {
        size_t dl = strlen(d);
        if (hl >= dl && strncmp(h + hl - dl, d, dl) == 0 && (hl == dl || h[hl - dl - 1] == '.')) return true;
    }
    return false;
}

bool tile_url(char *out, size_t n, const char *tmpl, const TileXY &t, bool light)
{
    size_t o = 0;
    for (const char *p = tmpl; *p;) {
        char num[16];
        const char *rep = nullptr;
        if (strncmp(p, "{z}", 3) == 0) snprintf(num, sizeof(num), "%d", t.z), rep = num, p += 3;
        else if (strncmp(p, "{x}", 3) == 0) snprintf(num, sizeof(num), "%ld", (long)t.x), rep = num, p += 3;
        else if (strncmp(p, "{y}", 3) == 0) snprintf(num, sizeof(num), "%ld", (long)t.y), rep = num, p += 3;
        else if (strncmp(p, "{theme}", 7) == 0) rep = light ? "light" : "dark", p += 7;
        if (rep) {
            size_t rl = strlen(rep);
            if (o + rl >= n) return false;
            memcpy(out + o, rep, rl);
            o += rl;
        } else {
            if (o + 1 >= n) return false;
            out[o++] = *p++;
        }
    }
    out[o] = 0;
    return true;
}

bool TilePrep::recentlyFailed(const TileXY &t, uint32_t now) const
{
    for (int i = 0; i < nFail_; ++i)
        if (tile_eq(fail_[i].t, t) && (int32_t)(fail_[i].until - now) > 0) return true;
    return false;
}

void TilePrep::want(const TileXY *t, int n, uint32_t now)
{
    (void)now;
    nWant_ = 0;
    for (int i = 0; i < n && nWant_ < WANT; ++i) {
        if (busy_ && tile_eq(t[i], current_)) continue;
        bool dup = false;
        for (int j = 0; j < nWant_; ++j) dup = dup || tile_eq(want_[j], t[i]);
        if (!dup) want_[nWant_++] = t[i];
    }
}

bool TilePrep::next(TileXY *t, uint32_t now)
{
    if (stopped_ || busy_) return false;
    for (int i = 0; i < nWant_; ++i) {
        if (recentlyFailed(want_[i], now)) continue;
        *t = current_ = want_[i];
        busy_ = true;
        memmove(want_ + i, want_ + i + 1, sizeof(TileXY) * (size_t)(nWant_ - i - 1));
        --nWant_;
        return true;
    }
    return false;
}

void TilePrep::done(const TileXY &t, bool ok, uint32_t now)
{
    busy_ = false;
    if (ok) {
        ++fetched;
        return;
    }
    ++failed;
    // retry this one in 30 s at the earliest; the oldest entry makes room
    int slot = -1;
    for (int i = 0; i < nFail_; ++i)
        if (tile_eq(fail_[i].t, t) || (int32_t)(fail_[i].until - now) <= 0) slot = i;
    if (slot < 0) {
        if (nFail_ < FAILED) slot = nFail_++;
        else {
            memmove(fail_, fail_ + 1, sizeof(Fail) * (FAILED - 1));
            slot = FAILED - 1;
        }
    }
    fail_[slot].t = t;
    fail_[slot].until = now + 30000;
}

void TilePrep::stop(const char *why)
{
    stopped_ = true;
    busy_ = false;
    snprintf(why_, sizeof(why_), "%s", why);
}

void TilePrep::reset()
{
    stopped_ = busy_ = false;
    why_[0] = 0;
    nWant_ = nFail_ = 0;
}
