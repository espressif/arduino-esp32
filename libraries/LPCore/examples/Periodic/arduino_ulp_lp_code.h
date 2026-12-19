/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
#endif
#include <stdint.h>
#include "ulp_lp_core_utils.h"

/* The sketch reads this as ulp_lp_timer_intr_count. The period is set in the sketch, not here. */
volatile uint32_t lp_timer_intr_count = 0;

int main(void) {
  lp_timer_intr_count++;
  ulp_lp_core_wakeup_main_processor();

  /* ulp_lp_core_halt() is called automatically when main exits. */
  return 0;
}
