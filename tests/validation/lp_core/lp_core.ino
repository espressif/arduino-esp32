/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <Arduino.h>
#include <unity.h>
#include "lp_core_image.h"
#include "ulp_lp_core.h"

#if !defined(CONFIG_ULP_COPROC_TYPE_LP_CORE) || !CONFIG_ULP_COPROC_TYPE_LP_CORE
#error "lp_core validation requires CONFIG_ULP_COPROC_TYPE_LP_CORE."
#endif

LP_CORE_IMAGE_DECLARE();

static ulp_lp_core_cfg_t lp_cfg = {
  .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU,
};

static void start_lp_core(void) {
  TEST_ASSERT_EQUAL(ESP_OK, ulp_lp_core_load_binary(lp_core_image, lp_core_image_len));
  TEST_ASSERT_EQUAL(ESP_OK, ulp_lp_core_run(&lp_cfg));
}

void setUp(void) {
  ulp_lp_core_stop();
}

void tearDown(void) {
  ulp_lp_core_stop();
}

void test_image_present(void) {
  TEST_ASSERT_GREATER_THAN(0, lp_core_image_len);
  TEST_ASSERT_LESS_OR_EQUAL(CONFIG_ULP_COPROC_RESERVE_MEM, lp_core_image_len);
}

void test_load_and_run(void) {
  start_lp_core();
}

void test_shared_counter(void) {
  start_lp_core();
  delay(20);
  uint32_t first = ulp_validation_count;
  delay(20);
  uint32_t second = ulp_validation_count;
  TEST_ASSERT_GREATER_THAN(first, second);
}

void test_stop(void) {
  start_lp_core();

  // Verify the counter is actually incrementing before stopping (bounded polling).
  uint32_t first = ulp_validation_count;
  for (int waited_ms = 0; waited_ms < 200 && ulp_validation_count == first; waited_ms += 5) {
    delay(5);
  }
  TEST_ASSERT_GREATER_THAN(first, ulp_validation_count);

  TEST_ASSERT_EQUAL(ESP_OK, ulp_lp_core_stop());

  // Counter must stay frozen after stop (bounded polling).
  uint32_t frozen = ulp_validation_count;
  for (int waited_ms = 0; waited_ms < 50; waited_ms += 5) {
    delay(5);
    TEST_ASSERT_EQUAL(frozen, ulp_validation_count);
  }

  // Restart after stop must resume incrementing.
  TEST_ASSERT_EQUAL(ESP_OK, ulp_lp_core_run(&lp_cfg));
  uint32_t restarted = ulp_validation_count;
  for (int waited_ms = 0; waited_ms < 200 && ulp_validation_count == restarted; waited_ms += 5) {
    delay(5);
  }
  TEST_ASSERT_GREATER_THAN(restarted, ulp_validation_count);
}

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(10);
  }

  UNITY_BEGIN();
  RUN_TEST(test_image_present);
  RUN_TEST(test_load_and_run);
  RUN_TEST(test_shared_counter);
  RUN_TEST(test_stop);
  UNITY_END();
}

void loop() {}
