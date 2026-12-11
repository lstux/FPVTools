// Anti-aliased bitmap fonts (4 bits per pixel), see tools/make_fonts.py.
#pragma once
#include <stdint.h>

struct FontGlyph {
    uint16_t cp;      // Unicode code point
    uint8_t w, h;     // bitmap size
    int8_t xo, yo;    // offset of the bitmap's top-left corner from the pen position on the baseline
    uint8_t adv;      // horizontal advance
    uint32_t off;     // offset of the bitmap in Font::bits (rows padded to whole bytes, high nibble first)
};

struct Font {
    const FontGlyph *glyphs; // sorted by code point
    uint16_t count;
    const uint8_t *bits;
    uint8_t ascent, descent;
};

// Glyph for a code point, or nullptr (binary search).
const FontGlyph *font_glyph(const Font &f, uint32_t cp);
// Decodes one UTF-8 character starting at *s and advances *s. Returns 0 at the end of the string.
uint32_t utf8_next(const char **s);
