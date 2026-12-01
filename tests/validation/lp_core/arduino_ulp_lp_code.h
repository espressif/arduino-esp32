/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
#endif

#include <stdint.h>

/* The sketch reads this as ulp_validation_count. */
volatile uint32_t validation_count = 0;

int main(void) {
  while (1) {
    validation_count++;
  }
  return 0;
}
