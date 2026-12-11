// CRSF frames built the way the ELRS receiver sends them (test helpers).
#pragma once
#include <math.h>
#include <string.h>

#include "crc8.h"
#include "crsf.h"

static inline size_t build_crsf(uint8_t type, const uint8_t *payload, size_t plen, uint8_t *out)
{
    out[0] = 0xEA;
    out[1] = (uint8_t)(plen + 2);
    out[2] = type;
    memcpy(out + 3, payload, plen);
    out[3 + plen] = crc8_d5(out + 2, plen + 1);
    return plen + 4;
}
static inline void be16(uint8_t *p, int v) { p[0] = (uint8_t)((unsigned)v >> 8); p[1] = (uint8_t)v; }
static inline void be32(uint8_t *p, int32_t v)
{
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)((uint32_t)v >> (24 - 8 * i));
}
static inline size_t f_gps(uint8_t *out, double lat, double lon, float kmh, float hdg, int alt, int sats)
{
    uint8_t p[15];
    be32(p, (int32_t)lround(lat * 1e7));
    be32(p + 4, (int32_t)lround(lon * 1e7));
    be16(p + 8, (int)lroundf(kmh * 10));
    be16(p + 10, (int)lroundf(hdg * 100));
    be16(p + 12, alt + 1000);
    p[14] = (uint8_t)sats;
    return build_crsf(CRSF_TYPE_GPS, p, 15, out);
}
static inline size_t f_batt(uint8_t *out, float v, float a, uint32_t mah, int pct)
{
    uint8_t p[8];
    be16(p, (int)lroundf(v * 10));
    be16(p + 2, (int)lroundf(a * 10));
    p[4] = (uint8_t)(mah >> 16);
    p[5] = (uint8_t)(mah >> 8);
    p[6] = (uint8_t)mah;
    p[7] = (uint8_t)pct;
    return build_crsf(CRSF_TYPE_BATTERY, p, 8, out);
}
// RSSI given as positive magnitudes (105 = -105 dBm), as on the wire
static inline size_t f_link(uint8_t *out, int rssi1, int rssi2, int lq, int snr, int ant, int rf, int pwr, int drssi, int dlq)
{
    uint8_t p[10] = {(uint8_t)rssi1, (uint8_t)rssi2, (uint8_t)lq, (uint8_t)snr, (uint8_t)ant, (uint8_t)rf, (uint8_t)pwr,
                     (uint8_t)drssi, (uint8_t)dlq, 8};
    return build_crsf(CRSF_TYPE_LINK_STATS, p, 10, out);
}
static inline size_t f_att(uint8_t *out, float pitch, float roll, float yaw)
{
    uint8_t p[6];
    be16(p, (int)lroundf(pitch * 0.0174533f * 10000));
    be16(p + 2, (int)lroundf(roll * 0.0174533f * 10000));
    be16(p + 4, (int)lroundf((yaw > 180 ? yaw - 360 : yaw) * 0.0174533f * 10000));
    return build_crsf(CRSF_TYPE_ATTITUDE, p, 6, out);
}
static inline size_t f_mode(uint8_t *out, const char *m)
{
    return build_crsf(CRSF_TYPE_FLIGHT_MODE, (const uint8_t *)m, strlen(m) + 1, out);
}
static inline size_t f_baro(uint8_t *out, float alt_m, float vs)
{
    uint8_t p[4];
    be16(p, (int)lroundf(alt_m * 10) + 10000);
    be16(p + 2, (int)lroundf(vs * 100));
    return build_crsf(CRSF_TYPE_BARO_ALT, p, 4, out);
}
