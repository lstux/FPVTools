#pragma once
#include <Arduino.h>
#include "WiFiClientSecure.h"
enum followRedirects_t { HTTPC_DISABLE_FOLLOW_REDIRECTS, HTTPC_STRICT_FOLLOW_REDIRECTS, HTTPC_FORCE_FOLLOW_REDIRECTS };
class HTTPClient {
public:
    void setConnectTimeout(int32_t ms);
    void setFollowRedirects(followRedirects_t f);
    int getSize();
    String getString();
    static String errorToString(int error);
    WiFiClient *getStreamPtr();
    void setReuse(bool r);
    void setUserAgent(const char *ua);
    void setTimeout(uint16_t ms);
    bool begin(WiFiClient &c, const char *url);
    int GET();
    int writeToStream(Stream *s);
    void end();
};
