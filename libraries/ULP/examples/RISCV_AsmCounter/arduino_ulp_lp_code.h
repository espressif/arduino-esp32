/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include <stdint.h>
#include "ulp_riscv.h"
#include "ulp_riscv_utils.h"

/* The sketch reads this as ulp_wake_count. The period is set in the sketch, not here. */
volatile uint32_t wake_count = 0;

int main(void) {
  /*
     * wake_count++;
     * t0 holds the address. t1 holds the value. The C comments sit outside the
     * instruction strings, so the assembler sees only the RISC-V lines.
     */
  __asm__ volatile("la   t0, wake_count\n" /* uint32_t *p = &wake_count; */
                   "lw   t1, 0(t0)\n"      /* uint32_t value = *p; */
                   "addi t1, t1, 1\n"      /* value = value + 1; */
                   "sw   t1, 0(t0)\n"      /* *p = value; */
                   :
                   :
                   : "t0", "t1", "memory");

  ulp_riscv_wakeup_main_processor();

  /* return calls ulp_riscv_halt(). The timer starts main() again. */
  return 0;
}
