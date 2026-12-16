#include <Arduino.h>

#include "esp_bit_defs.h"
#include "esp_sleep.h"
#include "example_config.h"
#include "soc/soc_caps.h"
#include "ulp_common.h"
#include "ulp_riscv.h"
#include "ulp_riscv_image.h"

#if !defined(SOC_RISCV_COPROC_SUPPORTED) || !SOC_RISCV_COPROC_SUPPORTED || !defined(SOC_CPU_CORES_NUM) || (SOC_CPU_CORES_NUM != 1)
#error "DS18B20 requires the ESP32-S2 ULP RISC-V coprocessor."
#endif

ULP_RISCV_IMAGE_DECLARE();

/* 12-bit DS18B20 conversion time. One period starts the conversion. The next period reads it. */
static constexpr uint32_t WAKE_PERIOD_US = 750000;

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static void print_temperature(int32_t raw)
{
  const char *sign = "";
  int32_t magnitude = raw;
  if (magnitude < 0) {
    sign = "-";
    magnitude = -magnitude;
  }
  Serial.printf("ULP-RISC-V read temperature is %s%ld.%04ld\n", sign, (long)(magnitude / 16), (long)((magnitude % 16) * 625));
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
    Serial.printf("DS18B20 DQ is GPIO%d. Wake above 32.5 C\n", EXAMPLE_1WIRE_GPIO);
    load_ulp_program();
  } else {
    Serial.println("ULP-RISC-V woke up the main CPU, temperature is above set limit!");
    print_temperature((int32_t)ulp_temp_reg_val);
  }

  Serial.println("Entering deep sleep");
  Serial.flush();
  delay(100);

  if (esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON) != ESP_OK) {
    halt("RTC power configuration failed; halting.");
  }
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}
