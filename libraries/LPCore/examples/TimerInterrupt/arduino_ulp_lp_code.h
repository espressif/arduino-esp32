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
#include "ulp_lp_core_interrupts.h"
#include "ulp_lp_core_lp_timer_shared.h"

/* The sketch reads this as ulp_lp_timer_intr_count. The ISR adds one every 500 ms. */
volatile uint32_t lp_timer_intr_count = 0;

/* The LP core calls this name when its timer interrupt fires. */
void LP_CORE_ISR_ATTR ulp_lp_core_lp_timer_intr_handler(void) {
  ulp_lp_core_lp_timer_intr_clear();
  lp_timer_intr_count++;
  ulp_lp_core_lp_timer_set_wakeup_time(500000);
}

/* Stay in wfi so the image does not halt between timer ticks. */
int main(void) {
  ulp_lp_core_intr_enable();
  ulp_lp_core_lp_timer_set_wakeup_time(500000);
  ulp_lp_core_lp_timer_intr_enable(true);

  while (1) {
    asm volatile("wfi");
  }
  return 0;
}
