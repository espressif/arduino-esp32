#ifndef Pins_Arduino_h
#define Pins_Arduino_h

#include <stdint.h>
#include "soc/soc_caps.h"

#define USB_VID          0x303A
#define USB_PID          0x8430
#define USB_MANUFACTURER "Unexpected Maker"
#define USB_PRODUCT      "FeatherS31[D]"
#define USB_SERIAL       ""

static const uint8_t TX = 58;
static const uint8_t RX = 59;

// I2C - also shared with the onboard MAX17048G fuel gauge
static const uint8_t SDA = 7;
static const uint8_t SCL = 6;

#define WIRE1_PIN_DEFINED 1  // See Wire.cpp at bool TwoWire::initPins(int sdaPin, int sclPin)
static const uint8_t SDA1 = 16;
static const uint8_t SCL1 = 15;

static const uint8_t SS = 8;
static const uint8_t MOSI = 4;
static const uint8_t MISO = 5;
static const uint8_t SDO = 4;
static const uint8_t SDI = 5;
static const uint8_t SCK = 2;

static const uint8_t A1 = 43;
static const uint8_t A4 = 46;
static const uint8_t A5 = 47;
static const uint8_t A6 = 48;
static const uint8_t A7 = 49;

static const uint8_t T0 = 6;
static const uint8_t T1 = 7;
static const uint8_t T2 = 8;
static const uint8_t T3 = 9;
static const uint8_t T13 = 19;

static const uint8_t DAC1 = 4;
static const uint8_t DAC2 = 5;

static const uint8_t VBUS_SENSE = 0;
static const uint8_t AMB_LIGHT = 43;
static const uint8_t USB_SWITCH = 40;
static const uint8_t ANT_SELECT = 50;  // HIGH = u.FL, LOW = onboard antenna

// MAX17048G battery fuel gauge (on SDA/SCL)
static const uint8_t FUEL_GAUGE_INT = 1;

// User LED
#define LED_BUILTIN 13
#define BUILTIN_LED LED_BUILTIN  // backward compatibility

static const uint8_t RGB_DATA = 45;
// RGB_BUILTIN and RGB_BRIGHTNESS can be used in new Arduino API rgbLedWrite()
#define RGB_BUILTIN    (RGB_DATA + SOC_GPIO_PIN_COUNT)
#define RGB_BRIGHTNESS 64

static const uint8_t RGB_PWR = 44;
static const uint8_t LDO2 = 44;
static const uint8_t LED = 13;

#endif /* Pins_Arduino_h */
