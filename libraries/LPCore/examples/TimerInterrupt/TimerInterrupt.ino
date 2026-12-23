#include <Arduino.h>
#include "soc/soc_caps.h"

#if !defined(SOC_LP_CORE_SUPPORTED) || !SOC_LP_CORE_SUPPORTED
#error "TimerInterrupt requires a target with an LP core (SOC_LP_CORE_SUPPORTED, e.g. ESP32-P4, ESP32-C5, ESP32-C6, or ESP32-S31)."
#endif

#include "lp_core_image.h"
#include "ulp_lp_core.h"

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
  Serial.begin(115200);

  if (ulp_lp_core_load_binary(lp_core_image, lp_core_image_len) != ESP_OK) {
    halt("LP core load failed");
  }
  if (ulp_lp_core_run(&lp_cfg) != ESP_OK) {
    halt("LP core run failed");
  }
  Serial.println("LP core loaded. The LP timer interrupt increments a shared counter.");
}

void loop() {
  static uint32_t printed = 0;
  /* ulp_lp_timer_intr_count is lp_timer_intr_count in arduino_ulp_lp_code.h. */
  uint32_t count = ulp_lp_timer_intr_count;
  if (count != printed) {
    printed = count;
    Serial.printf("Interrupt count: %lu\n", (unsigned long)count);
  }
  delay(100);
}
