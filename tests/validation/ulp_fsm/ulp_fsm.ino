/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <Arduino.h>
#include <unity.h>

#if !defined(CONFIG_ULP_COPROC_TYPE_FSM) || !CONFIG_ULP_COPROC_TYPE_FSM
#error "ulp_fsm validation requires CONFIG_ULP_COPROC_TYPE_FSM."
#else

#if CONFIG_IDF_TARGET_ESP32
#include "esp32/ulp.h"
#elif CONFIG_IDF_TARGET_ESP32S2
#include "esp32s2/ulp.h"
#elif CONFIG_IDF_TARGET_ESP32S3
#include "esp32s3/ulp.h"
#endif
#include "ulp_fsm_image.h"

ULP_FSM_IMAGE_DECLARE();

/* One halt-to-wake cycle. Short enough for the Unity test, long enough to count the wakes. */
static constexpr uint32_t ULP_PERIOD_US = 20000;

static void start_ulp(void) {
  TEST_ASSERT_EQUAL(ESP_OK, ulp_load_binary(0, ulp_fsm_image, ulp_fsm_image_len / sizeof(uint32_t)));
  TEST_ASSERT_EQUAL(ESP_OK, ulp_set_wakeup_period(0, ULP_PERIOD_US));
  /* ulp_entry is the program label. ulp_run() takes that address as a 32-bit word offset. */
  TEST_ASSERT_EQUAL(ESP_OK, ulp_run(&ulp_entry - RTC_SLOW_MEM));
}

/* FSM `st` writes PC metadata into [31:16] and the 16-bit data word into [15:0]. */
static uint32_t read_validation_count(void) {
  return ulp_validation_count & UINT16_MAX;
}

static uint32_t read_validation_double(void) {
  return ulp_validation_double & UINT16_MAX;
}

static bool wait_for_count(uint32_t minimum, uint32_t timeout_ms) {
  const uint32_t start = millis();
  while ((uint32_t)(millis() - start) < timeout_ms) {
    if (read_validation_count() >= minimum) {
      return true;
    }
    delay(1);
  }
  return false;
}

void setUp(void) {
  ulp_timer_stop();
}

void tearDown(void) {
  ulp_timer_stop();
}

void test_image_present(void) {
  TEST_ASSERT_GREATER_THAN(0, ulp_fsm_image_len);
  TEST_ASSERT_EQUAL(0, ulp_fsm_image_len % sizeof(uint32_t));
  TEST_ASSERT_LESS_OR_EQUAL(CONFIG_ULP_COPROC_RESERVE_MEM, ulp_fsm_image_len);
}

void test_load_and_run(void) {
  start_ulp();
}

void test_one_increment_per_wake(void) {
  start_ulp();
  TEST_ASSERT_TRUE(wait_for_count(1, 200));
  const uint32_t first = read_validation_count();
  delay(60);
  const uint32_t second = read_validation_count();
  TEST_ASSERT_GREATER_THAN(first, second);
  /* 60 ms at a 20 ms period is about 3 wakes; allow phase margin, not a free-running loop. */
  TEST_ASSERT_LESS_OR_EQUAL(first + 5, second);
}

void test_shared_typed_variables(void) {
  start_ulp();
  TEST_ASSERT_TRUE(wait_for_count(1, 200));
  /* Snapshot in one wake epoch: retry until the count is stable across the reads. */
  uint32_t count = 0;
  uint32_t doubled = 0;
  bool consistent = false;
  for (int attempt = 0; attempt < 100 && !consistent; attempt++) {
    const uint32_t before = read_validation_count();
    doubled = read_validation_double();
    count = read_validation_count();
    consistent = (before == count);
    if (!consistent) {
      delay(1);
    }
  }
  TEST_ASSERT_TRUE(consistent);
  TEST_ASSERT_EQUAL(count * 2, doubled);
}

void test_timer_stop(void) {
  start_ulp();
  TEST_ASSERT_TRUE(wait_for_count(1, 200));
  ulp_timer_stop();
  delay(5);
  const uint32_t frozen = read_validation_count();
  delay(80);
  TEST_ASSERT_EQUAL(frozen, read_validation_count());
}

void test_restart_after_stop(void) {
  start_ulp();
  TEST_ASSERT_TRUE(wait_for_count(1, 200));
  ulp_timer_stop();
  delay(5);
  const uint32_t frozen = read_validation_count();
  /* Restart without reloading: the loaded image and wake period are retained. */
  TEST_ASSERT_EQUAL(ESP_OK, ulp_run(&ulp_entry - RTC_SLOW_MEM));
  TEST_ASSERT_TRUE(wait_for_count(frozen + 1, 200));
}

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(10);
  }

  UNITY_BEGIN();
  RUN_TEST(test_image_present);
  RUN_TEST(test_load_and_run);
  RUN_TEST(test_one_increment_per_wake);
  RUN_TEST(test_shared_typed_variables);
  RUN_TEST(test_timer_stop);
  RUN_TEST(test_restart_after_stop);
  UNITY_END();
}

void loop() {}

#endif
