#include <Arduino.h>

#include "example_config.h"
#include "esp_bit_defs.h"
#include "esp_sleep.h"
#include "soc/soc_caps.h"
#include "ulp_common.h"
#include "ulp_riscv.h"
#include "ulp_riscv_image.h"

#if !defined(SOC_RISCV_COPROC_SUPPORTED) || !SOC_RISCV_COPROC_SUPPORTED
#error "LPPrint requires the ESP32-S2 or ESP32-S3 ULP RISC-V coprocessor."
#endif

ULP_RISCV_IMAGE_DECLARE();

/* Launches the ULP. The program then loops on its own and prints once per second. */
static constexpr uint32_t WAKE_PERIOD_US = 20000;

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
  if (ulp_set_wakeup_period(0, WAKE_PERIOD_US) != ESP_OK) {
    halt("ULP wakeup period failed; halting.");
  }
  if (ulp_riscv_run() != ESP_OK) {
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
    load_ulp_program();
  } else {
    Serial.println("ULP-RISC-V woke up the main CPU!");
  }

  Serial.printf("ULP UART TX is GPIO%d\n", EXAMPLE_UART_TX_PIN);
  Serial.printf("ULP UART baud rate is %d\n", CONFIG_ULP_RISCV_UART_BAUDRATE);
  Serial.println("Entering deep sleep");
  Serial.flush();
  delay(100);

  /* The bit-banged pad has to stay powered while the main CPU sleeps. */
  if (esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON) != ESP_OK) {
    halt("RTC power configuration failed; halting.");
  }
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}
