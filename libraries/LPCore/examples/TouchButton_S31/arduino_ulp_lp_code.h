/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
#endif

#include "soc/soc_caps.h"

#if !SOC_LP_CORE_SUPPORTED || !SOC_TOUCH_SENSOR_SUPPORTED || (SOC_TOUCH_SENSOR_VERSION != 3) || !SOC_LP_CORE_CONFIGURABLE_BOOT_ADDR
#error "TouchButton_S31 LP source requires ESP32-S31: LP core, touch version 3, configurable LP boot address."
#endif

#include <stdint.h>
#include "ulp_lp_core_utils.h"
#include "ulp_lp_core_touch.h"

#define TOUCH_DEBOUNCE      3
#define TOUCH_PAD_THRESHOLD 100U

/* Channel 0 is GPIO6. Function-Coreboard-1 v1.0 J2 does not break this out. Touch cannot move to another GPIO. */
static const int channel_id = SOC_TOUCH_MIN_CHAN_ID;

/* touch_data is ulp_touch_data in the sketch. One accepted press sets it to 1.
 * active_count and latched stay in the LP image across the 50 ms timer wakes. */
uint32_t touch_data;
static uint32_t active_count;
static uint32_t latched;

int main(void) {
  /* One word per enabled sample frequency. The sketch enables all three. */
  uint32_t benchmark[SOC_TOUCH_SAMPLE_CFG_NUM] = {0};
  uint32_t smooth[SOC_TOUCH_SAMPLE_CFG_NUM] = {0};
  int active = 0;

  if (lp_core_touch_pad_read_benchmark(channel_id, benchmark) != ESP_OK) {
    return 0;
  }
  if (lp_core_touch_pad_filter_read_smooth(channel_id, smooth) != ESP_OK) {
    return 0;
  }
  if (smooth[0] > benchmark[0] && (smooth[0] - benchmark[0]) > TOUCH_PAD_THRESHOLD) {
    active = 1;
  }

  /* Three active scans accept one press. Three idle scans allow the next press. */
  if (active) {
    if (active_count < TOUCH_DEBOUNCE) {
      active_count++;
    }
    if (active_count >= TOUCH_DEBOUNCE && latched == 0) {
      latched = 1;
      touch_data = 1;
      ulp_lp_core_wakeup_main_processor();
    }
  } else if (active_count > 0) {
    active_count--;
    if (active_count == 0) {
      latched = 0;
    }
  }
  return 0;
}
