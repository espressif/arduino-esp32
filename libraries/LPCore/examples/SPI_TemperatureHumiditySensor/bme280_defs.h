/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/* Subset of BME280 registers used by the LP SPI example. */

#define BME280_CHIP_ID_REG           0xD0
#define BME280_RESET_REG             0xE0
#define BME280_CTRL_HUM_REG          0xF2
#define BME280_HUM_OVERSAMPLING_BIT  0
#define BME280_HUM_OVERSAMPLING_1X   0x1
#define BME280_STATUS_REG            0xF3
#define BME280_MEASURING_BIT         3
#define BME280_CTRL_MEAS_REG         0xF4
#define BME280_MODE_BIT              0
#define BME280_MODE_FORCED           0x1
#define BME280_TEMP_OVERSAMPLING_BIT 5
#define BME280_TEMP_OVERSAMPLING_1X  0x1
#define BME280_TEMPERATURE_MSB_REG   0xFA
#define BME280_TRIM_PARAM_TEMP_1_REG 0x88
#define BME280_TRIM_PARAM_HUM_1_REG  0xA1
#define BME280_TRIM_PARAM_HUM_2_REG  0xE1
#define BME280_RESET_VAL             0xB6
#define BME280_CHIP_ID_VAL           0x60
