#pragma once
#include <stdint.h>
#define HSPI 2
#define FSPI 1
struct SPISettings {
    SPISettings(uint32_t clock, uint8_t order, uint8_t mode);
};
class SPIClass {
public:
    explicit SPIClass(int bus = 0);
    void begin(int8_t sck, int8_t miso, int8_t mosi, int8_t ss);
    void beginTransaction(SPISettings s);
    void endTransaction();
    uint8_t transfer(uint8_t v);
    uint16_t transfer16(uint16_t v);
};
extern SPIClass SPI;
