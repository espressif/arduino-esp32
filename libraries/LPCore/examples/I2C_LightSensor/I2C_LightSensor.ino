#include <Arduino.h>
#include "soc/soc_caps.h"

#if !defined(SOC_LP_CORE_SUPPORTED) || !SOC_LP_CORE_SUPPORTED
#error "I2C_LightSensor requires a target with an LP core (SOC_LP_CORE_SUPPORTED, e.g. ESP32-P4, ESP32-C5, ESP32-C6, or ESP32-S31)."
#endif

#include "lp_core_image.h"
#include "esp_err.h"
#include "esp_sleep.h"
#include "ulp_lp_core.h"
#include "lp_core_i2c.h"

LP_CORE_IMAGE_DECLARE();

static ulp_lp_core_cfg_t lp_cfg = {
  .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU,
};

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

void setup() {
  uint32_t causes = esp_sleep_get_wakeup_causes();
  bool ulp_wake = (causes & BIT(ESP_SLEEP_WAKEUP_ULP)) != 0;

  Serial.begin(115200);

  if (ulp_wake) {
    Serial.println("LP core woke up the main CPU");
    Serial.printf("Lux = %lu\n", (unsigned long)ulp_lux);
  } else {
    Serial.printf("Not an LP core wakeup. Causes = 0x%lx\n", (unsigned long)causes);
    Serial.println("Initializing LP I2C...");

    lp_core_i2c_cfg_t i2c_cfg = LP_CORE_I2C_DEFAULT_CONFIG();
#if CONFIG_IDF_TARGET_ESP32S31
    /* GPIO2 and GPIO3 are on header J2 of the S31 Function-Coreboard-1. */
    i2c_cfg.i2c_pin_cfg.sda_io_num = GPIO_NUM_2;
    i2c_cfg.i2c_pin_cfg.scl_io_num = GPIO_NUM_3;
#endif
    esp_err_t ret = lp_core_i2c_master_init(LP_I2C_NUM_0, &i2c_cfg);
    if (ret != ESP_OK) {
      char message[80];
      snprintf(message, sizeof(message), "LP I2C init failed (%s); halting.", esp_err_to_name(ret));
      halt(message);
    }
    Serial.printf("LP I2C initialized (SDA=GPIO_%d, SCL=GPIO_%d)\n", (int)i2c_cfg.i2c_pin_cfg.sda_io_num, (int)i2c_cfg.i2c_pin_cfg.scl_io_num);

    ret = ulp_lp_core_load_binary(lp_core_image, lp_core_image_len);
    if (ret != ESP_OK) {
      char message[80];
      snprintf(message, sizeof(message), "LP core load failed (%s); halting.", esp_err_to_name(ret));
      halt(message);
    }

    ret = ulp_lp_core_run(&lp_cfg);
    if (ret != ESP_OK) {
      char message[80];
      snprintf(message, sizeof(message), "LP core run failed (%s); halting.", esp_err_to_name(ret));
      halt(message);
    }
    Serial.println("LP core loaded and running");
  }

  Serial.println("Entering deep sleep...\n");
  Serial.flush();

  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}
