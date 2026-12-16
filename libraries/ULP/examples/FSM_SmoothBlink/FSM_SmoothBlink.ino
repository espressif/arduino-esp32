#include <Arduino.h>

#if !defined(CONFIG_IDF_TARGET_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32S2) && !defined(CONFIG_IDF_TARGET_ESP32S3)
#error "FSM_SmoothBlink requires the FSM ULP on ESP32, ESP32-S2, or ESP32-S3."
#else

#if CONFIG_IDF_TARGET_ESP32
#include "esp32/ulp.h"
#elif CONFIG_IDF_TARGET_ESP32S2
#include "esp32s2/ulp.h"
#elif CONFIG_IDF_TARGET_ESP32S3
#include "esp32s3/ulp.h"
#endif
#include "driver/rtc_io.h"
#include "esp_sleep.h"
#include "ulp_fsm_image.h"

ULP_FSM_IMAGE_DECLARE();

#define TIME_TO_SLEEP_US (5ULL * 1000000ULL)
#define FADE_DELAY_MIN   5
#define FADE_DELAY_MAX   195
#define FADE_DELAY_STEP  10

/* Deep sleep keeps RTC slow memory. The FSM program is loaded once and keeps running. */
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
    if (ulp_load_binary(0, ulp_fsm_image, ulp_fsm_image_len / sizeof(uint32_t)) != ESP_OK) {
      halt("ULP FSM load failed; halting.");
    }
    /* ulp_load_binary() clears the FSM variables. Write the first delay before the coprocessor starts. */
    ulp_fade_delay = FADE_DELAY_MIN;
    /* ulp_entry is the program label. ulp_run() takes that address as a 32-bit word offset. */
    if (ulp_run(&ulp_entry - RTC_SLOW_MEM) != ESP_OK) {
      halt("ULP FSM run failed; halting.");
    }
    ulp_started = 1;
  } else if (ulp_fade_delay < FADE_DELAY_MAX) {
    ulp_fade_delay += FADE_DELAY_STEP;
  } else {
    ulp_fade_delay = FADE_DELAY_MIN;
  }

  Serial.printf("Smooth blink fade delay %lu\n", (unsigned long)ulp_fade_delay);
  Serial.println("Entering deep sleep");
  Serial.flush();
  if (esp_sleep_enable_timer_wakeup(TIME_TO_SLEEP_US) != ESP_OK) {
    halt("Timer wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}

#endif
