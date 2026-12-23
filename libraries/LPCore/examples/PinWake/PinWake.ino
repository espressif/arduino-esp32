#include <Arduino.h>
#include "soc/soc_caps.h"

#if !defined(SOC_LP_CORE_SUPPORTED) || !SOC_LP_CORE_SUPPORTED
#error "PinWake requires a target with an LP core (SOC_LP_CORE_SUPPORTED, e.g. ESP32-P4, ESP32-C5, ESP32-C6, or ESP32-S31)."
#endif

#include "lp_core_image.h"
#include "esp_sleep.h"
#include "driver/rtc_io.h"
#include "hal/rtc_io_hal.h"
#include "ulp_lp_core.h"

LP_CORE_IMAGE_DECLARE();

/* GPIO2 is an LP pad on C5, C6, P4, and S31. On the S31 Function-Coreboard-1 it is on header J2. */
static const gpio_num_t WAKEUP_PIN = GPIO_NUM_2;

/*
 * ESP32-C5, ESP32-C6, and ESP32-P4 support edge-triggered LP IO wakeup (falling edge).
 * ESP32-S31 does not define SOC_RTC_GPIO_EDGE_WAKEUP_SUPPORTED, so rtc_gpio_wakeup_enable()
 * requires level-triggered wakeup (LOW level).
 */
#if SOC_RTC_GPIO_EDGE_WAKEUP_SUPPORTED
static const gpio_int_type_t WAKEUP_INTR_TYPE = GPIO_INTR_NEGEDGE;
#else
static const gpio_int_type_t WAKEUP_INTR_TYPE = GPIO_INTR_LOW_LEVEL;
#endif

static ulp_lp_core_cfg_t lp_cfg = {
  .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_LP_IO,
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
    /* Pause LP wakeup handling while the main CPU prints, so a bounce is not lost at sleep entry. */
    ulp_lp_core_stop();
  }

  Serial.begin(115200);

  if (!ulp_wake) {
    Serial.printf("Not a ULP wakeup, initializing LP IO wakeup on GPIO_%d!\n", (int)WAKEUP_PIN);

    /* rtc_gpio arms the LP pad. pinMode() does not enable LP IO wakeup. */
    rtc_gpio_init(WAKEUP_PIN);
    rtc_gpio_set_direction(WAKEUP_PIN, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pulldown_dis(WAKEUP_PIN);
    rtc_gpio_pullup_en(WAKEUP_PIN);
    if (rtc_gpio_wakeup_enable(WAKEUP_PIN, WAKEUP_INTR_TYPE) != ESP_OK) {
      halt("LP IO wakeup enable failed; halting.");
    }
    delay(10);

    if (ulp_lp_core_load_binary(lp_core_image, lp_core_image_len) != ESP_OK) {
      halt("LP core load failed; halting.");
    }
  } else {
    Serial.println("ULP woke up the main CPU!");
  }

  Serial.println("Entering deep sleep\n");
  Serial.flush();

  /* Clear LP IO status left by the pull-up or a bounce while the main CPU was awake, then arm LP_IO. */
#if SOC_GPIO_SUPPORT_HP_PERIPH_PD_SLEEP_WAKEUP && SOC_RTC_GPIO_EDGE_WAKEUP_SUPPORTED
  gpio_hal_clear_hp_periph_pd_sleep_edge_wakeup_latch(NULL, WAKEUP_PIN);
#endif
  rtcio_ll_clear_interrupt_status();

  if (ulp_lp_core_run(&lp_cfg) != ESP_OK) {
    halt("LP core run failed; halting.");
  }
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}
