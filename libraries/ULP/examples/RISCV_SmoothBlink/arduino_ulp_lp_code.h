/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include "ulp_riscv_gpio.h"
#include "ulp_riscv_utils.h"

#define LED_GPIO     GPIO_NUM_2
#define PWM_SLOT_US  10

/* The sketch writes this. Each fade step reads it once. 0 would wrap the repeat count, so it becomes 1. */
volatile uint32_t fade_delay;

static void pulse(uint32_t high_counts, uint32_t low_counts)
{
    if (high_counts > 0) {
        ulp_riscv_gpio_output_level(LED_GPIO, 1);
        ulp_riscv_delay_us(high_counts * PWM_SLOT_US);
    }
    if (low_counts > 0) {
        ulp_riscv_gpio_output_level(LED_GPIO, 0);
        ulp_riscv_delay_us(low_counts * PWM_SLOT_US);
    }
}

int main(void)
{
    /* The pad stays on the RTC mux. This program writes that controller's output bit. */
    ulp_riscv_gpio_init(LED_GPIO);
    ulp_riscv_gpio_output_enable(LED_GPIO);
    ulp_riscv_gpio_output_level(LED_GPIO, 0);

    uint32_t duty = 0;
    int32_t direction = 1;

    /*
     * Stay in this loop. Returning would halt the coprocessor and the LED would freeze.
     * The main CPU changes fade_delay while this is running.
     */
    while (1) {
        uint32_t repeats = fade_delay;
        if (repeats == 0) {
            repeats = 1;
        }
        while (repeats > 0) {
            pulse(duty, 100 - duty);
            repeats--;
        }

        if (direction > 0) {
            if (duty >= 100) {
                direction = -1;
                duty -= 2;
            } else {
                duty += 2;
            }
        } else if (duty == 0) {
            direction = 1;
            duty += 2;
        } else {
            duty -= 2;
        }
    }

    return 0;
}
