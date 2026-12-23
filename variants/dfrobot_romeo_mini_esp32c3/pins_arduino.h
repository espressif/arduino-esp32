#ifndef Pins_Arduino_h
#define Pins_Arduino_h

#include <stdint.h>

#define USB_MANUFACTURER "DFRobot"
#define USB_PRODUCT      "Romeo mini ESP32-C3"
#define USB_SERIAL       ""  // Empty string for MAC address

// UART (shared with digital/servo ports D20/D21)
static const uint8_t TX = 21;
static const uint8_t RX = 20;

static const uint8_t SDA = 8;
static const uint8_t SCL = 9;

// Default SPI (matches ESP32-C3 / GDI usage)
static const uint8_t SS = 7;
static const uint8_t MOSI = 6;
static const uint8_t MISO = 5;
static const uint8_t SCK = 4;

// Gravity ports labeled A3/A4/A5 -> GPIO3/4/5
// Note: ESP32-C3 ADC supports GPIO0..4 only; A5/GPIO5 is digital I/O (not ADC)
static const uint8_t A3 = 3;
static const uint8_t A4 = 4;
static const uint8_t A5 = 5;

// Gravity digital ports
static const uint8_t D6 = 6;
static const uint8_t D7 = 7;
static const uint8_t D20 = 20;
static const uint8_t D21 = 21;

// Motor drivers (DRV8833-style EN/PH)
#define MOTOR_INTERFACE
#ifdef MOTOR_INTERFACE

#define M1_EN 0   // PWM
#define M1_PH 1   // direction
#define M2_EN 2   // PWM
#define M2_PH 10  // direction

#endif

// Rear GDI — DC/CS/RST from DFRobot display example; SPI bus as above
#define GDI_DISPLAY_FPC_INTERFACE
#ifdef GDI_DISPLAY_FPC_INTERFACE

#define GDI_SPI_SCLK SCK
#define GDI_SPI_MOSI MOSI
#define GDI_SPI_MISO MISO
#define GDI_DC       8
#define GDI_RES      9
#define GDI_CS       7
#define GDI_SCL      SCL
#define GDI_SDA      SDA

#endif

#endif /* Pins_Arduino_h */
