#include <Arduino.h>
#include "soc/soc_caps.h"

#if !defined(SOC_RISCV_COPROC_SUPPORTED) || !SOC_RISCV_COPROC_SUPPORTED \
    || !defined(SOC_TOUCH_SENSOR_SUPPORTED) || !SOC_TOUCH_SENSOR_SUPPORTED \
    || (SOC_TOUCH_SENSOR_VERSION != 2)
#error "TouchButton_S2_S3 requires the ESP32-S2 or ESP32-S3."
#else

#include "driver/touch_sens.h"
#include "esp_bit_defs.h"
#include "esp_sleep.h"
#include "hal/touch_sensor_channel.h"
#include "ulp_riscv.h"
#include "ulp_riscv_image.h"

ULP_RISCV_IMAGE_DECLARE();

static const int kChannelId = SOC_TOUCH_MIN_CHAN_ID;
/* Channel 1 is GPIO1. Channel 0 is the internal denoise pad. */
static const int kPadGpio = TOUCH_PAD_NUM1_GPIO_NUM;

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static bool initTouch() {
  touch_sensor_sample_config_t sampleCfg[SOC_TOUCH_SAMPLE_CFG_NUM] = {
    TOUCH_SENSOR_V2_DEFAULT_SAMPLE_CONFIG(500, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_2V2),
  };
  touch_sensor_config_t sensCfg = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(SOC_TOUCH_SAMPLE_CFG_NUM, sampleCfg);
  touch_sensor_handle_t sens = NULL;
  touch_channel_handle_t chan = NULL;
  touch_channel_config_t chanCfg = {
    .active_thresh = {2000},
    .charge_speed = TOUCH_CHARGE_SPEED_7,
    .init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT,
  };

  if (touch_sensor_new_controller(&sensCfg, &sens) != ESP_OK) {
    halt("Touch controller init failed; halting.");
  }
  if (touch_sensor_new_channel(sens, kChannelId, &chanCfg, &chan) != ESP_OK) {
    halt("Touch channel init failed; halting.");
  }
  Serial.printf("Touch channel %d on GPIO%d\n", kChannelId, kPadGpio);
  touch_sensor_filter_config_t filterCfg = TOUCH_SENSOR_DEFAULT_FILTER_CONFIG();
  if (touch_sensor_config_filter(sens, &filterCfg) != ESP_OK) {
    halt("Touch filter config failed; halting.");
  }
  if (touch_sensor_enable(sens) != ESP_OK || touch_sensor_start_continuous_scanning(sens) != ESP_OK) {
    halt("Touch scan start failed; halting.");
  }
  return true;
}

static bool loadCoprocessor() {
  if (ulp_riscv_load_binary(ulp_riscv_image, ulp_riscv_image_len) != ESP_OK) {
    halt("ULP-RISC-V load failed; halting.");
  }
  if (ulp_set_wakeup_period(0, 50 * 1000) != ESP_OK) {
    halt("ULP wakeup period failed; halting.");
  }
  if (ulp_riscv_run() != ESP_OK) {
    halt("ULP-RISC-V run failed; halting.");
  }
  return true;
}

static void sleepAfterTouch() {
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  Serial.println("Entering deep sleep");
  Serial.flush();
  esp_deep_sleep_start();
}

void setup() {
  uint32_t causes = esp_sleep_get_wakeup_causes();
  bool ulpWake = (causes & BIT(ESP_SLEEP_WAKEUP_ULP)) != 0;

  Serial.begin(115200);

  if (ulpWake) {
    ulp_touch_data = 0;
    Serial.printf("Woke from touch on GPIO%d\n", kPadGpio);
  } else {
    Serial.println("Not a ULP wake, initializing touch");
    if (!initTouch() || !loadCoprocessor()) {
      halt("Touch init failed; halting.");
    }
  }
  sleepAfterTouch();
}

void loop() {}

#endif
