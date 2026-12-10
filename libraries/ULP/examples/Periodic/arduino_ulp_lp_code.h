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

int main(void)
{
    wake_count++;
    ulp_riscv_wakeup_main_processor();

    /* ulp_riscv_halt() is called automatically when main exits. */
    return 0;
}
