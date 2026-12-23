#include <Arduino.h>
#include "soc/soc_caps.h"

#if !SOC_LP_SPI_SUPPORTED
#error "SPI_TemperatureHumiditySensor requires LP SPI (SOC_LP_SPI_SUPPORTED: ESP32-P4 or ESP32-S31)."
#endif

#include "lp_core_image.h"
#include "esp_err.h"
#include "esp_sleep.h"
#include "ulp_lp_core.h"
#include "lp_core_spi.h"

LP_CORE_IMAGE_DECLARE();

/*
 * ESP32-P4 uses the IDF LP SPI pins.
 * ESP32-S31 uses GPIO0-GPIO3, which are on header J2 of Function-Coreboard-1.
 * CSB must be this CS pin. Tying CSB to VDDIO (high) selects I2C and the LP program will not see the chip.
 */
#if CONFIG_IDF_TARGET_ESP32S31
#define LP_SPI_MISO_PIN GPIO_NUM_0
#define LP_SPI_MOSI_PIN GPIO_NUM_1
#define LP_SPI_SCLK_PIN GPIO_NUM_2
#define LP_SPI_CS_PIN   GPIO_NUM_3
#else
#define LP_SPI_MISO_PIN GPIO_NUM_6
#define LP_SPI_MOSI_PIN GPIO_NUM_7
#define LP_SPI_SCLK_PIN GPIO_NUM_8
#define LP_SPI_CS_PIN   GPIO_NUM_4
#endif

static ulp_lp_core_cfg_t lp_cfg = {
  .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER,
  .lp_timer_sleep_duration_us = 1000000,
};

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static bool lp_spi_init(void) {
  lp_spi_bus_config_t bus_config = {
    .mosi_io_num = LP_SPI_MOSI_PIN,
    .miso_io_num = LP_SPI_MISO_PIN,
    .sclk_io_num = LP_SPI_SCLK_PIN,
  };
  lp_spi_device_config_t device = {
    .cs_io_num = LP_SPI_CS_PIN,
    .clock_speed_hz = 10 * 1000,
    .spi_mode = 0,
    .duty_cycle = 128,
  };

  if (lp_core_lp_spi_bus_initialize(0, &bus_config) != ESP_OK || lp_core_lp_spi_bus_add_device(0, &device) != ESP_OK) {
    halt("LP SPI init failed; halting.");
  }
  Serial.printf("LP SPI initialized (MISO=%d MOSI=%d SCLK=%d CS=%d)\n", (int)LP_SPI_MISO_PIN, (int)LP_SPI_MOSI_PIN, (int)LP_SPI_SCLK_PIN, (int)LP_SPI_CS_PIN);
  return true;
}

void setup() {
  uint32_t causes = esp_sleep_get_wakeup_causes();
  bool ulp_wake = (causes & BIT(ESP_SLEEP_WAKEUP_ULP)) != 0;

  Serial.begin(115200);

  if (ulp_wake) {
    Serial.println("LP core woke up the main CPU");
    Serial.printf("Temperature %.2f degree celsius, humidity %.2f %%RH\n", ulp_temperature / 100.0, ulp_humidity / 1024.0);
  } else {
    Serial.printf("Not an LP core wakeup. Causes = 0x%lx\n", (unsigned long)causes);
    Serial.println("Initializing LP SPI...");
    if (!lp_spi_init()) {
      halt("LP SPI init failed; halting.");
    }

    esp_err_t ret = ulp_lp_core_load_binary(lp_core_image, lp_core_image_len);
    if (ret != ESP_OK) {
      char message[80];
      snprintf(message, sizeof(message), "LP core load failed (%s); halting.", esp_err_to_name(ret));
      halt(message);
    }
    ret = ulp_lp_core_run(&lp_cfg);
    if (ret != ESP_OK) {
      char message[80];
      snprintf(message, sizeof(message), "LP core run failed (%s); halting.", esp_err_to_name(ret));
      halt(message);
    }
    Serial.println("LP core loaded and running");
  }

  Serial.println("Entering deep sleep...\n");
  Serial.flush();
  if (esp_sleep_enable_ulp_wakeup() != ESP_OK) {
    halt("ULP wakeup enable failed; halting.");
  }
  esp_deep_sleep_start();
}

void loop() {}
