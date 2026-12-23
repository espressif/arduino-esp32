#ifndef Pins_Arduino_h
#define Pins_Arduino_h

#include <stdint.h>

#define USB_MANUFACTURER "DFRobot"
#define USB_PRODUCT      "ESP32-S3 AI CAM"
#define USB_SERIAL       ""  // Empty string for MAC address

static const uint8_t TX = 43;
static const uint8_t RX = 44;

// Camera SCCB / LTR-308 ALS share this I2C bus
static const uint8_t SDA = 8;
static const uint8_t SCL = 9;

// SD card SPI
static const uint8_t SS = 10;
static const uint8_t MOSI = 11;
static const uint8_t MISO = 13;
static const uint8_t SCK = 12;

static const uint8_t LED_BUILTIN = 3;
#define BUILTIN_LED LED_BUILTIN  // backward compatibility
#define LED_BUILTIN LED_BUILTIN  // allow testing #ifdef LED_BUILTIN

static const uint8_t IR_LED = 47;

// PDM microphone
static const uint8_t MIC_CLK = 38;
static const uint8_t MIC_DATA = 39;

// MAX98357 I2S amplifier
static const uint8_t I2S_BCLK = 45;
static const uint8_t I2S_WS = 46;
static const uint8_t I2S_DOUT = 42;

#define SD_CS SS

// Camera (GC2145) — esp_camera pin names
#define PWDN_GPIO_NUM  -1
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM  5
#define SIOD_GPIO_NUM  SDA
#define SIOC_GPIO_NUM  SCL
#define Y9_GPIO_NUM    4
#define Y8_GPIO_NUM    6
#define Y7_GPIO_NUM    7
#define Y6_GPIO_NUM    14
#define Y5_GPIO_NUM    17
#define Y4_GPIO_NUM    21
#define Y3_GPIO_NUM    18
#define Y2_GPIO_NUM    16
#define VSYNC_GPIO_NUM 1
#define HREF_GPIO_NUM  2
#define PCLK_GPIO_NUM  15

#define CAM_DVP_INTERFACE
#ifdef CAM_DVP_INTERFACE

#define CAM_XMCLK XCLK_GPIO_NUM
#define CAM_PCLK  PCLK_GPIO_NUM
#define CAM_VSYNC VSYNC_GPIO_NUM
#define CAM_HREF  HREF_GPIO_NUM
#define CAM_SDA   SIOD_GPIO_NUM
#define CAM_SCL   SIOC_GPIO_NUM
#define CAM_D2    Y2_GPIO_NUM
#define CAM_D3    Y3_GPIO_NUM
#define CAM_D4    Y4_GPIO_NUM
#define CAM_D5    Y5_GPIO_NUM
#define CAM_D6    Y6_GPIO_NUM
#define CAM_D7    Y7_GPIO_NUM
#define CAM_D8    Y8_GPIO_NUM
#define CAM_D9    Y9_GPIO_NUM

#endif /* CAM_DVP_INTERFACE */

#endif /* Pins_Arduino_h */
