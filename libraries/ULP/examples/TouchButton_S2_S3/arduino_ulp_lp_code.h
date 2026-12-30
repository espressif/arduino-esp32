/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
#endif

#include "soc/soc_caps.h"

#if !SOC_RISCV_COPROC_SUPPORTED || !SOC_TOUCH_SENSOR_SUPPORTED || (SOC_TOUCH_SENSOR_VERSION != 2)
#error "TouchButton_S2_S3 ULP source requires the ESP32-S2 or ESP32-S3."
#endif

#include <stdint.h>
#include "soc/rtc_cntl_reg.h"
#include "ulp_riscv_utils.h"
#include "ulp_riscv_touch_ulp_core.h"

#define TOUCH_DEBOUNCE      3
#define TOUCH_PAD_THRESHOLD 1000U

/* Channel 1 is GPIO1. Channel 0 is the internal denoise pad. */
static const int channel_id = SOC_TOUCH_MIN_CHAN_ID;

/* touch_data is ulp_touch_data in the sketch. One accepted press sets it to 1.
 * active_count and latched stay in the ULP image across the 50 ms timer wakes. */
uint32_t touch_data;
static uint32_t active_count;
static uint32_t latched;

int main(void) {
  uint32_t benchmark = 0;
  uint32_t smooth = 0;
  int active = 0;

  if (ulp_riscv_touch_pad_read_benchmark(channel_id, &benchmark) != ESP_OK) {
    return 0;
  }
  if (ulp_riscv_touch_pad_filter_read_smooth(channel_id, &smooth) != ESP_OK) {
    return 0;
  }
  if (smooth > benchmark && (smooth - benchmark) > TOUCH_PAD_THRESHOLD) {
    active = 1;
  }

  /* Three active scans accept one press. Three idle scans allow the next press. */
  if (active) {
    if (active_count < TOUCH_DEBOUNCE) {
      active_count++;
    }
    if (active_count >= TOUCH_DEBOUNCE && latched == 0) {
      /* wake is ignored until the main CPU reports ready; retry next scan instead of latching a lost press. */
      if ((*(volatile uint32_t *)RTC_CNTL_LOW_POWER_ST_REG & RTC_CNTL_RDY_FOR_WAKEUP) != 0) {
        latched = 1;
        touch_data = 1;
        ulp_riscv_wakeup_main_processor();
      }
    }
  } else if (active_count > 0) {
    active_count--;
    if (active_count == 0) {
      latched = 0;
    }
  }
  return 0;
}
