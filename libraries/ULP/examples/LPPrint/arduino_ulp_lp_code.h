/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include "example_config.h"
#include "ulp_riscv_print.h"
#include "ulp_riscv_uart_ulp_core.h"
#include "ulp_riscv_utils.h"

static ulp_riscv_uart_t s_print_uart;

int main(void)
{
    const ulp_riscv_uart_cfg_t cfg = {
        .tx_pin = (gpio_num_t)EXAMPLE_UART_TX_PIN,
    };

    ulp_riscv_uart_init(&s_print_uart, &cfg);
    ulp_riscv_print_install((putc_fn_t)ulp_riscv_uart_putc, &s_print_uart);

    /*
     * Stay in this loop. Returning would halt the ULP, and the bit-banged
     * line would go quiet. The main CPU is in deep sleep while this runs.
     */
    int count = 0;
    while (1) {
        ulp_riscv_print_str("Hello World from ULP-RISCV!\n");
        ulp_riscv_print_str("Cnt: 0x");
        ulp_riscv_print_hex(count);
        ulp_riscv_print_str("\n");
        count++;
        ulp_riscv_delay_us(1000000);
    }
}
