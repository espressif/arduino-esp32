#include <Arduino.h>
#include "soc/soc_caps.h"

#if !SOC_LP_ADC_SUPPORTED
#error "AnalogRead requires a target with LP ADC hardware (SOC_LP_ADC_SUPPORTED, e.g. ESP32-P4)."
#endif

#include "lp_core_image.h"
#include "esp_sleep.h"
#include "ulp_lp_core.h"
#include "lp_core_uart.h"
#include "ulp_lp_core_lp_adc_shared.h"

LP_CORE_IMAGE_DECLARE();

/* ESP32-P4 LP ADC1 channels 4 and 5 map to GPIO20 and GPIO21. */
#define EXAMPLE_LP_ADC1_CHAN0 ADC_CHANNEL_4
#define EXAMPLE_LP_ADC1_CHAN1 ADC_CHANNEL_5
#define EXAMPLE_ADC_ATTEN     ADC_ATTEN_DB_12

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
  Serial.begin(115200);

  /* The LP core cannot configure the ADC. Do this before ulp_lp_core_load_binary().
   * The image then stores samples in ulp_adc_raw and ulp_adc_mv and prints them on the LP UART. */
  if (lp_core_lp_adc_init(ADC_UNIT_1) != ESP_OK) {
    halt("LP ADC init failed; halting.");
  }

  const lp_core_lp_adc_chan_cfg_t chan_cfg = {
    .atten = EXAMPLE_ADC_ATTEN,
    .bitwidth = ADC_BITWIDTH_DEFAULT,
  };
  if (lp_core_lp_adc_config_channel(ADC_UNIT_1, EXAMPLE_LP_ADC1_CHAN0, &chan_cfg) != ESP_OK
      || lp_core_lp_adc_config_channel(ADC_UNIT_1, EXAMPLE_LP_ADC1_CHAN1, &chan_cfg) != ESP_OK) {
    halt("LP ADC channel config failed; halting.");
  }

  /* LP UART TX is GPIO14 on ESP32-P4. USB serial goes quiet once the chip sleeps. */
  lp_core_uart_cfg_t uart_cfg = LP_CORE_UART_DEFAULT_CONFIG();
  if (lp_core_uart_init(&uart_cfg) != ESP_OK) {
    halt("LP UART init failed; halting.");
  }
  Serial.printf("LP ADC1 (GPIO20/GPIO21) & LP UART (TX=GPIO_%d) initialized\n", (int)uart_cfg.uart_pin_cfg.tx_io_num);

  if (ulp_lp_core_load_binary(lp_core_image, lp_core_image_len) != ESP_OK) {
    halt("LP core load failed; halting.");
  }
  if (ulp_lp_core_run(&lp_cfg) != ESP_OK) {
    halt("LP core run failed; halting.");
  }

  Serial.println("Entering deep sleep (monitor LP UART for ADC readings)...\n");
  Serial.flush();

  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}
