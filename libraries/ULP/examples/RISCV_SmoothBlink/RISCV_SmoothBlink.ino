#include <Arduino.h>

#include "soc/soc_caps.h"

#if !defined(SOC_RISCV_COPROC_SUPPORTED) || !SOC_RISCV_COPROC_SUPPORTED
#error "RISCV_SmoothBlink requires the ESP32-S2 or ESP32-S3."
#else

#include "driver/rtc_io.h"
#include "esp_sleep.h"
#include "ulp_riscv.h"
#include "ulp_riscv_image.h"

ULP_RISCV_IMAGE_DECLARE();

#define TIME_TO_SLEEP_US (5ULL * 1000000ULL)
#define FADE_DELAY_MIN   5
#define FADE_DELAY_MAX   195
#define FADE_DELAY_STEP  10

/* The timer only launches main(). The fade loop does not return, so this period is not the fade time. */
static constexpr uint32_t ULP_LAUNCH_PERIOD_US = 20000;

/* Deep sleep keeps RTC slow memory. The RISC-V program is loaded once and keeps running. */
RTC_DATA_ATTR uint32_t ulp_started = 0;

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static void start_led_pin() {
  const gpio_num_t pin = GPIO_NUM_2;
  rtc_gpio_init(pin);
  rtc_gpio_set_direction(pin, RTC_GPIO_MODE_OUTPUT_ONLY);
  rtc_gpio_set_level(pin, 0);
}

void setup() {
  Serial.begin(115200);

  /* This choice is stored in main-CPU RAM. Deep sleep clears that RAM, so set it on every wake. */
  if (esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON) != ESP_OK) {
    halt("RTC peripheral power config failed; halting.");
  }

  if (!ulp_started) {
    start_led_pin();
    if (ulp_riscv_load_binary(ulp_riscv_image, ulp_riscv_image_len) != ESP_OK) {
      halt("ULP-RISC-V load failed; halting.");
    }
    /* ulp_riscv_load_binary() clears the shared variables. Write the first delay before the coprocessor starts. */
    ulp_fade_delay = FADE_DELAY_MIN;
    if (ulp_set_wakeup_period(0, ULP_LAUNCH_PERIOD_US) != ESP_OK) {
      halt("ULP wakeup period failed; halting.");
    }
    if (ulp_riscv_run() != ESP_OK) {
      halt("ULP-RISC-V run failed; halting.");
    }
    ulp_started = 1;
  } else if (ulp_fade_delay < FADE_DELAY_MAX) {
    ulp_fade_delay += FADE_DELAY_STEP;
  } else {
    ulp_fade_delay = FADE_DELAY_MIN;
  }

  Serial.printf("RISC-V smooth blink fade delay %lu\n", (unsigned long)ulp_fade_delay);
  Serial.println("Entering deep sleep");
  Serial.flush();
  if (esp_sleep_enable_timer_wakeup(TIME_TO_SLEEP_US) != ESP_OK) {
    halt("Timer wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}

#endif
