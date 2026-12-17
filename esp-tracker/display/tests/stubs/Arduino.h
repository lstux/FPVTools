// Extra Arduino-ESP32 declarations used by the display firmware, on top of the tracker's stubs.
#pragma once
#include_next <Arduino.h>
#include <stdlib.h>
void delayMicroseconds(uint32_t us);
uint32_t analogReadMilliVolts(uint8_t pin);
struct HWSerialDisplayExtras {};
#define MSBFIRST 1
#define SPI_MODE0 0
double ledcSetup(uint8_t channel, double freq, uint8_t bits);
void ledcAttachPin(uint8_t pin, uint8_t channel);
void ledcWrite(uint8_t channel, uint32_t duty);
void ledcDetachPin(uint8_t pin);
class Stream {
public:
    virtual ~Stream() {}
    virtual size_t write(uint8_t b) = 0;
    virtual size_t write(const uint8_t *b, size_t n) = 0;
    virtual int available() = 0;
    virtual int read() = 0;
    virtual int peek() = 0;
    virtual void flush() = 0;
};
class String {
public:
    const char *c_str() const;
    unsigned length() const;
};
