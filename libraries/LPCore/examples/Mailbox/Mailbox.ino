#include <Arduino.h>
#include "soc/soc_caps.h"

#if !SOC_LP_MAILBOX_SUPPORTED
#error "Mailbox requires the hardware LP mailbox (SOC_LP_MAILBOX_SUPPORTED: ESP32-P4 or ESP32-S31)."
#endif

#include "lp_core_image.h"
#include "esp_err.h"
#include "ulp_lp_core.h"
#include "mailbox_hp.h"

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
  int sum = 0;

  Serial.begin(115200);

  if (ulp_lp_core_load_binary(lp_core_image, lp_core_image_len) != ESP_OK) {
    halt("LP core load failed");
  }
  if (ulp_lp_core_run(&lp_cfg) != ESP_OK) {
    halt("LP core run failed");
  }

  esp_err_t err = mailbox_exchange(&sum);
  if (err != ESP_OK) {
    char message[64];
    snprintf(message, sizeof(message), "Mailbox exchange failed: %s", esp_err_to_name(err));
    halt(message);
  }
  Serial.println("LP Mailbox initialized successfully");
  Serial.printf("Final sum: %d\n", sum);
}

void loop() {}
