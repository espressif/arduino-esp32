#include <Arduino.h>
#include "soc/soc_caps.h"

#if !defined(CONFIG_IDF_TARGET_ESP32) \
    || !defined(SOC_TOUCH_SENSOR_SUPPORTED) || !SOC_TOUCH_SENSOR_SUPPORTED \
    || (SOC_TOUCH_SENSOR_VERSION != 1)
#error "TouchButton_ESP32 requires the original ESP32: FSM ULP and touch version 1."
#else

#include "driver/touch_sens.h"
#include "esp32/ulp.h"
#include "esp_bit_defs.h"
#include "esp_sleep.h"
#include "hal/touch_sensor_channel.h"
#include "ulp_fsm_image.h"

ULP_FSM_IMAGE_DECLARE();

#define TOUCH_DROP 1000U

static const int kChannelId = SOC_TOUCH_MIN_CHAN_ID;
/* Channel 0 is GPIO4. */
static const int kPadGpio = TOUCH_PAD_NUM0_GPIO_NUM;

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static bool initTouch(uint32_t *baseline) {
  touch_sensor_sample_config_t sampleCfg[SOC_TOUCH_SAMPLE_CFG_NUM] = {
    TOUCH_SENSOR_V1_DEFAULT_SAMPLE_CONFIG(5.0, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_1V7),
  };
  touch_sensor_config_t sensCfg = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(SOC_TOUCH_SAMPLE_CFG_NUM, sampleCfg);
  touch_sensor_handle_t sens = NULL;
  touch_channel_handle_t chan = NULL;
  touch_channel_config_t chanCfg = {
    .abs_active_thresh = {TOUCH_DROP},
    .charge_speed = TOUCH_CHARGE_SPEED_7,
    .init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT,
    .group = TOUCH_CHAN_TRIG_GROUP_BOTH,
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
      halt("Touch baseline scan failed; halting.");
    }
  }
  uint32_t raw = 0;
  if (touch_channel_read_data(chan, TOUCH_CHAN_DATA_TYPE_RAW, &raw) != ESP_OK) {
    halt("Touch baseline read failed; halting.");
  }
  if (raw <= TOUCH_DROP) {
    halt("Touch baseline is too low; halting.");
  }
  if (touch_sensor_start_continuous_scanning(sens) != ESP_OK) {
    halt("Touch scan start failed; halting.");
  }
  *baseline = raw;
  return true;
}

static bool loadCoprocessor(uint32_t baseline) {
  if (ulp_load_binary(0, ulp_fsm_image, ulp_fsm_image_len / sizeof(uint32_t)) != ESP_OK) {
    halt("ULP FSM load failed; halting.");
  }
  /* ulp_load_binary() clears the FSM variables. Store the threshold before the coprocessor starts. */
  ulp_threshold = baseline - TOUCH_DROP;
  if (ulp_set_wakeup_period(0, 50 * 1000) != ESP_OK) {
    halt("ULP wakeup period failed; halting.");
  }
  if (ulp_run(&ulp_entry - RTC_SLOW_MEM) != ESP_OK) {
    halt("ULP FSM run failed; halting.");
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
    uint32_t baseline = 0;
    if (!initTouch(&baseline) || !loadCoprocessor(baseline)) {
      halt("Touch init failed; halting.");
    }
  }
  sleepAfterTouch();
}

void loop() {}

#endif
