/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IS_ULP_COCPU
#error "arduino_ulp_lp_code.h is the coprocessor program. Do not include it from the sketch."
#endif
#include <stdint.h>
#include <stdbool.h>
#include "ulp_lp_core_i2c.h"
#include "ulp_lp_core_utils.h"
#include "bh1750_defs.h"

#define LP_I2C_TRANS_TIMEOUT_CYCLES 5000
#define LP_I2C_TRANS_WAIT_FOREVER   -1

#define LUX_THRESHOLD_LOW           5
#define LUX_THRESHOLD_HIGH          1000
/* Continuous high-resolution mode. The data register stays 0 until this measurement finishes. */
#define BH1750_H_RES_MEASURE_US     180000

/* lux is ulp_lux in the sketch. The flags stay in the LP image.
 * threshold_state is 0 in range, 1 below 5 lux, and 2 above 1000 lux. */
static uint32_t sensor_on = 0;
static uint32_t res_update_done = 0;
static uint32_t threshold_state = 0;
volatile uint32_t lux = 0;

static void bh1750_read(void) {
  uint8_t data_rd[2];
  esp_err_t ret = lp_core_i2c_master_read_from_device(
    LP_I2C_NUM_0, BH1750_I2C_ADDR, data_rd, sizeof(data_rd), LP_I2C_TRANS_TIMEOUT_CYCLES
  );
  if (ret != ESP_OK) {
    /* Skip this round of calculation and retry on the next iteration. */
    return;
  }

  /* Calculate light intensity value in lux. */
  uint16_t level = (uint16_t)((data_rd[0] << 8) | data_rd[1]);
  lux = (level * 10U) / 12U;

  /* Wake once when the reading enters the low or high side. Staying there
   * does not wake again. Returning to range arms the next crossing. */
  uint32_t next_state = 0;
  if (lux < LUX_THRESHOLD_LOW) {
    next_state = 1;
  } else if (lux > LUX_THRESHOLD_HIGH) {
    next_state = 2;
  }
  if (next_state != 0 && next_state != threshold_state) {
    ulp_lp_core_wakeup_main_processor();
  }
  threshold_state = next_state;
}

int main(void) {
  uint8_t data_wr = 0;
  esp_err_t ret = ESP_OK;

  while (1) {
    if (!sensor_on) {
      data_wr = BH1750_POWER_ON;
      ret = lp_core_i2c_master_write_to_device(
        LP_I2C_NUM_0, BH1750_I2C_ADDR, &data_wr, sizeof(data_wr), LP_I2C_TRANS_WAIT_FOREVER
      );
      if (ret != ESP_OK) {
        continue;
      }
      sensor_on = 1;
    }

    if (!res_update_done) {
      data_wr = EXAMPLE_RES_MODE;
      ret = lp_core_i2c_master_write_to_device(
        LP_I2C_NUM_0, BH1750_I2C_ADDR, &data_wr, sizeof(data_wr), LP_I2C_TRANS_WAIT_FOREVER
      );
      if (ret != ESP_OK) {
        continue;
      }
      res_update_done = 1;
      ulp_lp_core_delay_us(BH1750_H_RES_MEASURE_US);
    }

    bh1750_read();
  }

  return 0;
}
