#pragma once
#include <Arduino.h>
class UpdateClass {
public:
    bool begin(size_t size);
    bool setMD5(const char *md5);
    void onProgress(void (*fn)(size_t done, size_t total));
    size_t writeStream(Stream &s);
    bool end(bool evenIfRemaining = false);
    void abort();
    uint8_t getError();
};
extern UpdateClass Update;
