/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

#include "hal/adc_types.h"

/* ADC1 channel 0 is GPIO1 on both ESP32-S2 and ESP32-S3. */
#define EXAMPLE_ADC_CHANNEL ADC_CHANNEL_0
#define EXAMPLE_ADC_UNIT    ADC_UNIT_1
#define EXAMPLE_ADC_ATTEN   ADC_ATTEN_DB_12
#define EXAMPLE_ADC_WIDTH   ADC_BITWIDTH_DEFAULT

/* Raw count. S2 full scale is 8191 (13-bit). S3 full scale is 4095 (12-bit). */
#define EXAMPLE_ADC_THRESHOLD 2000
