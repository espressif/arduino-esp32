// SPDX-License-Identifier: MIT
// Adafruit Newxie Nine. Pin constants are GPIO numbers.
#ifndef Pins_Arduino_h
#define Pins_Arduino_h

#include "soc/soc_caps.h"
#include <stdint.h>

// Assigned USB OTG IDs; hardware Serial/JTAG retains Espressif's 303A:1001.
#define USB_VID          0x239A
#define USB_PID          0x8181
#define USB_MANUFACTURER "Adafruit"
#define USB_PRODUCT      "Adafruit Newxie Nine"
#define USB_SERIAL       ""

#define PIN_NEOPIXEL 42
#define NEOPIXEL_NUM 1
static const uint8_t LED_BUILTIN = SOC_GPIO_PIN_COUNT + PIN_NEOPIXEL;
#define LED_BUILTIN    LED_BUILTIN
#define RGB_BUILTIN    LED_BUILTIN
#define RGB_BRIGHTNESS 16

static const uint8_t TX = 43;
static const uint8_t RX = 44;
static const uint8_t SDA = 18;
static const uint8_t SCL = 21;
static const uint8_t SS = 41;
static const uint8_t MOSI = 33;
static const uint8_t SCK = 34;
static const int8_t MISO = -1;  // The Newxie displays are write-only.

static const uint8_t PIN_BUTTON = 0;
static const uint8_t TOUCH_IRQ = 47;
static const uint8_t TFT_DC = 15;
static const uint8_t TFT_SCK2 = 16;
static const uint8_t TFT_MOSI2 = 17;
static const uint8_t NEWXIE_COUNT = 9;
// J1-J5 use SPI; J6-J9 use the second hardware SPI peripheral.
static const uint8_t NEWXIE_CS[] = {41, 48, 13, 12, 10, 8, 6, 4, 2};
static const uint8_t NEWXIE_BL[] = {46, 45, 14, 11, 9, 7, 5, 3, 1};
static const uint8_t NEWXIE_TOUCH[] = {8, 7, 6, 5, 4, 3, 2, 1, 0};

static const uint8_t SD_CLK = 37;
static const uint8_t SD_CMD = 38;
static const uint8_t SD_D0 = 36;
static const uint8_t SD_D1 = 35;
static const uint8_t SD_D2 = 40;
static const uint8_t SD_D3 = 39;

// Defaults for SD_MMC.begin(); keep SD_* aliases for existing sketches.
#define BOARD_HAS_SDMMC
#define SDMMC_CLK SD_CLK
#define SDMMC_CMD SD_CMD
#define SDMMC_D0  SD_D0
#define SDMMC_D1  SD_D1
#define SDMMC_D2  SD_D2
#define SDMMC_D3  SD_D3

#endif
