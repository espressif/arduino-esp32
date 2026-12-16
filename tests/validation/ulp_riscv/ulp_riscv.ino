/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <Arduino.h>
#include <unity.h>

#if !defined(CONFIG_ULP_COPROC_TYPE_RISCV) || !CONFIG_ULP_COPROC_TYPE_RISCV
#error "ulp_riscv validation requires CONFIG_ULP_COPROC_TYPE_RISCV."
#else

#include "ulp_riscv.h"
#include "ulp_riscv_image.h"

ULP_RISCV_IMAGE_DECLARE();

/* One main() per timer wake. Short enough for the Unity test, long enough to count the wakes. */
static constexpr uint32_t ULP_PERIOD_US = 20000;

static void stop_ulp(void) {
  ulp_riscv_timer_stop();
  ulp_riscv_halt();
}

static void start_ulp(void) {
  TEST_ASSERT_EQUAL(ESP_OK, ulp_riscv_load_binary(ulp_riscv_image, ulp_riscv_image_len));
  TEST_ASSERT_EQUAL(ESP_OK, ulp_set_wakeup_period(0, ULP_PERIOD_US));
  TEST_ASSERT_EQUAL(ESP_OK, ulp_riscv_run());
}

static bool wait_for_count(uint32_t minimum, uint32_t timeout_ms) {
  const uint32_t start = millis();
  while ((uint32_t)(millis() - start) < timeout_ms) {
    if (ulp_validation_count >= minimum) {
      return true;
    }
    delay(1);
  }
  return false;
}

void setUp(void) {
  stop_ulp();
}

void tearDown(void) {
  stop_ulp();
}

void test_image_present(void) {
  TEST_ASSERT_GREATER_THAN(0, ulp_riscv_image_len);
  TEST_ASSERT_LESS_OR_EQUAL(CONFIG_ULP_COPROC_RESERVE_MEM, ulp_riscv_image_len);
}

void test_load_and_run(void) {
  start_ulp();
}

void test_one_increment_per_wake(void) {
  start_ulp();
  TEST_ASSERT_TRUE(wait_for_count(1, 200));
  const uint32_t first = ulp_validation_count;
  delay(60);
  const uint32_t second = ulp_validation_count;
  TEST_ASSERT_GREATER_THAN(first, second);
  /* 60 ms at a 20 ms period is a few wakes, not a free-running loop. */
  TEST_ASSERT_LESS_OR_EQUAL(first + 6, second);
}

void test_timer_stop_and_halt(void) {
  start_ulp();
  TEST_ASSERT_TRUE(wait_for_count(1, 200));
  stop_ulp();
  delay(5);
  const uint32_t frozen = ulp_validation_count;
  delay(80);
  TEST_ASSERT_EQUAL(frozen, ulp_validation_count);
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
  RUN_TEST(test_timer_stop_and_halt);
  UNITY_END();
}

void loop() {}

#endif
