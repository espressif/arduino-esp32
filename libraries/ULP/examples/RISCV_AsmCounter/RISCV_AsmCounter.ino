#include <Arduino.h>

#include "esp_bit_defs.h"
#include "esp_sleep.h"
#include "soc/soc_caps.h"
#include "ulp_common.h"
#include "ulp_riscv.h"
#include "ulp_riscv_image.h"

#if !defined(SOC_RISCV_COPROC_SUPPORTED) || !SOC_RISCV_COPROC_SUPPORTED
#error "RISCV_AsmCounter requires the ESP32-S2 or ESP32-S3 ULP RISC-V coprocessor."
#endif

ULP_RISCV_IMAGE_DECLARE();

static constexpr uint32_t WAKE_PERIOD_US = 2000000;

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static void load_ulp_program()
{
  if (ulp_riscv_load_binary(ulp_riscv_image, ulp_riscv_image_len) != ESP_OK) {
    halt("ULP-RISC-V load failed; halting.");
  }
}

static void start_ulp_timer()
{
  if (ulp_set_wakeup_period(0, WAKE_PERIOD_US) != ESP_OK) {
    halt("ULP wakeup period failed; halting.");
  }

  /*
   * On the ESP32-S3 and ESP32-S2, ulp_riscv_run() runs main() once while it selects the RISC-V coprocessor.
   * Deep sleep clears that wakeup, then the timer runs main() again.
   * Put the counter back so the printed value increases by 1.
   */
  const uint32_t seen = ulp_wake_count;
  if (ulp_riscv_run() != ESP_OK) {
    halt("ULP-RISC-V run failed; halting.");
  }
  const uint32_t deadline = millis() + 50;
  while ((int32_t)(deadline - millis()) > 0 && ulp_wake_count == seen) {
    delay(1);
  }
  if (ulp_wake_count != seen) {
    ulp_wake_count = seen;
  }
}

void setup()
{
  const uint32_t wakeup_causes = esp_sleep_get_wakeup_causes();
  const bool ulp_wakeup = (wakeup_causes & BIT(ESP_SLEEP_WAKEUP_ULP)) != 0;

  if (ulp_wakeup) {
    /* Pause the ULP timer while the main CPU is awake so the count increases once per wake. */
    ulp_riscv_timer_stop();
  }

  Serial.begin(115200);

  if (!ulp_wakeup) {
    Serial.println("Not a ULP-RISC-V wakeup, initializing assembly counter!");
    load_ulp_program();
  } else {
    Serial.println("ULP-RISC-V woke up the main CPU!");
    /* ulp_wake_count is wake_count in arduino_ulp_lp_code.h. */
    Serial.printf("ULP assembly wake count: %lu\n", (unsigned long)ulp_wake_count);
  }

  Serial.println("Entering deep sleep");
  Serial.flush();
  delay(100);

  start_ulp_timer();
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}
