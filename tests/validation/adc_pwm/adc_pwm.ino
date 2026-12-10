/*
 * ADC / PWM Validation Test
 *
 * Single-device Unity tests for ADC, LEDC (PWM), and SigmaDelta.
 */

#include <Arduino.h>
#include <unity.h>
#include "pins_config.h"

#if SOC_ADC_SUPPORTED
#include "esp_adc/adc_continuous.h"
#include "esp32-hal-periman.h"
#endif

#define LEDC_FREQ 5000
#define LEDC_RES  8

void setUp(void) {}

void tearDown(void) {
#if SOC_LEDC_SUPPORTED
  ledcDetach(LEDC_PIN);
#endif
#if SOC_ADC_SUPPORTED
  analogContinuousStop();
  analogContinuousDeinit();
#endif
}

// ==================== ADC Tests ====================
#if SOC_ADC_SUPPORTED

#if CONFIG_IDF_TARGET_ESP32S31
void test_adc_comparator(void) {
  // S31 returns a 17-bit comparator vector, not a configurable raw sample.
  TEST_ASSERT_LESS_OR_EQUAL_UINT32((1UL << SOC_ADC_DIGI_MAX_BITWIDTH) - 1, analogReadComparator(ADC_PIN));
}
#else
void test_adc_read_basic(void) {
  uint16_t val = analogRead(ADC_PIN);
  TEST_ASSERT_LESS_OR_EQUAL(4095, val);
}

void test_adc_resolution(void) {
  analogReadResolution(10);
  uint16_t val10 = analogRead(ADC_PIN);
  TEST_ASSERT_LESS_OR_EQUAL(1023, val10);

  analogReadResolution(12);
  uint16_t val12 = analogRead(ADC_PIN);
  TEST_ASSERT_LESS_OR_EQUAL(4095, val12);
}
#endif

void test_adc_millivolts_invalid_pin(void) {
  TEST_ASSERT_EQUAL_INT32(0, analogReadMilliVolts(UINT8_MAX));
}

void test_adc_millivolts(void) {
#if CONFIG_IDF_TARGET_ESP32S31
  // S31 is 0 dB only: calibrated range is about -2000 mV to +2000 mV, not 0-3300 mV.
  int32_t mv = analogReadMilliVolts(ADC_PIN);
  TEST_ASSERT_GREATER_OR_EQUAL_INT32(-2000, mv);
  TEST_ASSERT_LESS_OR_EQUAL_INT32(2000, mv);
#else
  analogReadResolution(12);
  uint32_t mv = analogReadMilliVolts(ADC_PIN);
  TEST_ASSERT_LESS_OR_EQUAL(3300, mv);
#endif
}

#if SOC_ADC_ATTEN_NUM > 1
void test_adc_attenuation(void) {
  analogReadResolution(12);

  analogSetAttenuation(ADC_0db);
  uint16_t v0 = analogRead(ADC_PIN);
  TEST_ASSERT_LESS_OR_EQUAL(4095, v0);

  analogSetAttenuation(ADC_11db);
  uint16_t v11 = analogRead(ADC_PIN);
  TEST_ASSERT_LESS_OR_EQUAL(4095, v11);
}
#endif

static volatile bool adc_continuous_done = false;

static void IRAM_ATTR adcContinuousISR(void) {
  adc_continuous_done = true;
}

void test_adc_continuous(void) {
  adc_continuous_done = false;
  const uint8_t pins[] = {(uint8_t)ADC_PIN};

#if !CONFIG_IDF_TARGET_ESP32S31
  analogContinuousSetWidth(12);
  analogContinuousSetAtten(ADC_11db);
#endif

  TEST_ASSERT_TRUE(analogContinuous(pins, 1, 6, 20000, adcContinuousISR));
  TEST_ASSERT_TRUE(analogContinuousStart());

  unsigned long start = millis();
  while (!adc_continuous_done && millis() - start < 3000) {
    delay(10);
  }
  TEST_ASSERT_TRUE(adc_continuous_done);

  adc_continuous_result_t *results = NULL;
  TEST_ASSERT_TRUE(analogContinuousRead(&results, 1000));
  TEST_ASSERT_NOT_NULL(results);
#if CONFIG_IDF_TARGET_ESP32S31
  TEST_ASSERT_GREATER_OR_EQUAL_INT32(-2000, results[0].avg_read_mvolts);
  TEST_ASSERT_LESS_OR_EQUAL_INT32(2000, results[0].avg_read_mvolts);
#endif

  TEST_ASSERT_TRUE(analogContinuousStop());
  TEST_ASSERT_TRUE(analogContinuousDeinit());
}

void test_adc_continuous_invalid_arguments(void) {
  const uint8_t pins[] = {(uint8_t)ADC_PIN};

  // Invalid requests must not release an existing oneshot pin or allocate the DMA driver.
  analogReadMilliVolts(ADC_PIN);
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_ONESHOT, perimanGetPinBusType(ADC_PIN));
  TEST_ASSERT_FALSE(analogContinuous(nullptr, 1, 6, 20000, adcContinuousISR));
  TEST_ASSERT_FALSE(analogContinuous(pins, 0, 6, 20000, adcContinuousISR));
  TEST_ASSERT_FALSE(analogContinuous(pins, 1, 0, 20000, adcContinuousISR));
  TEST_ASSERT_FALSE(analogContinuous(pins, 1, 0x80000001U, 20000, adcContinuousISR));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_ONESHOT, perimanGetPinBusType(ADC_PIN));

  TEST_ASSERT_TRUE(analogContinuous(pins, 1, 6, 20000, adcContinuousISR));
  TEST_ASSERT_TRUE(analogContinuousDeinit());
}

void test_adc_continuous_keeps_other_oneshot(void) {
  const uint8_t pins[] = {(uint8_t)ADC_PIN};

  // Another pin on the same unit still holds oneshot. Continuous init must
  // refuse before it releases the pin it was asked to take over.
  analogReadMilliVolts(ADC_PIN);
  analogReadMilliVolts(ADC_PIN2);
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_ONESHOT, perimanGetPinBusType(ADC_PIN));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_ONESHOT, perimanGetPinBusType(ADC_PIN2));

  TEST_ASSERT_FALSE(analogContinuous(pins, 1, 6, 20000, adcContinuousISR));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_ONESHOT, perimanGetPinBusType(ADC_PIN));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_ONESHOT, perimanGetPinBusType(ADC_PIN2));

  TEST_ASSERT_TRUE(perimanClearPinBus(ADC_PIN));
  TEST_ASSERT_TRUE(perimanClearPinBus(ADC_PIN2));
}

void test_adc_continuous_oneshot_continuous(void) {
  const uint8_t pins[] = {(uint8_t)ADC_PIN};
  adc_continuous_result_t *results = NULL;

  adc_continuous_done = false;
#if !CONFIG_IDF_TARGET_ESP32S31
  analogContinuousSetWidth(12);
  analogContinuousSetAtten(ADC_11db);
#endif

  TEST_ASSERT_TRUE(analogContinuous(pins, 1, 6, 20000, adcContinuousISR));
  TEST_ASSERT_TRUE(analogContinuousStart());

  unsigned long start = millis();
  while (!adc_continuous_done && millis() - start < 3000) {
    delay(10);
  }
  TEST_ASSERT_TRUE(adc_continuous_done);
  TEST_ASSERT_TRUE(analogContinuousRead(&results, 1000));
  TEST_ASSERT_NOT_NULL(results);

  // ADC_PIN2 is not part of this continuous setup. The oneshot read must
  // refuse and leave continuous running.
  adc_continuous_done = false;
  TEST_ASSERT_EQUAL_INT32(0, analogReadMilliVolts(ADC_PIN2));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_CONT, perimanGetPinBusType(ADC_PIN));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(ADC_PIN2));
  start = millis();
  while (!adc_continuous_done && millis() - start < 3000) {
    delay(10);
  }
  TEST_ASSERT_TRUE(adc_continuous_done);
  results = NULL;
  TEST_ASSERT_TRUE(analogContinuousRead(&results, 1000));
  TEST_ASSERT_NOT_NULL(results);

  // Manual release, then oneshot on the other pin.
  TEST_ASSERT_TRUE(analogContinuousStop());
  TEST_ASSERT_TRUE(analogContinuousDeinit());
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(ADC_PIN));

  int32_t mv = analogReadMilliVolts(ADC_PIN2);
#if CONFIG_IDF_TARGET_ESP32S31
  TEST_ASSERT_GREATER_OR_EQUAL_INT32(-2000, mv);
  TEST_ASSERT_LESS_OR_EQUAL_INT32(2000, mv);
#else
  TEST_ASSERT_GREATER_OR_EQUAL_INT32(0, mv);
  TEST_ASSERT_LESS_OR_EQUAL_INT32(3300, mv);
#endif
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_ONESHOT, perimanGetPinBusType(ADC_PIN2));

  // That oneshot pin is not part of the next continuous request.
  TEST_ASSERT_TRUE(analogDetach(ADC_PIN2));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(ADC_PIN2));

  adc_continuous_done = false;
  results = NULL;
  TEST_ASSERT_TRUE(analogContinuous(pins, 1, 6, 20000, adcContinuousISR));
  TEST_ASSERT_TRUE(analogContinuousStart());
  start = millis();
  while (!adc_continuous_done && millis() - start < 3000) {
    delay(10);
  }
  TEST_ASSERT_TRUE(adc_continuous_done);
  TEST_ASSERT_TRUE(analogContinuousRead(&results, 1000));
  TEST_ASSERT_NOT_NULL(results);

  // The only continuous pin is the one being read, so oneshot takes it over.
  mv = analogReadMilliVolts(ADC_PIN);
#if CONFIG_IDF_TARGET_ESP32S31
  TEST_ASSERT_GREATER_OR_EQUAL_INT32(-2000, mv);
  TEST_ASSERT_LESS_OR_EQUAL_INT32(2000, mv);
#else
  TEST_ASSERT_GREATER_OR_EQUAL_INT32(0, mv);
  TEST_ASSERT_LESS_OR_EQUAL_INT32(3300, mv);
#endif
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_ONESHOT, perimanGetPinBusType(ADC_PIN));

  adc_continuous_done = false;
  TEST_ASSERT_TRUE(analogContinuous(pins, 1, 6, 20000, adcContinuousISR));
  TEST_ASSERT_TRUE(analogContinuousStart());
  start = millis();
  while (!adc_continuous_done && millis() - start < 3000) {
    delay(10);
  }
  TEST_ASSERT_TRUE(adc_continuous_done);
  TEST_ASSERT_TRUE(analogContinuousStop());
  TEST_ASSERT_TRUE(analogContinuousDeinit());
}

void test_adc_oneshot_after_external_pin_clear(void) {
  const uint8_t pins[] = {(uint8_t)ADC_PIN};

  adc_continuous_done = false;
#if !CONFIG_IDF_TARGET_ESP32S31
  analogContinuousSetWidth(12);
  analogContinuousSetAtten(ADC_11db);
#endif
  TEST_ASSERT_TRUE(analogContinuous(pins, 1, 6, 20000, adcContinuousISR));
  TEST_ASSERT_TRUE(analogContinuousStart());
  TEST_ASSERT_TRUE(analogContinuousStop());

  // Clearing the last continuous pin detaches the driver and leaves the
  // result buffer. A later oneshot read must still work.
  TEST_ASSERT_TRUE(perimanClearPinBus(ADC_PIN));
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_INIT, perimanGetPinBusType(ADC_PIN));

  int32_t mv = analogReadMilliVolts(ADC_PIN2);
#if CONFIG_IDF_TARGET_ESP32S31
  TEST_ASSERT_GREATER_OR_EQUAL_INT32(-2000, mv);
  TEST_ASSERT_LESS_OR_EQUAL_INT32(2000, mv);
#else
  TEST_ASSERT_GREATER_OR_EQUAL_INT32(0, mv);
  TEST_ASSERT_LESS_OR_EQUAL_INT32(3300, mv);
#endif
  TEST_ASSERT_EQUAL(ESP32_BUS_TYPE_ADC_ONESHOT, perimanGetPinBusType(ADC_PIN2));
  TEST_ASSERT_TRUE(analogDetach(ADC_PIN2));
}

#if SOC_ADC_ATTEN_NUM > 1
void test_adc_continuous_recover_after_config_failure(void) {
  const uint8_t pins[] = {(uint8_t)ADC_PIN};

  // ESP-IDF rejects the invalid attenuation after allocating the continuous handle.
  analogContinuousSetAtten(ADC_ATTENDB_MAX);
  bool initialized = analogContinuous(pins, 1, 6, 20000, adcContinuousISR);
  analogContinuousSetAtten(ADC_11db);
  TEST_ASSERT_FALSE(initialized);

  // The failed initialization must not require a separate deinit before retrying.
  TEST_ASSERT_TRUE(analogContinuous(pins, 1, 6, 20000, adcContinuousISR));
  TEST_ASSERT_TRUE(analogContinuousStart());
  TEST_ASSERT_TRUE(analogContinuousStop());
  TEST_ASSERT_TRUE(analogContinuousDeinit());
  TEST_ASSERT_TRUE(analogContinuousDeinit());
}
#endif

#endif  // SOC_ADC_SUPPORTED

// ==================== LEDC Tests ====================
#if SOC_LEDC_SUPPORTED

void test_ledc_attach_detach(void) {
  TEST_ASSERT_TRUE(ledcAttach(LEDC_PIN, LEDC_FREQ, LEDC_RES));
  TEST_ASSERT_TRUE(ledcDetach(LEDC_PIN));
}

void test_ledc_write_duty(void) {
  TEST_ASSERT_TRUE(ledcAttachChannel(LEDC_PIN, LEDC_FREQ, LEDC_RES, 0));

  TEST_ASSERT_TRUE(ledcWrite(LEDC_PIN, 0));
  delay(5);
  TEST_ASSERT_EQUAL(0, ledcRead(LEDC_PIN));

  TEST_ASSERT_TRUE(ledcWrite(LEDC_PIN, 128));
  delay(5);
  TEST_ASSERT_EQUAL(128, ledcRead(LEDC_PIN));

  /* 8-bit: 255 is 255/256, 256 is full on, overflow clamps to 256 */
  TEST_ASSERT_TRUE(ledcWrite(LEDC_PIN, 255));
  delay(5);
  TEST_ASSERT_EQUAL(255, ledcRead(LEDC_PIN));

  TEST_ASSERT_TRUE(ledcWrite(LEDC_PIN, 256));
  delay(5);
  TEST_ASSERT_EQUAL(256, ledcRead(LEDC_PIN));

  TEST_ASSERT_TRUE(ledcWrite(LEDC_PIN, 1000));
  delay(5);
  TEST_ASSERT_EQUAL(256, ledcRead(LEDC_PIN));

  TEST_ASSERT_TRUE(ledcWriteChannel(0, 255));
  delay(5);
  TEST_ASSERT_EQUAL(255, ledcRead(LEDC_PIN));

  TEST_ASSERT_TRUE(ledcWriteChannel(0, 256));
  delay(5);
  TEST_ASSERT_EQUAL(256, ledcRead(LEDC_PIN));

  TEST_ASSERT_TRUE(ledcWriteChannel(0, 1000));
  delay(5);
  TEST_ASSERT_EQUAL(256, ledcRead(LEDC_PIN));

  ledcDetach(LEDC_PIN);
}

void test_analog_write_duty(void) {
  /* Negative value must not attach LEDC or change an existing duty */
  analogWrite(LEDC_PIN, -1);
  TEST_ASSERT_FALSE(ledcDetach(LEDC_PIN));

  analogWrite(LEDC_PIN, 128);
  delay(5);
  TEST_ASSERT_EQUAL(128, ledcRead(LEDC_PIN));

  /* Default analog resolution is 8-bit: 255 and overflow map to LEDC full on (256) */
  analogWrite(LEDC_PIN, 255);
  delay(5);
  TEST_ASSERT_EQUAL(256, ledcRead(LEDC_PIN));

  analogWrite(LEDC_PIN, 300);
  delay(5);
  TEST_ASSERT_EQUAL(256, ledcRead(LEDC_PIN));

  analogWrite(LEDC_PIN, 64);
  delay(5);
  TEST_ASSERT_EQUAL(64, ledcRead(LEDC_PIN));

  analogWrite(LEDC_PIN, -1);
  delay(5);
  TEST_ASSERT_EQUAL(64, ledcRead(LEDC_PIN));

  ledcDetach(LEDC_PIN);
}

void test_ledc_read_freq(void) {
  TEST_ASSERT_TRUE(ledcAttach(LEDC_PIN, LEDC_FREQ, LEDC_RES));
  TEST_ASSERT_TRUE(ledcWrite(LEDC_PIN, 128));

  uint32_t freq = ledcReadFreq(LEDC_PIN);
  TEST_ASSERT_UINT32_WITHIN(500, LEDC_FREQ, freq);

  ledcDetach(LEDC_PIN);
}

void test_ledc_change_frequency(void) {
  TEST_ASSERT_TRUE(ledcAttach(LEDC_PIN, LEDC_FREQ, LEDC_RES));
  TEST_ASSERT_TRUE(ledcWrite(LEDC_PIN, 128));

  uint32_t new_freq = ledcChangeFrequency(LEDC_PIN, 10000, LEDC_RES);
  TEST_ASSERT_UINT32_WITHIN(1000, 10000, new_freq);

  ledcDetach(LEDC_PIN);
}

void test_ledc_fade(void) {
  TEST_ASSERT_TRUE(ledcAttach(LEDC_PIN, LEDC_FREQ, LEDC_RES));
  TEST_ASSERT_TRUE(ledcFade(LEDC_PIN, 0, 255, 500));
  delay(600);
  ledcDetach(LEDC_PIN);
}

void test_ledc_tone(void) {
  TEST_ASSERT_TRUE(ledcAttach(LEDC_PIN, LEDC_FREQ, LEDC_RES));
  uint32_t freq = ledcWriteTone(LEDC_PIN, 440);
  TEST_ASSERT_UINT32_WITHIN(10, 440, freq);
  ledcDetach(LEDC_PIN);
}

#endif  // SOC_LEDC_SUPPORTED

// ==================== SigmaDelta Tests ====================
#if SOC_SDM_SUPPORTED

void test_sigmadelta_attach_detach(void) {
  TEST_ASSERT_TRUE(sigmaDeltaAttach(SIGMADELTA_PIN, 1000000));
  TEST_ASSERT_TRUE(sigmaDeltaWrite(SIGMADELTA_PIN, 0));
  TEST_ASSERT_TRUE(sigmaDeltaWrite(SIGMADELTA_PIN, 127));
  TEST_ASSERT_TRUE(sigmaDeltaWrite(SIGMADELTA_PIN, -128));
  TEST_ASSERT_TRUE(sigmaDeltaDetach(SIGMADELTA_PIN));
}

#endif  // SOC_SDM_SUPPORTED

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(10);
  }

  UNITY_BEGIN();

#if SOC_ADC_SUPPORTED
  RUN_TEST(test_adc_millivolts_invalid_pin);
#if CONFIG_IDF_TARGET_ESP32S31
  RUN_TEST(test_adc_comparator);
#else
  RUN_TEST(test_adc_read_basic);
  RUN_TEST(test_adc_resolution);
#endif
  RUN_TEST(test_adc_millivolts);
#if SOC_ADC_ATTEN_NUM > 1
  RUN_TEST(test_adc_attenuation);
#endif
  RUN_TEST(test_adc_continuous);
  RUN_TEST(test_adc_continuous_invalid_arguments);
  RUN_TEST(test_adc_continuous_keeps_other_oneshot);
#if SOC_ADC_ATTEN_NUM > 1
  RUN_TEST(test_adc_continuous_recover_after_config_failure);
#endif
  RUN_TEST(test_adc_continuous_oneshot_continuous);
  RUN_TEST(test_adc_oneshot_after_external_pin_clear);
#endif

#if SOC_LEDC_SUPPORTED
  RUN_TEST(test_ledc_attach_detach);
  RUN_TEST(test_ledc_write_duty);
  RUN_TEST(test_analog_write_duty);
  RUN_TEST(test_ledc_read_freq);
  RUN_TEST(test_ledc_change_frequency);
  RUN_TEST(test_ledc_fade);
  RUN_TEST(test_ledc_tone);
#endif

#if SOC_SDM_SUPPORTED
  RUN_TEST(test_sigmadelta_attach_detach);
#endif

  UNITY_END();
}

void loop() {}
