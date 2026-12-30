/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include <stdint.h>

/* The sketch reads these as ulp_validation_count, ulp_validation_half,
 * ulp_validation_byte, and ulp_validation_values. The timer period is set in the sketch. */
volatile uint32_t validation_count = 0;
volatile uint16_t validation_half = 0;
volatile uint8_t validation_byte = 0;
volatile uint32_t validation_values[2] = {0, 0};

int main(void) {
  validation_count++;
  validation_half++;
  validation_byte++;
  validation_values[0]++;
  validation_values[1] += 2;
  /* Returning calls ulp_riscv_halt(). The timer starts main() again. */
  return 0;
}
