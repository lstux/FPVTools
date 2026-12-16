#pragma once
class WiFiClient {};
class WiFiClientSecure : public WiFiClient {
public:
    void setInsecure();
};
