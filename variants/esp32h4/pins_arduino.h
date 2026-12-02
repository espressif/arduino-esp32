#ifndef Pins_Arduino_h
#define Pins_Arduino_h

#include <stdint.h>
#include "soc/soc_caps.h"

#define USB_VID 0x303a
#define USB_PID 0x1001

// The boot button is the dedicated STRAP_MODE_0 pin, not a GPIO. The core
// publishes it as BOOT_PIN (IO 40). digitalRead() of that number returns
// GPIO_STRAP_REG bit 3 (1 released, 0 pressed).

static const uint8_t TX = 24;
static const uint8_t RX = 23;

static const uint8_t SDA = 0;
static const uint8_t SCL = 1;

static const uint8_t SS = 39;
static const uint8_t MOSI = 17;
static const uint8_t MISO = 15;
static const uint8_t SCK = 16;

static const uint8_t A0 = 28;
static const uint8_t A1 = 29;
static const uint8_t A2 = 30;
static const uint8_t A3 = 31;
static const uint8_t A4 = 32;

static const uint8_t T0 = 0;
static const uint8_t T1 = 1;
static const uint8_t T2 = 2;
static const uint8_t T3 = 3;
static const uint8_t T4 = 29;
static const uint8_t T5 = 30;
static const uint8_t T6 = 31;
static const uint8_t T7 = 32;
static const uint8_t T8 = 33;
static const uint8_t T9 = 34;
static const uint8_t T10 = 35;
static const uint8_t T11 = 36;
static const uint8_t T12 = 37;
static const uint8_t T13 = 38;
static const uint8_t T14 = 39;

#endif /* Pins_Arduino_h */
