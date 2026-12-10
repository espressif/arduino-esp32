/*
 * SPDX-FileCopyrightText: 2021-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include <stdbool.h>
#include <stdint.h>

#include "example_config.h"
#include "ulp_riscv_gpio.h"
#include "ulp_riscv_utils.h"

typedef enum {
    SENSOR_CONVERSION_INIT,
    SENSOR_CONVERSION_READ,
} sensor_state_t;

/* The sketch reads temp_reg_val as ulp_temp_reg_val. state stays in RTC memory between timer wakes. */
sensor_state_t state = SENSOR_CONVERSION_INIT;
int32_t temp_reg_val = INT32_MIN;

static void ds18b20_write_bit(bool bit)
{
    ulp_riscv_gpio_output_level((gpio_num_t)EXAMPLE_1WIRE_GPIO, 0);
    if (bit) {
        /* A 1 must release the line within 15 us. */
        ulp_riscv_gpio_output_level((gpio_num_t)EXAMPLE_1WIRE_GPIO, 1);
    }
    ulp_riscv_delay_us(60);
    ulp_riscv_gpio_output_level((gpio_num_t)EXAMPLE_1WIRE_GPIO, 1);
}

static bool ds18b20_read_bit(void)
{
    ulp_riscv_gpio_output_level((gpio_num_t)EXAMPLE_1WIRE_GPIO, 0);
    ulp_riscv_gpio_output_level((gpio_num_t)EXAMPLE_1WIRE_GPIO, 1);
    ulp_riscv_delay_us(5);
    const bool bit = ulp_riscv_gpio_get_level((gpio_num_t)EXAMPLE_1WIRE_GPIO) != 0;
    ulp_riscv_delay_us(55);
    return bit;
}

static void ds18b20_write_byte(uint8_t data)
{
    for (int i = 0; i < 8; i++) {
        ds18b20_write_bit((data >> i) & 0x1);
    }
}

static uint8_t ds18b20_read_byte(void)
{
    uint8_t data = 0;
    for (int i = 0; i < 8; i++) {
        data |= (uint8_t)(ds18b20_read_bit() << i);
    }
    return data;
}

static bool ds18b20_reset_pulse(void)
{
    ulp_riscv_gpio_output_level((gpio_num_t)EXAMPLE_1WIRE_GPIO, 0);
    ulp_riscv_delay_us(480);
    ulp_riscv_gpio_output_level((gpio_num_t)EXAMPLE_1WIRE_GPIO, 1);
    ulp_riscv_delay_us(60);
    const bool presence = ulp_riscv_gpio_get_level((gpio_num_t)EXAMPLE_1WIRE_GPIO) == 0;
    ulp_riscv_delay_us(420);
    return presence;
}

int main(void)
{
    ulp_riscv_gpio_init((gpio_num_t)EXAMPLE_1WIRE_GPIO);
    ulp_riscv_gpio_input_enable((gpio_num_t)EXAMPLE_1WIRE_GPIO);
    ulp_riscv_gpio_output_enable((gpio_num_t)EXAMPLE_1WIRE_GPIO);
    ulp_riscv_gpio_set_output_mode((gpio_num_t)EXAMPLE_1WIRE_GPIO, RTCIO_MODE_OUTPUT_OD);
    ulp_riscv_gpio_pullup((gpio_num_t)EXAMPLE_1WIRE_GPIO);
    ulp_riscv_gpio_pulldown_disable((gpio_num_t)EXAMPLE_1WIRE_GPIO);

    switch (state) {
    case SENSOR_CONVERSION_INIT:
        if (!ds18b20_reset_pulse()) {
            temp_reg_val = INT32_MIN;
            break;
        }
        ds18b20_write_byte(0xCC);
        ds18b20_write_byte(0x44);
        state = SENSOR_CONVERSION_READ;
        break;

    case SENSOR_CONVERSION_READ:
        if (!ds18b20_reset_pulse()) {
            temp_reg_val = INT32_MIN;
            state = SENSOR_CONVERSION_INIT;
            break;
        }
        ds18b20_write_byte(0xCC);
        ds18b20_write_byte(0xBE);

        const uint8_t temp_low_byte = ds18b20_read_byte();
        const uint8_t temp_high_byte = ds18b20_read_byte();
        temp_reg_val = (int16_t)(((uint16_t)temp_high_byte << 8) | temp_low_byte);
        state = SENSOR_CONVERSION_INIT;

        if (temp_reg_val > EXAMPLE_TEMP_LIMIT_X16) {
            ulp_riscv_wakeup_main_processor();
        }
        break;
    }

    /* ulp_riscv_halt() is called automatically when main exits. */
    return 0;
}
