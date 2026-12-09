#ifndef Pins_Arduino_h
#define Pins_Arduino_h

#include <stdint.h>
#include "soc/soc_caps.h"

// Schematik Micro: ESP32-S3-WROOM-1-N16R8 (16MB quad flash, 8MB octal PSRAM),
// native USB-C only (no UART bridge), Li-ion charger and power switch.
#define USB_VID 0x303a
#define USB_PID 0x1001

// SK6812 MINI addressable RGB LED on GPIO13 is the built-in LED.
// digitalWrite(LED_BUILTIN, ...) switches it white/off; use rgbLedWrite(RGB_BUILTIN, r, g, b) for colors.
#define PIN_RGB_LED 13
static const uint8_t LED_BUILTIN = SOC_GPIO_PIN_COUNT + PIN_RGB_LED;
#define BUILTIN_LED    LED_BUILTIN  // backward compatibility
#define LED_BUILTIN    LED_BUILTIN  // allow testing #ifdef LED_BUILTIN
#define RGB_BUILTIN    LED_BUILTIN
#define RGB_BRIGHTNESS 64

// Blue boot/user LED on GPIO40 (through a transistor, active high).
static const uint8_t PIN_BLUE_LED = 40;

// Board status inputs
static const uint8_t PIN_USB_POWER = 47;  // HIGH when USB 5V is present (divider)
static const uint8_t PIN_CHARGING = 48;   // LOW while the battery is charging (MCP73831 STAT)

// TXD0/RXD0 are not broken out, so TX/RX are not defined; assign any pins to a UART with Serial1.begin(baud, config, rx, tx).

static const uint8_t SDA = 8;
static const uint8_t SCL = 9;

// GPIO13 is the RGB LED, so MISO is on GPIO14.
static const uint8_t SS = 10;
static const uint8_t MOSI = 11;
static const uint8_t MISO = 14;
static const uint8_t SCK = 12;

// Pin numbering: GPIO21 and GPIO38 are Arduino pins 19 and 20 (see io_pin_remap.cpp).
// Arduino pins 21 and 38 are the USB lines GPIO19 and GPIO20.
// Selecting "Pin Numbering: By GPIO number (legacy)" restores plain GPIO numbers.

// PIN_1..PIN_20 follow the header order and give the right pin in both numbering modes.
static const uint8_t PIN_1 = 1;
static const uint8_t PIN_2 = 2;
static const uint8_t PIN_3 = 3;
static const uint8_t PIN_4 = 4;
static const uint8_t PIN_5 = 5;
static const uint8_t PIN_6 = 6;
static const uint8_t PIN_7 = 7;
static const uint8_t PIN_8 = 8;
static const uint8_t PIN_9 = 9;
static const uint8_t PIN_10 = 10;
static const uint8_t PIN_11 = 11;
static const uint8_t PIN_12 = 12;
static const uint8_t PIN_13 = 13;
static const uint8_t PIN_14 = 14;
static const uint8_t PIN_15 = 15;
static const uint8_t PIN_16 = 16;
static const uint8_t PIN_17 = 17;
static const uint8_t PIN_18 = 18;
#if defined(BOARD_HAS_PIN_REMAP) && !defined(BOARD_USES_HW_GPIO_NUMBERS)
static const uint8_t PIN_19 = 19;  // GPIO21
static const uint8_t PIN_20 = 20;  // GPIO38
#else
static const uint8_t PIN_19 = 21;  // GPIO21
static const uint8_t PIN_20 = 38;  // GPIO38
#endif

// Only the pins on the headers are exposed (GPIO1..18, GPIO21, GPIO38).
// GPIO35, 36 and 37 are used by the octal PSRAM, GPIO26..32 by the flash and GPIO19/20 by USB.
static const uint8_t A0 = 1;
static const uint8_t A1 = 2;
static const uint8_t A2 = 3;
static const uint8_t A3 = 4;
static const uint8_t A4 = 5;
static const uint8_t A5 = 6;
static const uint8_t A6 = 7;
static const uint8_t A7 = 8;
static const uint8_t A8 = 9;
static const uint8_t A9 = 10;
static const uint8_t A10 = 11;
static const uint8_t A11 = 12;
static const uint8_t A12 = 13;
static const uint8_t A13 = 14;
static const uint8_t A14 = 15;
static const uint8_t A15 = 16;
static const uint8_t A16 = 17;
static const uint8_t A17 = 18;

static const uint8_t T1 = 1;
static const uint8_t T2 = 2;
static const uint8_t T3 = 3;
static const uint8_t T4 = 4;
static const uint8_t T5 = 5;
static const uint8_t T6 = 6;
static const uint8_t T7 = 7;
static const uint8_t T8 = 8;
static const uint8_t T9 = 9;
static const uint8_t T10 = 10;
static const uint8_t T11 = 11;
static const uint8_t T12 = 12;
static const uint8_t T13 = 13;
static const uint8_t T14 = 14;

#endif /* Pins_Arduino_h */
