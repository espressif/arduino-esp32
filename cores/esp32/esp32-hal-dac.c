/*
 * SPDX-FileCopyrightText: 2019-2023 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp32-hal-dac.h"

#if SOC_DAC_SUPPORTED
#include "esp32-hal.h"
#include "esp32-hal-periman.h"
#include "esp_idf_version.h"
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
#include "hal/dac_periph.h"
#else
#include "soc/dac_periph.h"
#endif
#include "driver/dac_oneshot.h"

static uint8_t dac_resolution = 8;

static int8_t dacPinToChannel(uint8_t pin) {
  for (uint8_t i = 0; i < SOC_DAC_CHAN_NUM; i++) {
    if (dac_periph_signal.dac_channel_io_num[i] == pin) {
      return (int8_t)i;
    }
  }
  return -1;
}

static bool dacDetachBus(void *bus) {
  esp_err_t err = dac_oneshot_del_channel((dac_oneshot_handle_t)bus);
  if (err != ESP_OK) {
    log_e("dac_oneshot_del_channel failed with error: %d", err);
    return false;
  }
  return true;
}

void __dacWriteResolution(uint8_t bits) {
  if (bits == 0 || bits > 16) {
    log_e("DAC resolution must be between 1 and 16 bits");
    return;
  }
  dac_resolution = bits;
}

bool __dacWrite(uint8_t pin, uint16_t value) {
  esp_err_t err = ESP_OK;
  int8_t chan_idx = dacPinToChannel(pin);
  if (chan_idx < 0) {
    log_e("pin %u is not a DAC pin", pin);
    return false;  //not dac pin
  }

  dac_oneshot_handle_t bus = (dac_oneshot_handle_t)perimanGetPinBus(pin, ESP32_BUS_TYPE_DAC_ONESHOT);
  if (bus == NULL) {
    perimanSetBusDeinit(ESP32_BUS_TYPE_DAC_ONESHOT, dacDetachBus);
    if (!perimanClearPinBus(pin)) {
      return false;
    }
    dac_channel_t channel = (dac_channel_t)chan_idx;
    dac_oneshot_config_t config = {.chan_id = channel};
    err = dac_oneshot_new_channel(&config, &bus);
    if (err != ESP_OK) {
      log_e("dac_oneshot_new_channel failed with error: %d", err);
      return false;
    }
    if (!perimanSetPinBus(pin, ESP32_BUS_TYPE_DAC_ONESHOT, (void *)bus, -1, channel)) {
      dacDetachBus((void *)bus);
      return false;
    }
  }

  uint32_t input_max = (1UL << dac_resolution) - 1UL;
  uint32_t clamped = value;
  if (clamped > input_max) {
    log_w("DAC value %u exceeds %u-bit max (%lu), clamping to %lu", value, dac_resolution, (unsigned long)input_max, (unsigned long)input_max);
    clamped = input_max;
  }
  uint16_t dac_value;
  if (dac_resolution == SOC_DAC_RESOLUTION) {
    dac_value = (uint16_t)clamped;
  } else {
    uint32_t hw_max = (1UL << SOC_DAC_RESOLUTION) - 1UL;
    dac_value = (uint16_t)((clamped * hw_max) / input_max);
  }

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 1, 2) || defined(SOC_DAC_ONESHOT_CLKS) || SOC_DAC_RESOLUTION > 8
  err = dac_oneshot_output_code(bus, dac_value);
  if (err != ESP_OK) {
    log_e("dac_oneshot_output_code failed with error: %d", err);
    return false;
  }
#else
  err = dac_oneshot_output_voltage(bus, (uint8_t)dac_value);
  if (err != ESP_OK) {
    log_e("dac_oneshot_output_voltage failed with error: %d", err);
    return false;
  }
#endif
  return true;
}

bool __dacDisable(uint8_t pin) {
  if (dacPinToChannel(pin) < 0) {
    log_e("pin %u is not a DAC pin", pin);
    return false;  //not dac pin
  }
  void *bus = perimanGetPinBus(pin, ESP32_BUS_TYPE_DAC_ONESHOT);
  if (bus != NULL) {
    // will call dacDetachBus
    return perimanClearPinBus(pin);
  } else {
    log_e("pin %u is not attached to DAC", pin);
  }
  return false;
}

extern bool dacWrite(uint8_t pin, uint16_t value) __attribute__((weak, alias("__dacWrite")));
extern bool dacDisable(uint8_t pin) __attribute__((weak, alias("__dacDisable")));
extern void dacWriteResolution(uint8_t bits) __attribute__((weak, alias("__dacWriteResolution")));

#endif
