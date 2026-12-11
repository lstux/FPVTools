// LilyGO T-HMI (ESP32-S3R8, 16 MB flash, 8 MB PSRAM, 2.8" ST7789 240x320 on an 8-bit parallel bus,
// XPT2046 resistive touch, micro-SD on SDMMC 1-bit). Pins from github.com/Xinyuan-LilyGO/T-HMI (examples/*/pins.h).
#pragma once

#define FW_VERSION "0.1.0"

#define PIN_PWR_EN 10   // powers the screen and the SD card: must be HIGH
#define PIN_PWR_ON 14   // keeps the board on when running from the battery (LOW = power off)
#define PIN_BAT_ADC 5   // battery voltage / 2
#define PIN_BTN_BOOT 0  // BOOT button, active LOW
#define PIN_BTN_OK 21   // side button, active HIGH (as in LilyGO's examples)
#define PIN_BL 38       // backlight, PWM

#define PIN_TOUCH_SCLK 1
#define PIN_TOUCH_MISO 4
#define PIN_TOUCH_MOSI 3
#define PIN_TOUCH_CS 2
#define PIN_TOUCH_IRQ 9 // LOW while pressed

// Raw XPT2046 readings at the screen edges in landscape (rotation 3, as in LilyGO's examples and HomePlanner):
// the screen x comes from command 0x90, the screen y from command 0xD0. Used until the touch is calibrated.
#define TOUCH_RAW90_LEFT 3754
#define TOUCH_RAW90_RIGHT 622
#define TOUCH_RAWD0_TOP 570
#define TOUCH_RAWD0_BOTTOM 3576

#define PIN_SD_CLK 12
#define PIN_SD_CMD 11
#define PIN_SD_D0 13

#define ESPNOW_CHANNEL 1
