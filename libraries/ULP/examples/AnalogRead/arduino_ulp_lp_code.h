/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include <stdint.h>
#include "ulp_riscv_adc_ulp_core.h"
#include "ulp_riscv_utils.h"

#include "example_config.h"

/* The sketch reads these as ulp_adc_threshold and ulp_wakeup_result. */
volatile uint32_t adc_threshold = EXAMPLE_ADC_THRESHOLD;
volatile int32_t wakeup_result = 0;

int main(void)
{
    const int32_t last_result = ulp_riscv_adc_read_channel(EXAMPLE_ADC_UNIT, EXAMPLE_ADC_CHANNEL);

    if (last_result > (int32_t)adc_threshold) {
        wakeup_result = last_result;
        ulp_riscv_wakeup_main_processor();
    }

    /* ulp_riscv_halt() is called automatically when main exits. */
    return 0;
}
