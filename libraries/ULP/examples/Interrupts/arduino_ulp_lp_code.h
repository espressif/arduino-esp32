/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include "example_config.h"
#include "ulp_riscv_gpio.h"
#include "ulp_riscv_utils.h"

#ifndef CONFIG_ULP_RISCV_INTERRUPT_ENABLE
#error "Interrupts requires a ULP runtime built with CONFIG_ULP_RISCV_INTERRUPT_ENABLE."
#endif

volatile int sw_int_cnt = 0;
volatile int sw_wake_cnt = 0;
volatile int wake_by_sw = 0;
volatile int wake_by_gpio = 0;

static void sw_int_handler(void *arg)
{
    (void)arg;
    sw_int_cnt++;
}

static void gpio_int_handler(void *arg)
{
    (void)arg;
    wake_by_gpio = 1;
    ulp_riscv_wakeup_main_processor();
}

int main(void)
{
    ulp_riscv_enable_sw_intr(sw_int_handler, NULL);

    ulp_riscv_gpio_init((gpio_num_t)EXAMPLE_GPIO_INT);
    ulp_riscv_gpio_input_enable((gpio_num_t)EXAMPLE_GPIO_INT);
    /* RTC GPIO resets with the pull-down on. Hold the pad high so releasing the button is a rising edge. */
    ulp_riscv_gpio_pullup((gpio_num_t)EXAMPLE_GPIO_INT);
    ulp_riscv_gpio_pulldown_disable((gpio_num_t)EXAMPLE_GPIO_INT);
    ulp_riscv_gpio_isr_register(
        (gpio_num_t)EXAMPLE_GPIO_INT,
        ULP_RISCV_GPIO_INTR_POSEDGE,
        gpio_int_handler,
        NULL
    );

    while (1) {
        ulp_riscv_trigger_sw_intr();

        if ((sw_int_cnt % 5 == 0) && !wake_by_gpio) {
            /* Keep the count from this wake. sw_int_cnt keeps increasing while the main CPU is awake. */
            sw_wake_cnt = sw_int_cnt;
            wake_by_sw = 1;
            ulp_riscv_wakeup_main_processor();
        }

        ulp_riscv_delay_us(1000000);
    }
}
