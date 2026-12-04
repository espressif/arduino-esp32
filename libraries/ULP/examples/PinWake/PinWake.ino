#include <Arduino.h>

#include "esp_bit_defs.h"
#include "esp_sleep.h"
#include "driver/gpio.h"
#include "soc/soc_caps.h"
#include "ulp_riscv.h"
#include "ulp_riscv_image.h"

#if !defined(SOC_RISCV_COPROC_SUPPORTED) || !SOC_RISCV_COPROC_SUPPORTED
#error "PinWake requires the ESP32-S2 or ESP32-S3 ULP RISC-V coprocessor."
#endif

ULP_RISCV_IMAGE_DECLARE();

static constexpr gpio_num_t WAKEUP_PIN = GPIO_NUM_0;

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static void wakeup_gpio_init()
{
  gpio_config_t config = {
    .pin_bit_mask = 1ULL << WAKEUP_PIN,
    .mode = GPIO_MODE_INPUT,
    .pull_up_en = GPIO_PULLUP_ENABLE,
    .pull_down_en = GPIO_PULLDOWN_DISABLE,
    .intr_type = GPIO_INTR_DISABLE,
  };
  if (gpio_config(&config) != ESP_OK) {
    halt("GPIO configuration failed; halting.");
  }
  if (gpio_wakeup_enable(WAKEUP_PIN, GPIO_INTR_LOW_LEVEL) != ESP_OK) {
    halt("GPIO wakeup enable failed; halting.");
  }
  if (gpio_hold_en(WAKEUP_PIN) != ESP_OK) {
    halt("GPIO hold enable failed; halting.");
  }
}

static void load_ulp_program()
{
  if (ulp_riscv_load_binary(ulp_riscv_image, ulp_riscv_image_len) != ESP_OK) {
    halt("ULP-RISC-V load failed; halting.");
  }

  ulp_riscv_cfg_t config = {
    .wakeup_source = ULP_RISCV_WAKEUP_SOURCE_GPIO,
  };
  if (ulp_riscv_config_and_run(&config) != ESP_OK) {
    halt("ULP-RISC-V run failed; halting.");
  }
}

void setup()
{
  const uint32_t wakeup_causes = esp_sleep_get_wakeup_causes();
  const bool ulp_wakeup = (wakeup_causes & BIT(ESP_SLEEP_WAKEUP_ULP)) != 0;

  Serial.begin(115200);

  if (!ulp_wakeup) {
    Serial.println("Not a ULP-RISC-V wakeup, initializing it!");
    wakeup_gpio_init();
    load_ulp_program();
  } else {
    Serial.println("ULP-RISC-V woke up the main CPU!");
  }

  Serial.println("Entering deep sleep");
  Serial.flush();
  delay(100);

  /* RTC peripherals must remain powered to detect the GPIO transition. */
  if (esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON) != ESP_OK) {
    halt("RTC power configuration failed; halting.");
  }
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}
