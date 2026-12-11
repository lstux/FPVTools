#include "telem.h"

#include <math.h>
#include <string.h>

#include "geo.h"

int8_t Telemetry::armedFromMode(const char *m)
{
    if (!m || !*m) return -1;
    size_t n = strlen(m);
    while (n && m[n - 1] == ' ') --n;
    if (!n) return -1;
    if (m[n - 1] == '*') return 0;
    // Betaflight's disarmed states (same list as the web ground station)
    static const char *const dis[] = {"OK", "WAIT", "!ERR"};
    for (const char *d : dis) {
        size_t k = strlen(d);
        if (n != k) continue;
        bool eq = true;
        for (size_t i = 0; i < k; ++i) {
            char c = m[i];
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            if (c != d[i]) eq = false;
        }
        if (eq) return 0;
    }
    return 1;
}

void Telemetry::onEspNowPacket(uint32_t now)
{
    t_rx = now ? now : 1;
    ++packets;
    ++rxCount_;
}

void Telemetry::onCrsf(const uint8_t *buf, size_t n, uint32_t now)
{
    if (!now) now = 1;
    CrsfFrame f;
    if (!crsf_parse_frame(buf, n, &f)) return;
    ++frames;
    switch (f.type) {
    case CRSF_TYPE_GPS:
        if (crsf_decode_gps(f, &gps)) {
            t_gps = now;
            onGps(now);
        }
        break;
    case CRSF_TYPE_ATTITUDE:
        if (crsf_decode_attitude(f, &att)) t_att = now;
        break;
    case CRSF_TYPE_BATTERY:
        if (crsf_decode_battery(f, &batt)) {
            t_batt = now;
            if (th.cells_override)
                cells = th.cells_override;
            else if (!cells && batt.volts > 2.0f)
                cells = (uint8_t)ceilf(batt.volts / 4.35f); // packs are usually plugged in charged
            float cv = cellV();
            if (cv > 2.0f && (minCell == 0 || cv < minCell)) minCell = cv;
        }
        break;
    case CRSF_TYPE_LINK_STATS:
        if (crsf_decode_link_stats(f, &link)) t_link = now;
        break;
    case CRSF_TYPE_BARO_ALT: {
        CrsfBaro b;
        if (crsf_decode_baro(f, &b)) {
            baroAlt = b.alt_m;
            t_baro = now;
            if (b.has_vspeed) {
                vspeed = b.vspeed_ms;
                t_vspeed = now;
            }
        }
        break;
    }
    case CRSF_TYPE_VARIO: {
        float v;
        if (crsf_decode_vario(f, &v)) {
            vspeed = v;
            t_vspeed = now;
        }
        break;
    }
    case CRSF_TYPE_FLIGHT_MODE:
        if (crsf_decode_flight_mode(f, mode, sizeof(mode))) {
            t_mode = now;
            int8_t a = armedFromMode(mode);
            if (a == 1 && armed != 1) {
                armedSince_ = now;
                if (hasHome) homeLocked = true; // take-off point = where the drone sat before arming
            }
            if (a != 1 && armed == 1 && armedSince_) {
                flightMs += now - armedSince_;
                armedSince_ = 0;
            }
            armed = a;
        }
        break;
    default:
        break;
    }
    // altitude above home and derived vertical speed
    altFromBaro = fresh(t_baro, now);
    if (altFromBaro)
        altRel = baroAlt;
    else if (hasHome && fresh(t_gps, now))
        altRel = (float)gps.alt_m - homeAlt;
    if (!fresh(t_vspeed, now, 1500) && (f.type == CRSF_TYPE_BARO_ALT || f.type == CRSF_TYPE_GPS)) {
        if (lastAltMs_ && now - lastAltMs_ >= 200) {
            float v = (altRel - lastAltForVs_) * 1000.0f / (float)(now - lastAltMs_);
            vspeed = vspeed * 0.6f + v * 0.4f;
        }
        if (!lastAltMs_ || now - lastAltMs_ >= 200) {
            lastAltForVs_ = altRel;
            lastAltMs_ = now;
        }
    }
    if (altRel > maxAlt) maxAlt = altRel;
}

void Telemetry::onGps(uint32_t now)
{
    if (gps.sats == 0 || (gps.lat_e7 == 0 && gps.lon_e7 == 0)) return; // no fix yet
    lat = gps.lat_e7 / 1e7;
    lon = gps.lon_e7 / 1e7;
    bool good = gps.sats >= th.min_sats;
    if (!good) return;

    if (!homeLocked) {
        homeLat = lat;
        homeLon = lon;
        homeAlt = (float)gps.alt_m;
        hasHome = true;
        // armed state unknown (no flight mode frames): the first good fix is the take-off point
        if (armed == 1 || t_mode == 0) homeLocked = true;
    }
    if (hasLast) {
        double step = geo_distance_m(lastLat, lastLon, lat, lon);
        if (step >= 2.0 && step < 500.0) travelled += (float)step;
    }
    hasLast = true;
    lastLat = lat;
    lastLon = lon;
    lastAlt = (float)gps.alt_m;
    t_last = now;
    updateHomeGeometry();
    if (distHome > maxDist) maxDist = distHome;
    if (gps.groundspeed_kmh > maxSpeed) maxSpeed = gps.groundspeed_kmh;

    // breadcrumbs: every 10 m or 5 s
    double moved = trailCount ? geo_distance_m(trailLat_, trailLon_, lat, lon) : 1e9;
    if (moved >= 10.0 || (moved >= 1.0 && now - trailMs_ >= 5000)) {
        trail[trailHead].lat = lat;
        trail[trailHead].lon = lon;
        trailHead = (trailHead + 1) % TRAIL;
        if (trailCount < TRAIL) ++trailCount;
        trailLat_ = lat;
        trailLon_ = lon;
        trailMs_ = now;
    }
}

void Telemetry::updateHomeGeometry()
{
    if (!hasHome || !hasLast) return;
    distHome = (float)geo_distance_m(homeLat, homeLon, lastLat, lastLon);
    bearingFromHome = (float)geo_bearing_deg(homeLat, homeLon, lastLat, lastLon);
    bearingToHome = (float)geo_bearing_deg(lastLat, lastLon, homeLat, homeLon);
}

void Telemetry::tick(uint32_t now)
{
    if (!rateStart_) rateStart_ = now ? now : 1;
    if (now - rateStart_ >= 1000) {
        rxRate = (uint16_t)(rxCount_ * 1000 / (now - rateStart_));
        rxCount_ = 0;
        rateStart_ = now;
    }
    if (!histStart_) histStart_ = now ? now : 1;
    while (now - histStart_ >= 1000) {
        histStart_ += 1000;
        bool ok = fresh(t_link, now, 1500);
        if (histCount == HIST) {
            memmove(lqHist, lqHist + 1, HIST - 1);
            memmove(rssiHist, rssiHist + 1, HIST - 1);
            --histCount;
        }
        lqHist[histCount] = ok ? link.up_lq : 0;
        int r = link.up_rssi1_dbm;
        if (link.antenna && link.up_rssi2_dbm) r = link.up_rssi2_dbm;
        rssiHist[histCount] = ok ? (int8_t)r : (int8_t)-128;
        ++histCount;
    }
    lastTick_ = now;
}

void Telemetry::resetStats()
{
    flightMs = 0;
    if (armed == 1) armedSince_ = lastTick_ ? lastTick_ : 1;
    maxAlt = maxDist = maxSpeed = travelled = 0;
    minCell = 0;
    trailCount = trailHead = 0;
}

uint16_t Telemetry::alerts(uint32_t now) const
{
    uint16_t a = 0;
    if (!fresh(t_rx, now)) return AL_NO_LINK;
    bool tlm = fresh(t_link, now) || fresh(t_gps, now) || fresh(t_batt, now) || fresh(t_att, now);
    if (!tlm) a |= AL_TLM_LOST;
    if (fresh(t_link, now)) {
        if (link.up_lq < th.lq_low) a |= AL_LQ_LOW;
        int r = link.antenna ? link.up_rssi2_dbm : link.up_rssi1_dbm;
        if (r != 0 && r < th.rssi_low) a |= AL_RSSI_LOW;
    }
    if (fresh(t_batt, now) && cells) {
        float cv = cellV();
        if (cv > 0.5f && cv < th.cell_crit)
            a |= AL_BATT_CRIT;
        else if (cv > 0.5f && cv < th.cell_low)
            a |= AL_BATT_LOW;
    }
    if (fresh(t_gps, now) && gps.sats < th.min_sats) a |= AL_GPS_LOW;
    if (fresh(t_gps, now) && !hasHome) a |= AL_NO_HOME;
    return a;
}

const char *compass8(float deg)
{
    static const char *const n[8] = {"N", "NE", "E", "SE", "S", "SO", "O", "NO"};
    int i = (int)floorf(fmodf(deg + 22.5f + 720.0f, 360.0f) / 45.0f);
    return n[i & 7];
}
