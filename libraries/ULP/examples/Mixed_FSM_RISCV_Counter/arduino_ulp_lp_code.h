/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include <stdint.h>
#include "ulp_riscv.h"
#include "ulp_riscv_utils.h"

/* The sketch reads this as ulp_riscv_counter. The FSM result is copied in after the load. */
volatile uint32_t riscv_counter = 0;

int main(void)
{
    if (riscv_counter >= 500) {
        ulp_riscv_wakeup_main_processor();
        ulp_riscv_halt();
        return 0;
    }

    riscv_counter++;
    return 0;
}
