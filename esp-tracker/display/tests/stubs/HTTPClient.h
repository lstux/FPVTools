#pragma once
#include <Arduino.h>
#include "WiFiClientSecure.h"
class HTTPClient {
public:
    void setReuse(bool r);
    void setUserAgent(const char *ua);
    void setTimeout(uint16_t ms);
    bool begin(WiFiClientSecure &c, const char *url);
    int GET();
    int writeToStream(Stream *s);
    void end();
};
