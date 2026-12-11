/*
 * Per-target GPIO selection for i2s (generic_multi_device).
 *
 * Pins must be valid for this sketch per .github/CI_README.md (DevKit GPIO
 * Reference): no strapping / flash / USB-JTAG pins, and no conflict with
 * peripherals used here (I2S only — Wire, SPI, and Touch are not initialized).
 * Sender and receiver use the same GPIO numbers (pin-to-pin wiring).
 */

#ifndef I2S_PINS_CONFIG_H
#define I2S_PINS_CONFIG_H

#if CONFIG_IDF_TARGET_ESP32
#define TEST_I2S_BCLK 4
#define TEST_I2S_WS   13
#define TEST_I2S_DATA 18
#elif CONFIG_IDF_TARGET_ESP32S2
#define TEST_I2S_BCLK 4
#define TEST_I2S_WS   5
#define TEST_I2S_DATA 19 /* not GPIO18 (LED_BUILTIN / DAC2) */
#elif CONFIG_IDF_TARGET_ESP32S3
#define TEST_I2S_BCLK 4
#define TEST_I2S_WS   5
#define TEST_I2S_DATA 21
#elif CONFIG_IDF_TARGET_ESP32C3
#define TEST_I2S_BCLK 4
#define TEST_I2S_WS   5
#define TEST_I2S_DATA 6
#elif CONFIG_IDF_TARGET_ESP32C5
#define TEST_I2S_BCLK 1
#define TEST_I2S_WS   9
#define TEST_I2S_DATA 10
#elif CONFIG_IDF_TARGET_ESP32C6
#define TEST_I2S_BCLK 6
#define TEST_I2S_WS   7
#define TEST_I2S_DATA 10
#elif CONFIG_IDF_TARGET_ESP32H2
#define TEST_I2S_BCLK 4
#define TEST_I2S_WS   5
#define TEST_I2S_DATA 10
#elif CONFIG_IDF_TARGET_ESP32P4
#define TEST_I2S_BCLK 20
#define TEST_I2S_WS   21
#define TEST_I2S_DATA 22
#elif CONFIG_IDF_TARGET_ESP32S31
#define TEST_I2S_BCLK 38 /* Default SPI pins; keep off the onboard codec's I2S pins. */
#define TEST_I2S_WS   39
#define TEST_I2S_DATA 40
#elif CONFIG_IDF_TARGET_ESP32H4
#define TEST_I2S_BCLK 15 /* Default SPI pins; this sketch does not use SPI. */
#define TEST_I2S_WS   16
#define TEST_I2S_DATA 17
#else
#error "i2s: add pins for this target in pins_config.h"
#endif

#endif /* I2S_PINS_CONFIG_H */
