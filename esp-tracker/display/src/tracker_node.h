// The antenna tracker built into the display firmware: the same engine, protocol and sensors as
// esp-tracker/firmware (lib/tracker_core + lib/tracker_hw), driving the servos through a PCA9685 board
// on the I2C bus or two GPIO of the T-HMI's expansion connectors.
//
// It also makes the board talk like a tracker on its USB port (JSON events, tracker commands), so the cockpit
// web app and the Python ground station can be plugged into the T-HMI as well.
//
// Command handling mirrors firmware/src/main.cpp; keep the two in step.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "app.h"
#include "proto.h"
#include "tracker.h"
#include "ui.h"

class TrackerNode {
public:
    // `uid` / `hasUid`: the display's binding (the display settings own the UID).
    void begin(uint8_t servoOut, const uint8_t uid[6], bool hasUid, bool espnowOn, uint32_t now);
    void setServoOut(uint8_t servoOut);     // ServoOut, applied at once

    void onEspNowPacket(uint32_t now) { ++counters_.espnow; (void)now; }
    void onMsp(bool crcOk) { if (crcOk) ++counters_.msp_ok; else ++counters_.msp_bad; }
    void onDropped() { ++counters_.dropped; }
    // One CRSF frame from the Backpack: feeds the tracker and sends the JSON event on USB.
    void onCrsf(const uint8_t *frame, size_t n, uint32_t now);
    void poll(uint32_t now);                // GPS, compass, servos, periodic reports

    // A tracker command line (see route_to_tracker()). Result kept for the screen's toast.
    void command(const char *line, uint32_t now);
    const char *lastResult() const { return lastResult_; }
    bool lastOk() const { return lastOk_; }

    void sendHello();                       // also after BIND / UID changes
    void announceAck(const char *what);     // JSON ack for commands the display handles (BIND, UID...)
    void setHome(double lat, double lon, float alt, uint8_t src);

    Tracker &tracker() { return trk_; }
    const Tracker &tracker() const { return trk_; }
    void fillView(TrackerView &v, uint32_t now) const;

private:
    void emit(int n);
    void saveConfig();
    void loadConfig();
    void startOutputs();
    void writeServos();
    void pollGps(uint32_t now);
    void pollCompass(uint32_t now);
    void reportSensors(uint32_t now);
    void sendStatus(uint32_t now);
    SensorReport sensorReport() const;
    bool gpsPresent(uint32_t now) const;
    void ack(const Cmd &c);
    void fail(const char *msg);

    Tracker trk_;
    Counters counters_;
    bool espnowOn_ = false;
    uint8_t servoOut_ = SERVO_AUTO;
    uint8_t active_ = SERVO_OFF;            // what is really driven: SERVO_PCA, SERVO_GPIO or SERVO_OFF
    bool pcaFound_ = false;
    bool sensorsOn_ = false;
    char out_[640];
    char lastResult_[48] = "";
    bool lastOk_ = true;
    uint32_t lastServoMs_ = 0, lastTrkMs_ = 0, lastStatMs_ = 0, lastHelloMs_ = 0, lastSensMs_ = 0;
    uint32_t lastMagSeq_ = 0, lastNorthMs_ = 0;
    bool northApplied_ = false;
    float tiltDeg_ = 0;
    bool tiltValid_ = false;
    uint32_t gpsBaud_ = 0, gpsBaudSince_ = 0, gpsLastGood_ = 0, gpsGoodSeen_ = 0;
    uint8_t gpsBaudIdx_ = 0;
};
