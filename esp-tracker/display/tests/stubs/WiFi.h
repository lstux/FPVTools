#pragma once
#include <stdint.h>
typedef enum { WIFI_OFF = 0, WIFI_STA = 1, WIFI_AP = 2, WIFI_AP_STA = 3 } wifi_mode_t_stub;
typedef enum { WL_IDLE_STATUS = 0, WL_CONNECTED = 3, WL_DISCONNECTED = 6 } wl_status_t;
struct WiFiStub {
    bool mode(wifi_mode_t_stub m);
    bool begin(const char *ssid, const char *pass, int32_t channel);
    bool begin(const char *ssid, const char *pass);
    bool disconnect(bool wifioff = false);
    wl_status_t status();
};
extern WiFiStub WiFi;
