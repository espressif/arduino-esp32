/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
#endif
#include <stdint.h>
#include "ulp_lp_core_print.h"
#include "ulp_lp_core_utils.h"
#include "ulp_lp_core_uart.h"

/*
 * Format an unsigned integer with lp_core_print_char() rather than lp_core_printf().
 * lp_core_printf() pulls in helpers that are large on chips without an LP ROM.
 */
static void print_uint(uint32_t value) {
  char buf[11];
  int idx = 0;

  do {
    buf[idx++] = (char)('0' + (value % 10U));
    value /= 10U;
  } while (value != 0U);

  while (idx > 0) {
    lp_core_print_char(buf[--idx]);
  }
}

int main(void) {
  /* static keeps the run count in the LP image. It is not exported as ulp_iteration. */
  static uint32_t iteration = 0;
  const char separator[] = "**************************";

  lp_core_print_str("Hello from the LP core!!\r\n");
  lp_core_print_str("This program has run ");
  print_uint(++iteration);
  lp_core_print_str(" times\r\n");
  lp_core_print_str(separator);
  lp_core_print_str("\r\n");
  lp_core_uart_tx_flush(LP_UART_NUM_0);

  return 0;
}
