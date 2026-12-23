#include <Arduino.h>
#include "soc/soc_caps.h"

#if !defined(SOC_LP_CORE_SUPPORTED) || !SOC_LP_CORE_SUPPORTED
#error "LPPrint requires a target with an LP core (SOC_LP_CORE_SUPPORTED, e.g. ESP32-P4, ESP32-C5, ESP32-C6, or ESP32-S31)."
#endif

#include "lp_core_image.h"
#include "esp_sleep.h"
#include "ulp_lp_core.h"
#include "lp_core_uart.h"

LP_CORE_IMAGE_DECLARE();

/* Set to 1 to put the main CPU into deep sleep. LP UART output continues. */
#define LP_PRINT_ENTER_DEEP_SLEEP 0

static ulp_lp_core_cfg_t lp_cfg = {
  .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER, .lp_timer_sleep_duration_us = 1000000, /* 1 s period */
};

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

void setup() {
  uint32_t causes = esp_sleep_get_wakeup_causes();

  Serial.begin(115200);

  if (!(causes & BIT(ESP_SLEEP_WAKEUP_ULP))) {
    lp_core_uart_cfg_t uart_cfg = LP_CORE_UART_DEFAULT_CONFIG();
#if CONFIG_IDF_TARGET_ESP32S31
    /* GPIO2 and GPIO3 are on header J2 of the S31 Function-Coreboard-1. */
    uart_cfg.uart_pin_cfg.tx_io_num = GPIO_NUM_2;
    uart_cfg.uart_pin_cfg.rx_io_num = GPIO_NUM_3;
#endif
    if (lp_core_uart_init(&uart_cfg) != ESP_OK) {
      halt("LP UART init failed");
    }
    Serial.printf("LP UART initialized (TX=GPIO_%d at 115200 baud)\n", (int)uart_cfg.uart_pin_cfg.tx_io_num);

    if (ulp_lp_core_load_binary(lp_core_image, lp_core_image_len) != ESP_OK) {
      halt("LP core load failed");
    }
    if (ulp_lp_core_run(&lp_cfg) != ESP_OK) {
      halt("LP core run failed");
    }
    Serial.println("LP core loaded and running periodically every 1 s");
  }

#if LP_PRINT_ENTER_DEEP_SLEEP
  Serial.println("Entering deep sleep (LP UART output will continue)...\n");
  Serial.flush();
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed");
  }
  esp_deep_sleep_start();
#else
  Serial.println("Main CPU staying awake. Set LP_PRINT_ENTER_DEEP_SLEEP to 1 to enter deep sleep.");
#endif
}

void loop() {}
