/*
 * Per-target GPIO selection for adc_pwm.
 *
 * Pins must be valid for this sketch per .github/CI_README.md (DevKit GPIO
 * Reference): no strapping / flash / USB-JTAG / input-only pins, and no
 * conflict with peripherals used here (ADC, LEDC, SigmaDelta only —
 * Wire, SPI, and Touch are not initialized).
 */

#ifndef ADC_PWM_PINS_CONFIG_H
#define ADC_PWM_PINS_CONFIG_H

#include <Arduino.h>

#if CONFIG_IDF_TARGET_ESP32
#define ADC_PIN        A4 /* GPIO32, ADC1 — see CI_README Peripheral API constraints */
#define ADC_PIN2       A5 /* GPIO33, ADC1. Second oneshot pin for the continuous-refusal test. */
#define LEDC_PIN       16 /* not T0 (GPIO4); see CI_README LEDC + Touch note */
#define SIGMADELTA_PIN 13
#elif CONFIG_IDF_TARGET_ESP32S2
#define ADC_PIN        A0
#define ADC_PIN2       A15 /* GPIO16, same ADC unit, always safe */
#define LEDC_PIN       4
#define SIGMADELTA_PIN 5
#elif CONFIG_IDF_TARGET_ESP32S3
#define ADC_PIN        A0
#define ADC_PIN2       A14 /* GPIO15, same ADC unit, always safe */
#define LEDC_PIN       4
#define SIGMADELTA_PIN 5
#elif CONFIG_IDF_TARGET_ESP32C3
#define ADC_PIN        A0
#define ADC_PIN2       A1 /* GPIO1, same ADC unit, always safe */
#define LEDC_PIN       3
#define SIGMADELTA_PIN 10
#elif CONFIG_IDF_TARGET_ESP32C5
#define ADC_PIN        A0
#define ADC_PIN2       A4 /* GPIO5, same ADC unit. Not LEDC (GPIO4) or a strapping pin. */
#define LEDC_PIN       4
#define SIGMADELTA_PIN 9
#elif CONFIG_IDF_TARGET_ESP32C6
#define ADC_PIN        A0
#define ADC_PIN2       A1 /* GPIO1, same ADC unit, always safe */
#define LEDC_PIN       2
#define SIGMADELTA_PIN 3
#elif CONFIG_IDF_TARGET_ESP32H2
#define ADC_PIN        A0
#define ADC_PIN2       A1 /* GPIO2, same ADC unit. Strapping pin; used only as ADC after boot. */
#define LEDC_PIN       4
#define SIGMADELTA_PIN 5
#elif CONFIG_IDF_TARGET_ESP32P4
#define ADC_PIN        A4 /* GPIO20; A0→16 is SDIO */
#define ADC_PIN2       A5 /* GPIO21, same ADC unit, always safe */
#define LEDC_PIN       6
#define SIGMADELTA_PIN 7
#elif CONFIG_IDF_TARGET_ESP32S31
#define ADC_PIN        A0 /* GPIO42, ADC1 */
#define ADC_PIN2       A1 /* GPIO43, ADC1. ADC2 would not share the oneshot unit. */
#define LEDC_PIN       38 /* Default SPI pins; this sketch does not use SPI. */
#define SIGMADELTA_PIN 39
#elif CONFIG_IDF_TARGET_ESP32H4
#define ADC_PIN        A0 /* GPIO28, ADC1 */
#define ADC_PIN2       A1 /* GPIO29, ADC1 */
#define LEDC_PIN       15 /* Default SPI pins; this sketch does not use SPI. */
#define SIGMADELTA_PIN 16
#else
#error "adc_pwm: add pins for this target in pins_config.h"
#endif

#endif /* ADC_PWM_PINS_CONFIG_H */
