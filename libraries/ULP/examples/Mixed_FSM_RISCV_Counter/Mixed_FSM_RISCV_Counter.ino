#include <Arduino.h>

#include "soc/soc_caps.h"

#if !defined(SOC_RISCV_COPROC_SUPPORTED) || !SOC_RISCV_COPROC_SUPPORTED
#error "Mixed_FSM_RISCV_Counter requires the ESP32-S2 or ESP32-S3."
#else

#include "esp_sleep.h"
#if CONFIG_IDF_TARGET_ESP32S2
#include "esp32s2/ulp.h"
#elif CONFIG_IDF_TARGET_ESP32S3
#include "esp32s3/ulp.h"
#endif
#include "ulp_riscv.h"
#include "ulp_fsm_image.h"
#include "ulp_riscv_image.h"

ULP_FSM_IMAGE_DECLARE();
ULP_RISCV_IMAGE_DECLARE();

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static void sleep_until_ulp()
{
  esp_light_sleep_start();
  const uint32_t wakeup_causes = esp_sleep_get_wakeup_causes();
  Serial.println((wakeup_causes & (1U << ESP_SLEEP_WAKEUP_ULP)) ? "HP core woken up by: ULP" : "HP core woken up by: other");
}

void setup()
{
  Serial.begin(115200);
  Serial.println("Mixed FSM and RISC-V counter");

  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }

  Serial.println("Step 1: Starting ULP FSM to count from 0 to 100...");
  Serial.flush();
  if (ulp_load_binary(0, ulp_fsm_image, ulp_fsm_image_len / sizeof(uint32_t)) != ESP_OK) {
    halt("ULP FSM load failed; halting.");
  }
  if (ulp_set_wakeup_period(0, 10000) != ESP_OK) {
    halt("ULP FSM wakeup period failed; halting.");
  }
  /* ulp_entry is the program label. ulp_run() takes that address as a 32-bit word offset. */
  if (ulp_run(&ulp_entry - RTC_SLOW_MEM) != ESP_OK) {
    halt("ULP FSM run failed; halting.");
  }
  sleep_until_ulp();
  ulp_timer_stop();
  const uint32_t fsm_final_count = ulp_fsm_counter & UINT16_MAX;
  Serial.printf("ULP FSM completed. Counter value: %lu\n", (unsigned long)fsm_final_count);
  delay(100);

  Serial.println("Step 2: Starting ULP RISC-V to count from 100 to 500...");
  Serial.flush();
  if (ulp_riscv_load_binary(ulp_riscv_image, ulp_riscv_image_len) != ESP_OK) {
    halt("ULP-RISC-V load failed; halting.");
  }
  /* The load replaces the FSM image. Copy the saved count before starting the RISC-V ULP. */
  ulp_riscv_counter = fsm_final_count;
  if (ulp_set_wakeup_period(0, 1000) != ESP_OK) {
    halt("ULP-RISC-V wakeup period failed; halting.");
  }
  if (ulp_riscv_run() != ESP_OK) {
    halt("ULP-RISC-V run failed; halting.");
  }
  sleep_until_ulp();
  ulp_riscv_timer_stop();
  const uint32_t riscv_final_count = ulp_riscv_counter;
  Serial.printf("ULP RISC-V completed. Counter value: %lu\n", (unsigned long)riscv_final_count);

  Serial.println("Step 3: Main CPU counting from 500 to 1500...");
  uint32_t counter = riscv_final_count;
  while (counter < 1500) {
    counter++;
  }
  Serial.printf("Main CPU completed. Final counter value: %lu\n", (unsigned long)counter);
}

void loop() {}

#endif
