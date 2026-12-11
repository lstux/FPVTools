#include "canvas.h"

#include <math.h>
#include <string.h>

uint16_t blend565(uint16_t fg, uint16_t bg, uint8_t a)
{
    if (a >= 255) return fg;
    if (a == 0) return bg;
    // 5 bit alpha on the red/blue and green channels spread over a 32-bit word (classic trick)
    uint32_t al = ((uint32_t)a + 4) >> 3;
    uint32_t f = (fg | ((uint32_t)fg << 16)) & 0x07E0F81F;
    uint32_t b = (bg | ((uint32_t)bg << 16)) & 0x07E0F81F;
    uint32_t r = ((((f - b) * al) >> 5) + b) & 0x07E0F81F;
    return (uint16_t)(r | (r >> 16));
}

Canvas::Canvas(uint16_t *px, int w, int h) : px_(px), w_(w), h_(h) { resetClip(); }

void Canvas::setClip(int x, int y, int w, int h)
{
    cx0_ = x < 0 ? 0 : x;
    cy0_ = y < 0 ? 0 : y;
    cx1_ = x + w > w_ ? w_ : x + w;
    cy1_ = y + h > h_ ? h_ : y + h;
    if (cx1_ < cx0_) cx1_ = cx0_;
    if (cy1_ < cy0_) cy1_ = cy0_;
}

void Canvas::fill(uint16_t c) { fillRect(0, 0, w_, h_, c); }

void Canvas::fillRect(int x, int y, int w, int h, uint16_t c)
{
    int x0 = x < cx0_ ? cx0_ : x, y0 = y < cy0_ ? cy0_ : y;
    int x1 = x + w > cx1_ ? cx1_ : x + w, y1 = y + h > cy1_ ? cy1_ : y + h;
    for (int j = y0; j < y1; ++j) {
        uint16_t *p = px_ + j * w_;
        for (int i = x0; i < x1; ++i) p[i] = c;
    }
}

void Canvas::blendRect(int x, int y, int w, int h, uint16_t c, uint8_t a)
{
    int x0 = x < cx0_ ? cx0_ : x, y0 = y < cy0_ ? cy0_ : y;
    int x1 = x + w > cx1_ ? cx1_ : x + w, y1 = y + h > cy1_ ? cy1_ : y + h;
    for (int j = y0; j < y1; ++j) {
        uint16_t *p = px_ + j * w_;
        for (int i = x0; i < x1; ++i) p[i] = blend565(c, p[i], a);
    }
}

void Canvas::rect(int x, int y, int w, int h, uint16_t c)
{
    hline(x, y, w, c);
    hline(x, y + h - 1, w, c);
    vline(x, y, h, c);
    vline(x + w - 1, y, h, c);
}

void Canvas::blendPixel(int x, int y, uint16_t c, uint8_t a)
{
    if (x < cx0_ || x >= cx1_ || y < cy0_ || y >= cy1_ || a == 0) return;
    uint16_t &p = px_[y * w_ + x];
    p = blend565(c, p, a);
}

// ---- polygons ------------------------------------------------------------------------------------

namespace {
const int SUB = 4;          // sub-scanlines per pixel row
const int MAX_W = 480;      // widest buffer supported
const int MAX_EDGES = 400;
struct Edge {
    float x0, y0, x1, y1, dxdy;
    int8_t dir;
};
Edge edges[MAX_EDGES];
float cov[MAX_W + 2];
struct Hit {
    float x;
    int8_t dir;
};
Hit hits[MAX_EDGES];

void addCoverage(float xa, float xb, int lo, int hi)
{
    // Adds (1/SUB) * overlap of [xa, xb) with each pixel [i, i+1), for pixels lo..hi-1.
    if (xa < lo) xa = (float)lo;
    if (xb > hi) xb = (float)hi;
    if (xb <= xa) return;
    const float k = 1.0f / SUB;
    int ia = (int)floorf(xa), ib = (int)floorf(xb);
    if (ia == ib) {
        cov[ia] += (xb - xa) * k;
        return;
    }
    cov[ia] += ((float)(ia + 1) - xa) * k;
    for (int i = ia + 1; i < ib; ++i) cov[i] += k;
    if (ib < hi) cov[ib] += (xb - (float)ib) * k;
}
} // namespace

void Canvas::fillPath(const float *xy, const int *counts, int contours, uint16_t c, uint8_t a)
{
    if (w_ > MAX_W || a == 0) return;
    int ne = 0;
    float ymin = 1e9f, ymax = -1e9f, xmin = 1e9f, xmax = -1e9f;
    const float *p = xy;
    for (int k = 0; k < contours; ++k) {
        int n = counts[k];
        for (int i = 0; i < n && ne < MAX_EDGES; ++i) {
            float x0 = p[2 * i], y0 = p[2 * i + 1];
            float x1 = p[2 * ((i + 1) % n)], y1 = p[2 * ((i + 1) % n) + 1];
            if (x0 < xmin) xmin = x0;
            if (x0 > xmax) xmax = x0;
            if (y0 < ymin) ymin = y0;
            if (y0 > ymax) ymax = y0;
            if (y0 == y1) continue;
            Edge &e = edges[ne++];
            if (y0 < y1) {
                e.x0 = x0; e.y0 = y0; e.x1 = x1; e.y1 = y1; e.dir = 1;
            } else {
                e.x0 = x1; e.y0 = y1; e.x1 = x0; e.y1 = y0; e.dir = -1;
            }
            e.dxdy = (e.x1 - e.x0) / (e.y1 - e.y0);
        }
        p += 2 * n;
    }
    if (!ne) return;
    int ry0 = (int)floorf(ymin), ry1 = (int)ceilf(ymax);
    if (ry0 < cy0_) ry0 = cy0_;
    if (ry1 > cy1_) ry1 = cy1_;
    int lo = (int)floorf(xmin), hi = (int)ceilf(xmax) + 1;
    if (lo < cx0_) lo = cx0_;
    if (hi > cx1_) hi = cx1_;
    if (lo >= hi) return;

    for (int y = ry0; y < ry1; ++y) {
        for (int i = lo; i <= hi; ++i) cov[i] = 0;
        bool any = false;
        for (int s = 0; s < SUB; ++s) {
            float sy = (float)y + ((float)s + 0.5f) / SUB;
            int nh = 0;
            for (int i = 0; i < ne; ++i) {
                const Edge &e = edges[i];
                if (sy < e.y0 || sy >= e.y1) continue;
                hits[nh].x = e.x0 + (sy - e.y0) * e.dxdy;
                hits[nh].dir = e.dir;
                ++nh;
            }
            if (nh < 2) continue;
            for (int i = 1; i < nh; ++i) { // insertion sort, a handful of hits
                Hit h = hits[i];
                int j = i - 1;
                while (j >= 0 && hits[j].x > h.x) {
                    hits[j + 1] = hits[j];
                    --j;
                }
                hits[j + 1] = h;
            }
            int wind = 0;
            for (int i = 0; i < nh - 1; ++i) {
                wind += hits[i].dir;
                if (wind != 0) {
                    addCoverage(hits[i].x, hits[i + 1].x, lo, hi);
                    any = true;
                }
            }
        }
        if (!any) continue;
        uint16_t *row = px_ + y * w_;
        for (int i = lo; i < hi; ++i) {
            float cv = cov[i];
            if (cv <= 0.002f) continue;
            if (cv > 1.0f) cv = 1.0f;
            uint8_t al = (uint8_t)(cv * a + 0.5f);
            row[i] = blend565(c, row[i], al);
        }
    }
}

void Canvas::line(float x0, float y0, float x1, float y1, float width, uint16_t c, uint8_t a)
{
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-3f) {
        fillCircle(x0, y0, width * 0.5f, c, a);
        return;
    }
    float nx = -dy / len * width * 0.5f, ny = dx / len * width * 0.5f;
    float q[8] = {x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny};
    fillPoly(q, 4, c, a);
}

void Canvas::polyline(const float *xy, int n, float width, uint16_t c, uint8_t a)
{
    for (int i = 0; i + 1 < n; ++i) line(xy[2 * i], xy[2 * i + 1], xy[2 * i + 2], xy[2 * i + 3], width, c, a);
}

static int circleSegments(float r)
{
    int n = (int)(r * 1.2f) + 12;
    return n > 96 ? 96 : n;
}

void Canvas::fillCircle(float cx, float cy, float r, uint16_t c, uint8_t a)
{
    float pts[2 * 96];
    int n = circleSegments(r);
    for (int i = 0; i < n; ++i) {
        float t = (float)i * 6.2831853f / n;
        pts[2 * i] = cx + r * cosf(t);
        pts[2 * i + 1] = cy + r * sinf(t);
    }
    fillPoly(pts, n, c, a);
}

void Canvas::ring(float cx, float cy, float r, float width, uint16_t c, uint8_t a)
{
    arc(cx, cy, r, width, 0, 360, c, a);
}

void Canvas::arc(float cx, float cy, float r, float width, float a0, float a1, uint16_t c, uint8_t a)
{
    float ro = r + width * 0.5f, ri = r - width * 0.5f;
    if (ri < 0) ri = 0;
    float span = a1 - a0;
    bool full = span >= 359.9f;
    int n = (int)(circleSegments(ro) * (full ? 1.0f : span / 360.0f)) + 2;
    if (n > 96) n = 96;
    float pts[4 * 98];
    int counts[2];
    if (full) {
        for (int i = 0; i < n; ++i) {
            float t = (float)i * 6.2831853f / n;
            pts[2 * i] = cx + ro * cosf(t);
            pts[2 * i + 1] = cy + ro * sinf(t);
            pts[2 * (n + i)] = cx + ri * cosf(-t);
            pts[2 * (n + i) + 1] = cy + ri * sinf(-t);
        }
        counts[0] = n;
        counts[1] = n;
        fillPath(pts, counts, 2, c, a);
        return;
    }
    for (int i = 0; i < n; ++i) {
        float t = (a0 + span * i / (n - 1)) * 0.0174532925f;
        pts[2 * i] = cx + ro * sinf(t);
        pts[2 * i + 1] = cy - ro * cosf(t);
        pts[2 * (2 * n - 1 - i)] = cx + ri * sinf(t);
        pts[2 * (2 * n - 1 - i) + 1] = cy - ri * cosf(t);
    }
    fillPoly(pts, 2 * n, c, a);
}

void Canvas::fillRoundRect(int x, int y, int w, int h, float r, uint16_t c, uint8_t a)
{
    if (r < 0.5f) {
        if (a == 255)
            fillRect(x, y, w, h, c);
        else
            blendRect(x, y, w, h, c, a);
        return;
    }
    if (r > w / 2.0f) r = w / 2.0f;
    if (r > h / 2.0f) r = h / 2.0f;
    const int q = 6;
    float pts[2 * 4 * (q + 1)];
    int k = 0;
    float cxs[4] = {x + w - r, x + w - r, x + r, x + r};
    float cys[4] = {y + r, y + h - r, y + h - r, y + r};
    for (int corner = 0; corner < 4; ++corner) {
        for (int i = 0; i <= q; ++i) {
            float t = (corner * 90.0f + 90.0f * i / q) * 0.0174532925f; // 0 = up, clockwise
            pts[k++] = cxs[corner] + r * sinf(t);
            pts[k++] = cys[corner] - r * cosf(t);
        }
    }
    fillPoly(pts, k / 2, c, a);
}

void Canvas::roundRect(int x, int y, int w, int h, float r, float width, uint16_t c)
{
    const int q = 6;
    float pts[4 * 4 * (q + 1)];
    int counts[2] = {4 * (q + 1), 4 * (q + 1)};
    for (int pass = 0; pass < 2; ++pass) {
        float in = pass == 0 ? 0 : width;
        float rr = r - in;
        if (rr < 0) rr = 0;
        float X = x + in, Y = y + in, W = w - 2 * in, H = h - 2 * in;
        float cxs[4] = {X + W - rr, X + W - rr, X + rr, X + rr};
        float cys[4] = {Y + rr, Y + H - rr, Y + H - rr, Y + rr};
        float *o = pts + pass * 2 * 4 * (q + 1);
        int k = 0;
        for (int corner = 0; corner < 4; ++corner) {
            for (int i = 0; i <= q; ++i) {
                float t = (corner * 90.0f + 90.0f * i / q) * 0.0174532925f;
                o[k++] = cxs[corner] + rr * sinf(t);
                o[k++] = cys[corner] - rr * cosf(t);
            }
        }
        if (pass == 1) { // reverse the inner contour: it is a hole
            int n = k / 2;
            for (int i = 0; i < n / 2; ++i) {
                float tx = o[2 * i], ty = o[2 * i + 1];
                o[2 * i] = o[2 * (n - 1 - i)];
                o[2 * i + 1] = o[2 * (n - 1 - i) + 1];
                o[2 * (n - 1 - i)] = tx;
                o[2 * (n - 1 - i) + 1] = ty;
            }
        }
    }
    fillPath(pts, counts, 2, c);
}

// ---- text ------------------------------------------------------------------------------------------

uint32_t utf8_next(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = *p;
    if (!c) return 0;
    int n = 0;
    if (c < 0x80) {
        n = 1;
    } else if ((c & 0xE0) == 0xC0 && p[1]) {
        c = ((c & 0x1F) << 6) | (p[1] & 0x3F);
        n = 2;
    } else if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
        c = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        n = 3;
    } else if ((c & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
        c = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        n = 4;
    } else {
        c = '?';
        n = 1;
    }
    *s += n;
    return c;
}

const FontGlyph *font_glyph(const Font &f, uint32_t cp)
{
    int lo = 0, hi = f.count - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (f.glyphs[m].cp == cp) return &f.glyphs[m];
        if (f.glyphs[m].cp < cp)
            lo = m + 1;
        else
            hi = m - 1;
    }
    return nullptr;
}

int Canvas::textWidth(const Font &f, const char *s)
{
    int w = 0;
    uint32_t cp;
    while ((cp = utf8_next(&s)) != 0) {
        const FontGlyph *g = font_glyph(f, cp);
        if (!g) g = font_glyph(f, '?');
        if (g) w += g->adv;
    }
    return w;
}

void Canvas::glyphs(const Font &f, int x, int y, const char *s, uint16_t c)
{
    uint32_t cp;
    while ((cp = utf8_next(&s)) != 0) {
        const FontGlyph *g = font_glyph(f, cp);
        if (!g) g = font_glyph(f, '?');
        if (!g) continue;
        const uint8_t *b = f.bits + g->off;
        int stride = (g->w + 1) / 2;
        for (int j = 0; j < g->h; ++j) {
            int py = y + g->yo + j;
            if (py < cy0_ || py >= cy1_) continue;
            for (int i = 0; i < g->w; ++i) {
                uint8_t v = b[j * stride + i / 2];
                v = (i & 1) ? (v & 15) : (v >> 4);
                if (v) blendPixel(x + g->xo + i, py, c, (uint8_t)(v * 17));
            }
        }
        x += g->adv;
    }
}

int Canvas::text(const Font &f, int x, int y, const char *s, uint16_t c, Align al)
{
    int w = textWidth(f, s);
    if (al == AL_CENTER) x -= w / 2;
    if (al == AL_RIGHT) x -= w;
    glyphs(f, x, y, s, c);
    return w;
}

int Canvas::textOutlined(const Font &f, int x, int y, const char *s, uint16_t c, uint16_t outline, Align al)
{
    int w = textWidth(f, s);
    if (al == AL_CENTER) x -= w / 2;
    if (al == AL_RIGHT) x -= w;
    static const int8_t d[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, 1}, {-1, 1}, {1, -1}};
    for (int k = 0; k < 8; ++k) glyphs(f, x + d[k][0], y + d[k][1], s, outline);
    glyphs(f, x, y, s, c);
    return w;
}
