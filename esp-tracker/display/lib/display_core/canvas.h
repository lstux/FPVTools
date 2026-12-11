// Software renderer on an RGB565 frame buffer: anti-aliased polygons, lines, circles and text.
//
// Everything the screen shows is drawn here, into a plain uint16_t buffer that the firmware then pushes to the
// display in one go. The same code runs on a PC (tests, screenshots in tests/shots), so what the PC renders is
// what the T-HMI shows. Pixels are native RGB565 values (byte order fixed when pushed to the screen).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "font.h"

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
// Mix two colours, a = 0 (all `bg`) .. 255 (all `fg`).
uint16_t blend565(uint16_t fg, uint16_t bg, uint8_t a);

enum Align : uint8_t { AL_LEFT, AL_CENTER, AL_RIGHT };

class Canvas {
public:
    Canvas(uint16_t *px, int w, int h);

    uint16_t *pixels() { return px_; }
    int width() const { return w_; }
    int height() const { return h_; }

    // Drawing is limited to this rectangle (always inside the buffer).
    void setClip(int x, int y, int w, int h);
    void resetClip() { setClip(0, 0, w_, h_); }

    void fill(uint16_t c);
    void fillRect(int x, int y, int w, int h, uint16_t c);
    // Translucent rectangle: a = 0..255.
    void blendRect(int x, int y, int w, int h, uint16_t c, uint8_t a);
    void hline(int x, int y, int w, uint16_t c) { fillRect(x, y, w, 1, c); }
    void vline(int x, int y, int h, uint16_t c) { fillRect(x, y, 1, h, c); }
    void rect(int x, int y, int w, int h, uint16_t c);
    void fillRoundRect(int x, int y, int w, int h, float r, uint16_t c, uint8_t a = 255);
    void roundRect(int x, int y, int w, int h, float r, float width, uint16_t c);

    // Anti-aliased filled polygon(s). `xy` holds the points of all contours one after the other
    // (x0,y0,x1,y1,...), `counts` the number of points of each contour. Non-zero winding rule, so a hole is
    // a contour drawn in the opposite direction. Pixel centres are at +0.5.
    void fillPath(const float *xy, const int *counts, int contours, uint16_t c, uint8_t a = 255);
    void fillPoly(const float *xy, int n, uint16_t c, uint8_t a = 255) { fillPath(xy, &n, 1, c, a); }
    void line(float x0, float y0, float x1, float y1, float width, uint16_t c, uint8_t a = 255);
    void polyline(const float *xy, int n, float width, uint16_t c, uint8_t a = 255);
    void fillCircle(float cx, float cy, float r, uint16_t c, uint8_t a = 255);
    void ring(float cx, float cy, float r, float width, uint16_t c, uint8_t a = 255);
    // Arc of a ring, angles in degrees, 0 = up, clockwise.
    void arc(float cx, float cy, float r, float width, float a0, float a1, uint16_t c, uint8_t a = 255);

    // Text. (x, y) is the pen position on the baseline; returns the width drawn.
    int text(const Font &f, int x, int y, const char *s, uint16_t c, Align al = AL_LEFT);
    // Same with a dark outline (1 px), for text drawn over the map or the horizon.
    int textOutlined(const Font &f, int x, int y, const char *s, uint16_t c, uint16_t outline, Align al = AL_LEFT);
    static int textWidth(const Font &f, const char *s);

    void blendPixel(int x, int y, uint16_t c, uint8_t a);

private:
    uint16_t *px_;
    int w_, h_;
    int cx0_, cy0_, cx1_, cy1_; // clip, exclusive on the right/bottom
    void glyphs(const Font &f, int x, int y, const char *s, uint16_t c);
};
