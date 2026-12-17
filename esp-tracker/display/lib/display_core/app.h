// Small pieces of the display firmware that need no hardware: settings, touch calibration, console commands,
// flight log lines.
#pragma once
#include <stddef.h>
#include <stdint.h>

class Telemetry;

// ---- settings (stored as one blob in NVS) ---------------------------------------------------------------

struct TouchCal {
    // raw readings at screen x = CAL_X0 / CAL_X1 and y = CAL_Y0 / CAL_Y1
    int16_t xr0, xr1, yr0, yr1;
    uint8_t swap;   // 1: the screen's x comes from the raw Y channel
    uint8_t valid;
};
static const int CAL_X0 = 30, CAL_X1 = 290, CAL_Y0 = 30, CAL_Y1 = 210;

// Three crosses: (CAL_X0, CAL_Y0), (CAL_X1, CAL_Y0), (CAL_X0, CAL_Y1). Returns false if the readings are not
// usable (two points too close: the stylus slipped or the panel does not answer).
bool touchcal_solve(const int16_t rawX[3], const int16_t rawY[3], TouchCal *out);
// Calibration from the raw readings at the screen edges (x = 0 / w-1, y = 0 / h-1), as LilyGO's examples give them.
// `swap`: the screen x comes from the raw Y channel (command 0x90).
TouchCal touchcal_from_edges(int left, int right, int top, int bottom, bool swap, int w, int h);
// Raw reading -> screen point (clamped to w x h).
void touchcal_map(const TouchCal &c, int rawX, int rawY, int w, int h, int *x, int *y);

enum Theme : uint8_t { THEME_DARK = 0, THEME_LIGHT = 1 };

struct Settings {
    uint32_t magic;
    uint8_t has_uid;
    uint8_t uid[6];
    uint8_t theme;       // map tiles: dark or light
    uint8_t bright;      // 1..16
    uint8_t log;         // write a CSV flight log on the SD card
    uint8_t cells;       // 0 = guess
    uint8_t page;        // page shown at start-up
    uint8_t zoom;        // map zoom
    TouchCal cal;
    uint8_t servo_out;   // ServoOut: where the antenna tracker's servos are driven from
};
static const uint32_t SETTINGS_MAGIC = 0x44530002; // "DS" v2 (v1 had no servo_out: back to defaults)

// Servo outputs of the built-in antenna tracker: PCA9685 board on the I2C bus, or two GPIO of the expansion connectors.
enum ServoOut : uint8_t { SERVO_AUTO = 0, SERVO_GPIO = 1, SERVO_PCA = 2, SERVO_OFF = 3 };
const char *servo_out_name(uint8_t v); // "auto", "GPIO", "PCA9685", "off"
void settings_defaults(Settings *s);
// Fixes out-of-range values (after reading the blob); false if the blob is not ours (defaults applied).
bool settings_check(Settings *s);

// ---- console (USB serial, one command per line) ----------------------------------------------------------

enum ConsoleOp : uint8_t {
    CON_NONE, CON_HELP, CON_STAT, CON_BIND, CON_UID, CON_UNBIND, CON_THEME, CON_BRIGHT, CON_LOG,
    CON_PAGE, CON_CAL, CON_LAST, CON_HOME, CON_RESET, CON_CELLS, CON_REBOOT, CON_SERVO,
    CON_WIFI, CON_WIFI_SHOW, CON_WIFI_CLEAR, CON_PREP, CON_GOTO, CON_TILES, CON_TILES_SHOW, CON_TILES_CLEAR,
    CON_UPDATE, CON_UPDATE_INSTALL, CON_ERROR
};
struct ConsoleCmd {
    ConsoleOp op;
    int value;            // THEME (0/1), BRIGHT, LOG (0/1), PAGE, CELLS, SERVO (ServoOut)
    uint8_t uid[6];       // BIND, UID
    const char *error;    // CON_ERROR: message
    char ssid[33];        // WIFI <ssid> <password>  (quotes around an SSID with spaces)
    char pass[65];
    double lat, lon;      // GOTO
    char url[160];        // TILES <server or template>: as typed (checked), written to /tiles.url
};
// The USB port speaks two languages: the antenna tracker protocol (JSON events out, commands of
// esp-tracker/firmware in: PING, STATUS, HOME <lat lon alt|DRONE|CLEAR|GPS>, MODE, AIM, SET, SAVE, FACTORY,
// CAL MAG ...), so the cockpit web app and the Python ground station work with this board, and the
// display's own commands (THEME, BRIGHT, LOG, PAGE, CAL, HOME alone, SERVO...). BIND / UID / HELP / REBOOT
// are the display's (it keeps the UID). Returns true for a line meant for the tracker.
bool route_to_tracker(const char *line);

// Parses one line (modified in place). The bind phrase is used to derive the UID and then forgotten.
ConsoleCmd console_parse(char *line);
// The line as it may be echoed: "BIND ***" instead of the phrase.
void console_echo(const char *line, char *out, size_t n);
extern const char CONSOLE_HELP[];

// ---- flight log (CSV) -------------------------------------------------------------------------------------

extern const char FLIGHTLOG_HEADER[];
// One line (with '\n') describing the current state; returns its length.
int flightlog_line(char *out, size_t n, const Telemetry &t, uint32_t now);
// "/fpvlog/0007.csv": first free number, using `exists` to test names.
void flightlog_name(char *out, size_t n, bool (*exists)(void *ctx, const char *path), void *ctx);

// ---- formatting --------------------------------------------------------------------------------------------

void fmt_duration(char *out, size_t n, uint32_t ms);           // "4:07" or "1:02:03"
void fmt_dist(char *out, size_t n, char *unit, size_t un, float m);  // "850" "m" / "1.25" "km"
void fmt_coord(char *out, size_t n, double lat, double lon);   // "47.27123 N  2.21456 O"
