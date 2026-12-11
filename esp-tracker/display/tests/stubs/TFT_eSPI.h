#pragma once
#include <stdint.h>
#define TFT_BLACK 0x0000
#define TFT_RED 0xF800
class TFT_eSPI {
public:
    void begin();
    void setRotation(uint8_t r);
    void setSwapBytes(bool s);
    void fillScreen(uint16_t c);
    void setTextColor(uint16_t fg, uint16_t bg);
    int16_t drawString(const char *s, int32_t x, int32_t y, uint8_t font);
    void pushImage(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t *data);
};
