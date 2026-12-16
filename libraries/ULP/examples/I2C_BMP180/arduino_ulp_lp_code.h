/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the ULP RISC-V program. Do not include it from the sketch."
#endif

#include <stdint.h>
#include "ulp_riscv_i2c_ulp_core.h"
#include "ulp_riscv_utils.h"

#include "bmp180_defs.h"

/* The sketch reads these as ulp_ut_data and ulp_up_data. ut_data is 32 bits so the export is one word. */
int32_t ut_data = 0;
int32_t up_data = 0;
int32_t ut_threshold = EXAMPLE_UT_THRESHOLD;
int32_t up_threshold = EXAMPLE_UP_THRESHOLD;
oss_mode_t oss_mode = EXAMPLE_OSS_MODE;

static void bmp180_read16(uint16_t *data_out, uint32_t reg_msb, uint32_t reg_lsb)
{
    uint8_t data_rd = 0;
    *data_out = 0;

    ulp_riscv_i2c_master_set_slave_reg_addr(reg_msb);
    ulp_riscv_i2c_master_read_from_device(&data_rd, 1);
    *data_out |= (uint16_t)(data_rd << 8);
    ulp_riscv_i2c_master_set_slave_reg_addr(reg_lsb);
    data_rd = 0;
    ulp_riscv_i2c_master_read_from_device(&data_rd, 1);
    *data_out |= (uint16_t)data_rd;
}

static void bmp180_read_ut_data(int32_t *reading)
{
    ulp_riscv_i2c_master_set_slave_reg_addr(BMP180_SENSOR_REG_ADDR_CTRL_REG);
    uint8_t cmd = BMP180_SENSOR_CMD_READ_TEMPERATURE;
    ulp_riscv_i2c_master_write_to_device(&cmd, 1);

    /* The conversion needs at least 4.5 ms. */
    ulp_riscv_delay_us(5000);

    uint16_t raw = 0;
    bmp180_read16(&raw, BMP180_SENSOR_REG_ADDR_SENSOR_DATA_MSB, BMP180_SENSOR_REG_ADDR_SENSOR_DATA_LSB);
    *reading = (int16_t)raw;
}

static void bmp180_read_up_data(int32_t *reading, oss_mode_t mode)
{
    uint8_t cmd = BMP180_SENSOR_CMD_READ_PRESSURE_OSS_0;
    uint32_t wait_us = 5000;
    switch (mode) {
    case OSS_1:
        cmd = BMP180_SENSOR_CMD_READ_PRESSURE_OSS_1;
        wait_us = 8000;
        break;
    case OSS_2:
        cmd = BMP180_SENSOR_CMD_READ_PRESSURE_OSS_2;
        wait_us = 14000;
        break;
    case OSS_3:
        cmd = BMP180_SENSOR_CMD_READ_PRESSURE_OSS_3;
        wait_us = 26000;
        break;
    case OSS_0:
    default:
        break;
    }

    ulp_riscv_i2c_master_set_slave_reg_addr(BMP180_SENSOR_REG_ADDR_CTRL_REG);
    ulp_riscv_i2c_master_write_to_device(&cmd, 1);
    ulp_riscv_delay_us(wait_us);

    uint16_t press_high = 0;
    uint8_t press_low = 0;
    bmp180_read16(&press_high, BMP180_SENSOR_REG_ADDR_SENSOR_DATA_MSB, BMP180_SENSOR_REG_ADDR_SENSOR_DATA_LSB);
    ulp_riscv_i2c_master_set_slave_reg_addr(BMP180_SENSOR_REG_ADDR_SENSOR_DATA_XLSB);
    ulp_riscv_i2c_master_read_from_device(&press_low, 1);
    *reading = (int32_t)((((uint32_t)press_high << 8) + (uint32_t)press_low) >> (8 - mode));
}

int main(void)
{
    bmp180_read_ut_data(&ut_data);
    bmp180_read_up_data(&up_data, oss_mode);

    if ((ut_data > ut_threshold) || (up_data > up_threshold)) {
        ulp_riscv_wakeup_main_processor();
    }

    /* ulp_riscv_halt() is called automatically when main exits. */
    return 0;
}
