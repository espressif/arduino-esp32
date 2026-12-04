/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include <stdint.h>

/* The sketch reads this as ulp_validation_count. The timer period is set in the sketch. */
volatile uint32_t validation_count = 0;

int main(void) {
  validation_count++;
  /* Returning calls ulp_riscv_halt(). The timer starts main() again. */
  return 0;
}
