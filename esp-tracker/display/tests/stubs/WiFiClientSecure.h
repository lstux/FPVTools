#pragma once
#include <Arduino.h>
class WiFiClient : public Stream {
public:
    size_t write(uint8_t b) override;
    size_t write(const uint8_t *b, size_t n) override;
    int available() override;
    int read() override;
    int peek() override;
    void flush() override;
};
class WiFiClientSecure : public WiFiClient {
public:
    void setCACert(const char *ca);
    void setInsecure();
};
