#include <Arduino.h>
#include "soc/soc_caps.h"

#if !defined(SOC_LP_CORE_SUPPORTED) || !SOC_LP_CORE_SUPPORTED \
    || !defined(SOC_TOUCH_SENSOR_SUPPORTED) || !SOC_TOUCH_SENSOR_SUPPORTED \
    || (SOC_TOUCH_SENSOR_VERSION != 3)
#error "TouchButton requires a target with an LP core and touch sensor version 3 (e.g. ESP32-P4 or ESP32-S31)."
#endif

#include "esp_bit_defs.h"
#include "esp_sleep.h"
#include "ulp_lp_core.h"
#include "driver/touch_sens.h"
#include "hal/touch_sensor_channel.h"
#include "lp_core_image.h"

LP_CORE_IMAGE_DECLARE();

static const int kChannelId = SOC_TOUCH_MIN_CHAN_ID;
#if SOC_TOUCH_MIN_CHAN_ID == 0
/* Channel 0 is GPIO6 on ESP32-S31. Function-Coreboard-1 v1.0 does not break it out on J2, and no J2 pin is a touch pad. */
static const int kPadGpio = TOUCH_PAD_NUM0_GPIO_NUM;
#elif SOC_TOUCH_MIN_CHAN_ID == 1
/* Channel 1 is GPIO2 on ESP32-P4. */
static const int kPadGpio = TOUCH_PAD_NUM1_GPIO_NUM;
#else
#error "Unsupported SOC_TOUCH_MIN_CHAN_ID; define kPadGpio for this target."
#endif

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static bool initTouch() {
  touch_sensor_sample_config_t sampleCfg[SOC_TOUCH_SAMPLE_CFG_NUM] = {
    TOUCH_SENSOR_V3_DEFAULT_SAMPLE_CONFIG2(3, 29, 8, 3),
    TOUCH_SENSOR_V3_DEFAULT_SAMPLE_CONFIG2(2, 88, 31, 7),
    TOUCH_SENSOR_V3_DEFAULT_SAMPLE_CONFIG2(3, 10, 31, 7),
  };
  touch_sensor_config_t sensCfg = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(SOC_TOUCH_SAMPLE_CFG_NUM, sampleCfg);
  touch_sensor_handle_t sens = NULL;
  touch_channel_handle_t chan = NULL;
  touch_channel_config_t chanCfg = {
    .active_thresh = {1000, 2500, 5000},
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

  if (touch_sensor_enable(sens) != ESP_OK) {
    halt("Touch enable failed; halting.");
  }
  for (int n = 0; n < 3; n++) {
    if (touch_sensor_trigger_oneshot_scanning(sens, 2000) != ESP_OK) {
      halt("Touch benchmark scan failed; halting.");
    }
  }
  if (touch_sensor_disable(sens) != ESP_OK) {
    halt("Touch disable failed; halting.");
  }

  uint32_t benchmark[SOC_TOUCH_SAMPLE_CFG_NUM] = {};
  if (touch_channel_read_data(chan, TOUCH_CHAN_DATA_TYPE_BENCHMARK, benchmark) != ESP_OK) {
    halt("Touch benchmark read failed; halting.");
  }
  touch_channel_config_t tuned = chanCfg;
  for (int j = 0; j < SOC_TOUCH_SAMPLE_CFG_NUM; j++) {
    tuned.active_thresh[j] = (uint32_t)(benchmark[j] * 0.015f);
  }
  if (touch_sensor_reconfig_channel(chan, &tuned) != ESP_OK) {
    halt("Touch channel reconfig failed; halting.");
  }

  if (touch_sensor_enable(sens) != ESP_OK || touch_sensor_start_continuous_scanning(sens) != ESP_OK) {
    halt("Touch scan start failed; halting.");
  }
  return true;
}

static bool loadCoprocessor() {
  ulp_lp_core_cfg_t cfg = {
    .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER,
    .lp_timer_sleep_duration_us = 50 * 1000,
  };
  if (ulp_lp_core_load_binary(lp_core_image, lp_core_image_len) != ESP_OK || ulp_lp_core_run(&cfg) != ESP_OK) {
    halt("LP core start failed; halting.");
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
    Serial.println("Not an LP-core wake, initializing touch");
    if (!initTouch() || !loadCoprocessor()) {
      halt("Touch init failed; halting.");
    }
  }
  sleepAfterTouch();
}

void loop() {}
