#include <Arduino.h>
#include "soc/soc_caps.h"

#if !defined(SOC_LP_CORE_SUPPORTED) || !SOC_LP_CORE_SUPPORTED
#error "Periodic requires a target with an LP core (SOC_LP_CORE_SUPPORTED, e.g. ESP32-P4, ESP32-C5, ESP32-C6, or ESP32-S31)."
#endif

#include "lp_core_image.h"
#include "esp_sleep.h"
#include "ulp_lp_core.h"

LP_CORE_IMAGE_DECLARE();

static ulp_lp_core_cfg_t lp_cfg = {
  .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER, .lp_timer_sleep_duration_us = 2000000, /* 2 s deep-sleep period */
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

  if (ulp_wake) {
    /* Pause the LP timer while the main CPU is awake so the count increases once per wake. */
    ulp_lp_core_stop();
  }

  Serial.begin(115200);

  if (!ulp_wake) {
    Serial.println("Not a ULP wakeup, initializing periodic timer!");
    if (ulp_lp_core_load_binary(lp_core_image, lp_core_image_len) != ESP_OK) {
      halt("LP core load failed; halting.");
    }
  } else {
    Serial.println("ULP woke up the main CPU!");
    /* ulp_lp_timer_intr_count is lp_timer_intr_count in arduino_ulp_lp_code.h. */
    Serial.printf("ULP periodic wake count: %lu\n", (unsigned long)ulp_lp_timer_intr_count);
  }

  Serial.println("Entering deep sleep\n");
  Serial.flush();

  if (ulp_lp_core_run(&lp_cfg) != ESP_OK) {
    halt("LP core run failed; halting.");
  }
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}
