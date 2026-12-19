/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
#endif
#include <stdint.h>
#include <stdbool.h>
#include "ulp_lp_core.h"
#include "ulp_lp_core_utils.h"
#include "ulp_lp_core_gpio.h"

/* The LP IO wakeup source already started this core. Tell the main CPU, then clear the pin. */
int main(void) {
  ulp_lp_core_wakeup_main_processor();
  ulp_lp_core_gpio_clear_intr_status();
  return 0;
}
