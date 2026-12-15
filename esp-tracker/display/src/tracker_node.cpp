#include "tracker_node.h"

#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>
#include <string.h>

#include <initializer_list>

#include "board.h"
#include "compass.h"
#include "crsf.h"
#include "nmea.h"
#include "sensors.h"

static Preferences trkPrefs;
static Sensors sensors;
static MagCalibrator magCal;
static AngleFilter headingFilter;
static NmeaParser nmea;
static AutoHome autoHome;
static HardwareSerial gpsSerial(1);
static const uint32_t GPS_BAUDS[] = {9600, 38400, 57600, 115200, 19200, 4800};
static int sdaPin = PIN_SDA, sclPin = PIN_SCL;

// ---- PCA9685 (16-channel PWM over I2C) -----------------------------------------------------------------

namespace pca {
const uint8_t ADDR = PCA9685_ADDR;
const uint8_t MODE1 = 0x00, MODE2 = 0x01, LED0_ON_L = 0x06, PRESCALE = 0xFE;

bool write8(uint8_t reg, uint8_t v)
{
    Wire.beginTransmission(ADDR);
    Wire.write(reg);
    Wire.write(v);
    return Wire.endTransmission() == 0;
}

bool present()
{
    Wire.beginTransmission(ADDR);
    return Wire.endTransmission() == 0;
}

// 50 Hz: prescale = round(25 MHz / (4096 * 50)) - 1 = 121 (internal oscillator, a few % off: fine for servos)
bool begin()
{
    if (!write8(MODE1, 0x10)) return false; // sleep (needed to change the prescaler)
    write8(PRESCALE, 121);
    write8(MODE2, 0x04);                     // totem-pole outputs
    write8(MODE1, 0x20);                     // wake, register auto-increment
    delay(1);
    return true;
}

void pulseUs(uint8_t ch, uint16_t us)
{
    uint32_t off = (uint32_t)us * 4096u / 20000u; // 20 ms period
    if (off > 4095) off = 4095;
    Wire.beginTransmission(ADDR);
    Wire.write((uint8_t)(LED0_ON_L + 4 * ch));
    Wire.write(0);
    Wire.write(0);
    Wire.write((uint8_t)(off & 0xFF));
    Wire.write((uint8_t)(off >> 8));
    Wire.endTransmission();
}

void allOff()
{
    for (uint8_t ch : {PCA9685_CH_PAN, PCA9685_CH_TILT}) {
        Wire.beginTransmission(ADDR);
        Wire.write((uint8_t)(LED0_ON_L + 4 * ch));
        Wire.write(0);
        Wire.write(0);
        Wire.write(0);
        Wire.write(0x10); // full off
        Wire.endTransmission();
    }
}
} // namespace pca

// ---- GPIO servos (LEDC, 50 Hz) ----------------------------------------------------------------------------

static const uint8_t LEDC_PAN = 2, LEDC_TILT = 3; // channel 0 is the backlight; 2 and 3 share one timer
static const uint8_t LEDC_BITS = 14;
static bool gpioAttached = false;

static void gpioAttach()
{
    if (gpioAttached) return;
    ledcSetup(LEDC_PAN, 50, LEDC_BITS);
    ledcSetup(LEDC_TILT, 50, LEDC_BITS);
    ledcAttachPin(PIN_SERVO_PAN, LEDC_PAN);
    ledcAttachPin(PIN_SERVO_TILT, LEDC_TILT);
    gpioAttached = true;
}

static void gpioDetach()
{
    if (!gpioAttached) return;
    ledcDetachPin(PIN_SERVO_PAN);
    ledcDetachPin(PIN_SERVO_TILT);
    pinMode(PIN_SERVO_PAN, INPUT);
    pinMode(PIN_SERVO_TILT, INPUT);
    gpioAttached = false;
}

static void gpioPulse(uint8_t ch, uint16_t us)
{
    ledcWrite(ch, (uint32_t)us * ((1u << LEDC_BITS) - 1) / 20000u);
}

// ---- setup ------------------------------------------------------------------------------------------------

void TrackerNode::loadConfig()
{
    trkPrefs.begin("esptrk", false); // same storage as the tracker firmware
    if (trkPrefs.getBytesLength("cfg") == sizeof(TrackerConfig)) {
        TrackerConfig tmp;
        trkPrefs.getBytes("cfg", &tmp, sizeof(tmp));
        if (tmp.magic == CFG_MAGIC) trk_.cfg = tmp;
    }
    trkPrefs.end();
}

void TrackerNode::saveConfig()
{
    trkPrefs.begin("esptrk", false);
    trkPrefs.putBytes("cfg", &trk_.cfg, sizeof(TrackerConfig));
    trkPrefs.end();
}

void TrackerNode::begin(uint8_t servoOut, const uint8_t uid[6], bool hasUid, bool espnowOn, uint32_t now)
{
    trk_.begin();
    loadConfig();
    memcpy(trk_.cfg.uid, uid, 6); // the display owns the binding
    trk_.cfg.has_uid = hasUid ? 1 : 0;
    trk_.recompute();
    espnowOn_ = espnowOn;

    // I2C on the expansion connector. Which of the two wires is SDA depends on how the Grove cable is made:
    // if nothing answers, try the other way round.
    sensorsOn_ = sensors.begin(sdaPin, sclPin);
    pcaFound_ = pca::present();
    if (!sensorsOn_ && !pcaFound_) {
        Wire.end();
        sdaPin = PIN_SCL;
        sclPin = PIN_SDA;
        sensorsOn_ = sensors.begin(sdaPin, sclPin);
        pcaFound_ = pca::present();
        if (!sensorsOn_ && !pcaFound_) { // back to the documented wiring
            Wire.end();
            sdaPin = PIN_SDA;
            sclPin = PIN_SCL;
            Wire.begin(sdaPin, sclPin);
        }
    }

    gpsBaud_ = trk_.cfg.gps_baud ? trk_.cfg.gps_baud : GPS_BAUDS[0];
    gpsSerial.begin(gpsBaud_, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);
    gpsBaudSince_ = now;
    if (trk_.cfg.home_src == HOME_SRC_GPS) autoHome.reset(); // re-measured at every start, maybe a new field

    servoOut_ = servoOut;
    startOutputs();
    sendStatus(now);
}

void TrackerNode::startOutputs()
{
    uint8_t want = servoOut_;
    if (want == SERVO_AUTO) want = pcaFound_ ? SERVO_PCA : SERVO_GPIO;
    if (want == SERVO_PCA && !(pcaFound_ || pca::present())) want = SERVO_OFF; // asked for, not answering
    if (active_ == SERVO_PCA && want != SERVO_PCA) pca::allOff();
    if (want != SERVO_GPIO) gpioDetach();
    if (want == SERVO_PCA) {
        pcaFound_ = pca::begin();
        if (!pcaFound_) want = SERVO_OFF;
    }
    if (want == SERVO_GPIO) gpioAttach();
    active_ = want;
    writeServos();
}

void TrackerNode::setServoOut(uint8_t servoOut)
{
    servoOut_ = servoOut;
    startOutputs();
}

void TrackerNode::writeServos()
{
    if (active_ == SERVO_PCA) {
        pca::pulseUs(PCA9685_CH_PAN, trk_.panUs());
        pca::pulseUs(PCA9685_CH_TILT, trk_.tiltUs());
    } else if (active_ == SERVO_GPIO) {
        gpioPulse(LEDC_PAN, trk_.panUs());
        gpioPulse(LEDC_TILT, trk_.tiltUs());
    }
}

// ---- output -------------------------------------------------------------------------------------------------

void TrackerNode::emit(int n)
{
    if (n <= 0) return;
    Serial.write(reinterpret_cast<const uint8_t *>(out_), (size_t)n);
    Serial.write('\n');
}

void TrackerNode::sendHello()
{
    emit(json_hello(out_, sizeof(out_), FW_VERSION, "ESP32-S3 (T-HMI)", trk_.cfg, espnowOn_));
}

void TrackerNode::announceAck(const char *what) { emit(json_ack(out_, sizeof(out_), what)); }

void TrackerNode::ack(const Cmd &c)
{
    emit(json_ack(out_, sizeof(out_), cmd_name(c.type)));
    snprintf(lastResult_, sizeof(lastResult_), "%s : ok", cmd_name(c.type));
    lastOk_ = true;
}

void TrackerNode::fail(const char *msg)
{
    emit(json_error(out_, sizeof(out_), msg));
    snprintf(lastResult_, sizeof(lastResult_), "%s", msg);
    lastOk_ = false;
}

bool TrackerNode::gpsPresent(uint32_t now) const { return gpsGoodSeen_ > 0 && now - gpsLastGood_ < 5000; }

SensorReport TrackerNode::sensorReport() const
{
    SensorReport r;
    memset(&r, 0, sizeof(r));
    r.imu = sensors.imuName();
    r.mag = sensors.magName();
    r.baro = sensors.baroName();
    r.has_heading = sensors.hasMag() && headingFilter.ready();
    if (r.has_heading) {
        r.heading_true = headingFilter.value();
        float m = r.heading_true - trk_.cfg.declination;
        r.heading_mag = m < 0 ? m + 360 : (m >= 360 ? m - 360 : m);
    }
    r.has_tilt = tiltValid_;
    r.tilt_deg = tiltDeg_;
    r.cal = magCal.active() ? 2 : (trk_.cfg.magcal.valid ? 1 : 0);
    r.cal_cov = magCal.coverage();
    r.has_press = sensors.pressValid();
    r.press_pa = sensors.pressPa();
    r.temp_c = sensors.tempC();
    r.north_applied = northApplied_;
    return r;
}

void TrackerNode::reportSensors(uint32_t now)
{
    if (sensorsOn_) emit(json_sensors(out_, sizeof(out_), now, sensorReport()));
    if (gpsPresent(now))
        emit(json_tracker_gps(out_, sizeof(out_), now, nmea.fix(), gpsBaud_, autoHome, nmea.good, nmea.bad));
}

void TrackerNode::sendStatus(uint32_t now)
{
    sendHello();
    emit(json_config(out_, sizeof(out_), trk_.cfg));
    emit(json_tracker(out_, sizeof(out_), now, trk_));
    emit(json_stats(out_, sizeof(out_), now, counters_));
    reportSensors(now);
}

void TrackerNode::setHome(double lat, double lon, float alt, uint8_t src)
{
    trk_.setHome(lat, lon, alt, src);
}

// ---- input ---------------------------------------------------------------------------------------------------

void TrackerNode::onCrsf(const uint8_t *data, size_t n, uint32_t now)
{
    CrsfFrame f;
    if (!crsf_parse_frame(data, n, &f)) {
        ++counters_.crsf_bad;
        return;
    }
    ++counters_.crsf_ok;
    switch (f.type) {
    case CRSF_TYPE_GPS: {
        CrsfGps g;
        if (crsf_decode_gps(f, &g)) {
            trk_.onGps(g, now);
            emit(json_gps(out_, sizeof(out_), now, g));
        }
        break;
    }
    case CRSF_TYPE_BATTERY: {
        CrsfBattery b;
        if (crsf_decode_battery(f, &b)) emit(json_battery(out_, sizeof(out_), now, b));
        break;
    }
    case CRSF_TYPE_LINK_STATS: {
        CrsfLinkStats l;
        if (crsf_decode_link_stats(f, &l)) emit(json_link(out_, sizeof(out_), now, l));
        break;
    }
    case CRSF_TYPE_ATTITUDE: {
        CrsfAttitude a;
        if (crsf_decode_attitude(f, &a)) emit(json_attitude(out_, sizeof(out_), now, a));
        break;
    }
    case CRSF_TYPE_VARIO: {
        float vs;
        if (crsf_decode_vario(f, &vs)) emit(json_vario(out_, sizeof(out_), now, vs));
        break;
    }
    case CRSF_TYPE_BARO_ALT: {
        CrsfBaro b;
        if (crsf_decode_baro(f, &b)) {
            trk_.onDroneBaro(b.alt_m, now);
            emit(json_baro(out_, sizeof(out_), now, b));
        }
        break;
    }
    case CRSF_TYPE_FLIGHT_MODE: {
        char mode[24];
        if (crsf_decode_flight_mode(f, mode, sizeof(mode))) emit(json_flight_mode(out_, sizeof(out_), now, mode));
        break;
    }
    default:
        ++counters_.crsf_other;
        break;
    }
}

void TrackerNode::pollGps(uint32_t now)
{
    const uint32_t before = nmea.good;
    const TrackerConfig &c = trk_.cfg;
    bool autoWanted = c.auto_home && (c.home_src == HOME_SRC_NONE || c.home_src == HOME_SRC_GPS || !c.home_valid);
    for (int i = 0; i < 256 && gpsSerial.available() > 0; ++i) {
        if (!nmea.feed((char)gpsSerial.read())) continue;
        if (autoWanted && autoHome.feed(nmea.fix(), now, c.min_sats)) {
            trk_.setHome(autoHome.lat(), autoHome.lon(), autoHome.alt(), HOME_SRC_GPS);
            announceAck("HOME GPS (auto)");
        }
    }
    if (nmea.good != before) {
        gpsLastGood_ = now;
        gpsGoodSeen_ = nmea.good;
    }
    if (c.gps_baud == 0 && now - gpsLastGood_ > 3000 && now - gpsBaudSince_ > 3000) {
        gpsBaudIdx_ = (uint8_t)((gpsBaudIdx_ + 1) % (sizeof(GPS_BAUDS) / sizeof(GPS_BAUDS[0])));
        gpsBaud_ = GPS_BAUDS[gpsBaudIdx_];
        gpsSerial.end();
        gpsSerial.begin(gpsBaud_, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);
        gpsBaudSince_ = now;
    }
}

void TrackerNode::pollCompass(uint32_t now)
{
    if (!sensorsOn_) return;
    sensors.poll(now);
    if (sensors.hasAccel() && sensors.accelValid()) {
        compass_heading(Vec3{0, 1, 0}, &sensors.accel(), &tiltDeg_);
        tiltValid_ = true;
    }
    if (!sensors.hasMag() || sensors.magSeq() == lastMagSeq_) return;
    lastMagSeq_ = sensors.magSeq();
    const Vec3 raw = sensors.mag();
    if (magCal.active()) magCal.add(raw);
    const Vec3 m = magcal_apply(trk_.cfg.magcal, raw);
    const Vec3 *acc = sensors.hasAccel() && sensors.accelValid() ? &sensors.accel() : nullptr;
    float h = compass_heading(m, acc, nullptr);
    if (h < 0) return;
    h += trk_.cfg.declination;
    if (h < 0) h += 360;
    if (h >= 360) h -= 360;
    headingFilter.update(h, 0.1f);
    northApplied_ = trk_.cfg.auto_north && trk_.cfg.magcal.valid && !magCal.active();
    if (northApplied_ && now - lastNorthMs_ >= 1000) {
        lastNorthMs_ = now;
        float off = headingFilter.value() + trk_.cfg.compass_mount;
        while (off < 0) off += 360;
        while (off >= 360) off -= 360;
        float diff = off - trk_.cfg.offset_deg;
        if (diff > 180) diff -= 360;
        if (diff < -180) diff += 360;
        if (diff > 0.5f || diff < -0.5f) {
            trk_.cfg.offset_deg = off;
            trk_.recompute();
        }
    }
}

void TrackerNode::poll(uint32_t now)
{
    pollGps(now);
    pollCompass(now);
    if (now - lastServoMs_ >= 20) {
        lastServoMs_ = now;
        trk_.update(now);
        writeServos();
    }
    if (now - lastTrkMs_ >= 500) {
        lastTrkMs_ = now;
        emit(json_tracker(out_, sizeof(out_), now, trk_));
    }
    if (now - lastStatMs_ >= 2000) {
        lastStatMs_ = now;
        emit(json_stats(out_, sizeof(out_), now, counters_));
    }
    if (now - lastSensMs_ >= 1000) {
        lastSensMs_ = now;
        reportSensors(now);
    }
    if (now - lastHelloMs_ >= 10000) {
        lastHelloMs_ = now;
        sendHello();
    }
}

void TrackerNode::command(const char *line, uint32_t now)
{
    Cmd c;
    if (!cmd_parse(line, &c)) {
        fail(c.err);
        return;
    }
    switch (c.type) {
    case CMD_NONE: return;
    case CMD_HELP: emit(json_help(out_, sizeof(out_))); return;
    case CMD_PING: ack(c); return;
    case CMD_STATUS: sendStatus(now); return;
    case CMD_BIND:
    case CMD_UID: fail("BIND / UID: handled by the display"); return; // routed elsewhere, never here
    case CMD_HOME_SET:
        trk_.setHome(c.v[0], c.v[1], (float)c.v[2]);
        ack(c);
        return;
    case CMD_HOME_DRONE:
        if (trk_.setHomeFromDrone(now)) ack(c);
        else fail("pas de GPS drone utilisable (sats >= min_sats et fix récent)");
        return;
    case CMD_HOME_CLEAR:
        trk_.clearHome();
        autoHome.reset();
        ack(c);
        return;
    case CMD_HOME_GPS:
        if (!gpsPresent(now)) {
            fail("pas de GPS sur le tracker (câblage, PIN_GPS_RX)");
            return;
        }
        trk_.cfg.home_src = HOME_SRC_GPS;
        trk_.cfg.auto_home = 1;
        autoHome.reset();
        ack(c);
        return;
    case CMD_CAL_START:
        if (!sensors.hasMag()) {
            fail("pas de boussole");
            return;
        }
        magCal.start();
        ack(c);
        return;
    case CMD_CAL_STOP: {
        if (!magCal.active()) {
            fail("pas de calibration en cours");
            return;
        }
        const char *why = "";
        MagCalibration mc;
        if (magCal.finish(&mc, &why)) {
            trk_.cfg.magcal = mc;
            headingFilter.reset();
            ack(c);
        } else {
            fail(why);
        }
        return;
    }
    case CMD_CAL_CLEAR:
        magcal_identity(&trk_.cfg.magcal);
        headingFilter.reset();
        northApplied_ = false;
        ack(c);
        return;
    case CMD_MODE_AUTO: trk_.setAuto(); ack(c); return;
    case CMD_MODE_MANUAL: trk_.setManual(trk_.pan(), trk_.tilt()); ack(c); return;
    case CMD_AIM: trk_.setManual((float)c.v[0], (float)c.v[1]); ack(c); return;
    case CMD_SET: {
        TrackerConfig backup = trk_.cfg;
        char err[48];
        if (!cfg_set(&trk_.cfg, c.text, c.v[0], err)) {
            fail(err);
            return;
        }
        if (trk_.cfg.pan_min_us >= trk_.cfg.pan_max_us || trk_.cfg.tilt_min_us >= trk_.cfg.tilt_max_us) {
            trk_.cfg = backup;
            fail("min_us must be lower than max_us");
            return;
        }
        trk_.recompute();
        ack(c);
        return;
    }
    case CMD_SAVE: saveConfig(); ack(c); return;
    case CMD_FACTORY:
        trkPrefs.begin("esptrk", false);
        trkPrefs.clear();
        trkPrefs.end();
        ack(c);
        Serial.flush();
        delay(100);
        ESP.restart();
        return;
    case CMD_REBOOT:
        ack(c);
        Serial.flush();
        delay(100);
        ESP.restart();
        return;
    default: return;
    }
}

void TrackerNode::fillView(TrackerView &v, uint32_t now) const
{
    v.manual = trk_.mode() == Tracker::MANUAL;
    v.tracking = trk_.tracking(now);
    v.home = trk_.cfg.home_valid;
    v.homeSrc = home_src_name(trk_.cfg.home_src);
    v.geo = trk_.geoValid();
    v.az = (float)trk_.azimuth();
    v.el = (float)trk_.elevation();
    v.dist = (float)trk_.groundDistance();
    v.pan = trk_.pan();
    v.tilt = trk_.tilt();
    v.panUs = trk_.panUs();
    v.tiltUs = trk_.tiltUs();
    v.flipped = trk_.flipped();
    v.servoOut = servoOut_;
    v.output = active_ == SERVO_PCA ? "PCA9685" : active_ == SERVO_GPIO ? "GPIO " PIN_SERVO_TEXT : "aucune";
    v.offset = trk_.cfg.offset_deg;
    v.mag = sensors.magName();
    v.heading = sensors.hasMag() && headingFilter.ready();
    v.headingDeg = v.heading ? headingFilter.value() : 0;
    v.cal = magCal.active() ? 2 : (trk_.cfg.magcal.valid ? 1 : 0);
    v.calCov = magCal.coverage();
    v.northAuto = northApplied_;
    v.tgps = gpsPresent(now);
    v.tsats = nmea.fix().sats;
}
