/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include "ulp_riscv.h"
#include "ulp_riscv_utils.h"

int main(void)
{
    ulp_riscv_wakeup_main_processor();

    /*
     * GPIO wakeup is level-triggered. Wait so the user can release the
     * button before the same press wakes the main CPU again.
     */
    ulp_riscv_delay_us(500000);
    ulp_riscv_gpio_wakeup_clear();

    /* ulp_riscv_halt() is called automatically when main exits. */
    return 0;
}
