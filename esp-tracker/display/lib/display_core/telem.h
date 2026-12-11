// What the screen knows about the drone: latest telemetry, home point, flight statistics, alerts.
// Fed with CRSF frames (as forwarded by the ELRS Backpack) and the current time; no hardware access.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "crsf.h"

// Bits of Telemetry::alerts()
enum Alert : uint16_t {
    AL_NO_LINK = 1 << 0,    // no ESP-NOW packet for a while (Backpack off, out of range, wrong UID)
    AL_TLM_LOST = 1 << 1,   // ESP-NOW alive but no telemetry from the drone (receiver link lost)
    AL_LQ_LOW = 1 << 2,
    AL_RSSI_LOW = 1 << 3,
    AL_BATT_LOW = 1 << 4,
    AL_BATT_CRIT = 1 << 5,
    AL_GPS_LOW = 1 << 6,    // fewer satellites than needed for a reliable position
    AL_NO_HOME = 1 << 7,
};

struct Thresholds {
    uint8_t lq_low = 50;          // %
    int8_t rssi_low = -100;       // dBm
    float cell_low = 3.50f;       // V per cell
    float cell_crit = 3.30f;
    uint8_t min_sats = 6;
    uint8_t cells_override = 0;   // 0 = guess from the first voltage
};

struct TrailPoint {
    double lat, lon;
};

class Telemetry {
public:
    static const int TRAIL = 600;  // breadcrumb trail kept for the map

    // ---- input
    void onCrsf(const uint8_t *frame, size_t n, uint32_t now);
    void onEspNowPacket(uint32_t now);  // any packet from the Backpack (link alive)
    void tick(uint32_t now);            // once per loop: timers, rates, stats
    void resetStats();                  // flight timer, maxima, trail (keeps home and last position)
    void resetHome() { hasHome = false; homeLocked = false; }

    Thresholds th;

    // ---- latest values (valid when the matching t_* is non-zero and recent, see fresh())
    CrsfGps gps = {};
    double lat = 0, lon = 0;
    uint32_t t_gps = 0;
    CrsfAttitude att = {};
    uint32_t t_att = 0;
    CrsfBattery batt = {};
    uint32_t t_batt = 0;
    uint8_t cells = 0;
    CrsfLinkStats link = {};
    uint32_t t_link = 0;
    float baroAlt = 0;
    uint32_t t_baro = 0;
    float vspeed = 0;            // m/s, from the vario or baro frames, else derived from the altitude
    uint32_t t_vspeed = 0;
    char mode[16] = {0};
    uint32_t t_mode = 0;
    int8_t armed = -1;           // -1 unknown, 0 disarmed, 1 armed (guessed from the flight mode string)

    // ---- derived
    bool hasHome = false, homeLocked = false;
    double homeLat = 0, homeLon = 0;
    float homeAlt = 0;           // GPS altitude (MSL) at home
    float distHome = 0;          // m, ground distance home -> drone
    float bearingFromHome = 0;   // degrees, home -> drone (where to look from the pilot's place)
    float bearingToHome = 0;     // degrees, drone -> home
    float altRel = 0;            // m above home: baro when available, else GPS
    bool altFromBaro = false;
    uint32_t flightMs = 0;       // armed time since the last reset
    float maxAlt = 0, maxDist = 0, maxSpeed = 0, travelled = 0;
    float minCell = 0;
    float cellV() const { return cells ? batt.volts / cells : 0; }
    uint32_t flightTime(uint32_t now) const { return flightMs + (armed == 1 && armedSince_ ? now - armedSince_ : 0); }

    // last good position, for finding a lost drone (survives the link loss)
    bool hasLast = false;
    double lastLat = 0, lastLon = 0;
    float lastAlt = 0;
    uint32_t t_last = 0;

    TrailPoint trail[TRAIL];
    int trailCount = 0, trailHead = 0;   // ring buffer: oldest at (trailHead - trailCount)
    const TrailPoint &trailAt(int i) const { return trail[(trailHead - trailCount + i + TRAIL) % TRAIL]; }

    // link
    uint32_t t_rx = 0;           // last ESP-NOW packet
    uint32_t packets = 0, frames = 0;
    uint16_t rxRate = 0;         // packets per second
    // one sample per second, newest last
    static const int HIST = 60;
    uint8_t lqHist[HIST] = {0};
    int8_t rssiHist[HIST] = {0};
    int histCount = 0;

    bool fresh(uint32_t t, uint32_t now, uint32_t maxAge = 3000) const { return t && now - t <= maxAge; }
    bool gpsOk(uint32_t now) const { return fresh(t_gps, now) && gps.sats >= th.min_sats; }
    uint16_t alerts(uint32_t now) const;

    static int8_t armedFromMode(const char *mode);

private:
    uint32_t armedSince_ = 0, lastTick_ = 0, rxCount_ = 0, rateStart_ = 0, histStart_ = 0;
    double trailLat_ = 0, trailLon_ = 0;
    uint32_t trailMs_ = 0;
    float lastAltForVs_ = 0;
    uint32_t lastAltMs_ = 0;
    void onGps(uint32_t now);
    void updateHomeGeometry();
};

// Compass point for a bearing: "N", "NE"... (8 points)
const char *compass8(float deg);
