#include <Arduino.h>

#include "bmp180_defs.h"
#include "esp_bit_defs.h"
#include "esp_sleep.h"
#include "soc/soc_caps.h"
#include "ulp_common.h"
#include "ulp_riscv.h"
#include "ulp_riscv_i2c.h"
#include "ulp_riscv_image.h"

#if !defined(SOC_RISCV_COPROC_SUPPORTED) || !SOC_RISCV_COPROC_SUPPORTED
#error "I2C_BMP180 requires the ESP32-S2 or ESP32-S3 ULP RISC-V coprocessor."
#endif

ULP_RISCV_IMAGE_DECLARE();

/* The IDF example uses 40 ms. Two seconds keeps each wake readable, and a conversion takes about 10 ms. */
static constexpr uint32_t WAKE_PERIOD_US = 2000000;

static bmp180_cal_data_t bmp180_cal_data;

void halt(const char *message) {
  Serial.println(message);
  while (true) {
    delay(1000);
  }
}

static void i2c_read(uint8_t *data, size_t size) {
  if (ulp_riscv_i2c_master_read_from_device(data, size) != ESP_OK) {
    halt("BMP180 read failed; halting.");
  }
}

static void i2c_write(const uint8_t *data, size_t size) {
  if (ulp_riscv_i2c_master_write_to_device(data, size) != ESP_OK) {
    halt("BMP180 write failed; halting.");
  }
}

static void bmp180_read16(uint16_t *data_out, uint8_t reg_msb, uint8_t reg_lsb) {
  uint8_t data_rd = 0;
  *data_out = 0;
  ulp_riscv_i2c_master_set_slave_reg_addr(reg_msb);
  i2c_read(&data_rd, 1);
  *data_out |= (uint16_t)(data_rd << 8);
  ulp_riscv_i2c_master_set_slave_reg_addr(reg_lsb);
  data_rd = 0;
  i2c_read(&data_rd, 1);
  *data_out |= data_rd;
}

static void print_cal_word(const char *name, int32_t value, bool hex_is_unsigned) {
  if (hex_is_unsigned) {
    Serial.printf("%s = %u\n", name, (unsigned)value);
  } else {
    Serial.printf("%s = %d\n", name, (int)value);
  }
}

static void bmp180_read_cal_data() {
  Serial.println("Reading calibration data from BMP180 ...");
  bmp180_read16((uint16_t *)&bmp180_cal_data.ac1, BMP180_SENSOR_REG_ADDR_AC1_MSB, BMP180_SENSOR_REG_ADDR_AC1_LSB);
  print_cal_word("ac1", bmp180_cal_data.ac1, false);
  bmp180_read16((uint16_t *)&bmp180_cal_data.ac2, BMP180_SENSOR_REG_ADDR_AC2_MSB, BMP180_SENSOR_REG_ADDR_AC2_LSB);
  print_cal_word("ac2", bmp180_cal_data.ac2, false);
  bmp180_read16((uint16_t *)&bmp180_cal_data.ac3, BMP180_SENSOR_REG_ADDR_AC3_MSB, BMP180_SENSOR_REG_ADDR_AC3_LSB);
  print_cal_word("ac3", bmp180_cal_data.ac3, false);
  bmp180_read16(&bmp180_cal_data.ac4, BMP180_SENSOR_REG_ADDR_AC4_MSB, BMP180_SENSOR_REG_ADDR_AC4_LSB);
  print_cal_word("ac4", bmp180_cal_data.ac4, true);
  bmp180_read16(&bmp180_cal_data.ac5, BMP180_SENSOR_REG_ADDR_AC5_MSB, BMP180_SENSOR_REG_ADDR_AC5_LSB);
  print_cal_word("ac5", bmp180_cal_data.ac5, true);
  bmp180_read16(&bmp180_cal_data.ac6, BMP180_SENSOR_REG_ADDR_AC6_MSB, BMP180_SENSOR_REG_ADDR_AC6_LSB);
  print_cal_word("ac6", bmp180_cal_data.ac6, true);
  bmp180_read16((uint16_t *)&bmp180_cal_data.b1, BMP180_SENSOR_REG_ADDR_B1_MSB, BMP180_SENSOR_REG_ADDR_B1_LSB);
  print_cal_word("b1", bmp180_cal_data.b1, false);
  bmp180_read16((uint16_t *)&bmp180_cal_data.b2, BMP180_SENSOR_REG_ADDR_B2_MSB, BMP180_SENSOR_REG_ADDR_B2_LSB);
  print_cal_word("b2", bmp180_cal_data.b2, false);
  bmp180_read16((uint16_t *)&bmp180_cal_data.mb, BMP180_SENSOR_REG_ADDR_MB_MSB, BMP180_SENSOR_REG_ADDR_MB_LSB);
  print_cal_word("mb", bmp180_cal_data.mb, false);
  bmp180_read16((uint16_t *)&bmp180_cal_data.mc, BMP180_SENSOR_REG_ADDR_MC_MSB, BMP180_SENSOR_REG_ADDR_MC_LSB);
  print_cal_word("mc", bmp180_cal_data.mc, false);
  bmp180_read16((uint16_t *)&bmp180_cal_data.md, BMP180_SENSOR_REG_ADDR_MD_MSB, BMP180_SENSOR_REG_ADDR_MD_LSB);
  print_cal_word("md", bmp180_cal_data.md, false);
  Serial.println();
}

static int32_t compute_b5(int32_t ut) {
  const int32_t x1 = (ut - (int32_t)bmp180_cal_data.ac6) * ((int32_t)bmp180_cal_data.ac5) >> 15;
  const int32_t divisor = x1 + (int32_t)bmp180_cal_data.md;
  if (divisor == 0) {
    /* Zeroed calibration data (e.g. sensor disconnected) would divide by zero. */
    return x1;
  }
  const int32_t x2 = ((int32_t)bmp180_cal_data.mc << 11) / divisor;
  return x1 + x2;
}

static int32_t bmp180_calculate_real_temp(int32_t ut) {
  return (compute_b5(ut) + 8) >> 4;
}

static void bmp180_read_ut_data(int32_t *reading) {
  ulp_riscv_i2c_master_set_slave_reg_addr(BMP180_SENSOR_REG_ADDR_CTRL_REG);
  const uint8_t cmd = BMP180_SENSOR_CMD_READ_TEMPERATURE;
  i2c_write(&cmd, 1);
  delay(5);
  uint16_t raw = 0;
  bmp180_read16(&raw, BMP180_SENSOR_REG_ADDR_SENSOR_DATA_MSB, BMP180_SENSOR_REG_ADDR_SENSOR_DATA_LSB);
  *reading = (int32_t)raw;
}

static void bmp180_read_up_data(int32_t *reading) {
  uint8_t cmd = BMP180_SENSOR_CMD_READ_PRESSURE_OSS_0;
  uint32_t wait_ms = 5;
  switch (EXAMPLE_OSS_MODE) {
    case OSS_1:
      cmd = BMP180_SENSOR_CMD_READ_PRESSURE_OSS_1;
      wait_ms = 8;
      break;
    case OSS_2:
      cmd = BMP180_SENSOR_CMD_READ_PRESSURE_OSS_2;
      wait_ms = 14;
      break;
    case OSS_3:
      cmd = BMP180_SENSOR_CMD_READ_PRESSURE_OSS_3;
      wait_ms = 26;
      break;
    case OSS_0:
    default:    break;
  }

  ulp_riscv_i2c_master_set_slave_reg_addr(BMP180_SENSOR_REG_ADDR_CTRL_REG);
  i2c_write(&cmd, 1);
  delay(wait_ms);

  uint16_t press_high = 0;
  uint8_t press_low = 0;
  bmp180_read16(&press_high, BMP180_SENSOR_REG_ADDR_SENSOR_DATA_MSB, BMP180_SENSOR_REG_ADDR_SENSOR_DATA_LSB);
  ulp_riscv_i2c_master_set_slave_reg_addr(BMP180_SENSOR_REG_ADDR_SENSOR_DATA_XLSB);
  i2c_read(&press_low, 1);
  *reading = (int32_t)((((uint32_t)press_high << 8) + (uint32_t)press_low) >> (8 - EXAMPLE_OSS_MODE));
}

static int32_t bmp180_calculate_real_pressure(int32_t up, int32_t ut) {
  const int32_t b5 = compute_b5(ut);
  const int32_t b6 = b5 - 4000;
  const int32_t x1 = (bmp180_cal_data.b2 * ((b6 * b6) >> 12)) >> 11;
  const int32_t x2 = (bmp180_cal_data.ac2 * b6) >> 11;
  const int32_t x3 = x1 + x2;
  const int32_t b3 = (((((int32_t)bmp180_cal_data.ac1) * 4 + x3) << EXAMPLE_OSS_MODE) + 2) >> 2;
  const int32_t p1 = (bmp180_cal_data.ac3 * b6) >> 13;
  const int32_t p2 = (bmp180_cal_data.b1 * ((b6 * b6) >> 12)) >> 16;
  const int32_t p3 = ((p1 + p2) + 2) >> 2;
  const uint32_t b4 = (bmp180_cal_data.ac4 * (uint32_t)(p3 + 32768)) >> 15;
  const uint32_t b7 = ((uint32_t)(up - b3) * (50000 >> EXAMPLE_OSS_MODE));

  int32_t pressure;
  if (b7 < 0x80000000) {
    pressure = (b7 << 1) / b4;
  } else {
    pressure = (b7 / b4) << 1;
  }

  const int32_t q1 = ((pressure >> 8) * (pressure >> 8) * 3038) >> 16;
  const int32_t q2 = (-7357 * pressure) >> 16;
  return pressure + ((q1 + q2 + 3791) >> 4);
}

static void print_fixed(const char *label, int32_t value, int32_t scale, int frac_digits, const char *unit) {
  const char *sign = "";
  int32_t magnitude = value;
  if (magnitude < 0) {
    sign = "-";
    magnitude = -magnitude;
  }
  if (frac_digits == 1) {
    Serial.printf("%s = %s%ld.%ld %s\n", label, sign, (long)(magnitude / scale), (long)(magnitude % scale), unit);
  } else {
    Serial.printf("%s = %s%ld.%02ld %s\n", label, sign, (long)(magnitude / scale), (long)(magnitude % scale), unit);
  }
}

static void print_real_values(int32_t ut, int32_t up, bool wake) {
  const int32_t temperature = bmp180_calculate_real_temp(ut);
  const int32_t pressure = bmp180_calculate_real_pressure(up, ut);
  print_fixed(wake ? "New Real Temperature" : "Real Temperature", temperature, 10, 1, "deg C");
  print_fixed(wake ? "New Real Pressure" : "Real Pressure", pressure, 100, 2, "hPa");
}

static void init_i2c() {
  Serial.println("Initializing RTC I2C ...");
  const ulp_riscv_i2c_cfg_t cfg = ULP_RISCV_I2C_DEFAULT_CONFIG();
  if (ulp_riscv_i2c_master_init(&cfg) != ESP_OK) {
    halt("RTC I2C init failed; halting.");
  }
  ulp_riscv_i2c_master_set_slave_addr(BMP180_SENSOR_I2C_ADDR);

  const uint8_t reset = BMP180_SENSOR_CMD_SOFT_RESET;
  ulp_riscv_i2c_master_set_slave_reg_addr(BMP180_SENSOR_REG_ADDR_SOFT_RESET);
  i2c_write(&reset, 1);
  delay(10);

  uint8_t chip_id = 0;
  ulp_riscv_i2c_master_set_slave_reg_addr(BMP180_SENSOR_REG_ADDR_WHO_AM_I);
  i2c_read(&chip_id, 1);
  if (chip_id != BMP180_SENSOR_CHIP_ID) {
    Serial.printf("BMP180 chip id 0x%02x\n", chip_id);
    halt("BMP180 chip id failed; halting.");
  }
}

static void load_ulp_program() {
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

void setup() {
  const uint32_t wakeup_causes = esp_sleep_get_wakeup_causes();
  const bool ulp_wakeup = (wakeup_causes & BIT(ESP_SLEEP_WAKEUP_ULP)) != 0;

  Serial.begin(115200);

  if (!ulp_wakeup) {
    Serial.println("Not a ULP-RISC-V wakeup, initializing it!");
    init_i2c();
    bmp180_read_cal_data();

    int32_t ut_data = 0;
    int32_t up_data = 0;
    Serial.println("Reading initial uncompensated temperature and pressure data ...");
    bmp180_read_ut_data(&ut_data);
    bmp180_read_up_data(&up_data);
    Serial.printf("Uncompensated Temperature = %ld\n", (long)ut_data);
    Serial.printf("Uncompensated Pressure = %ld\n", (long)up_data);
    Serial.println();
    print_real_values(ut_data, up_data, false);
    Serial.println();
    load_ulp_program();
  } else {
    /* The main CPU and the ULP share the RTC I2C peripheral. Stop the coprocessor before using it. */
    ulp_riscv_timer_stop();
    ulp_riscv_halt();

    Serial.println("ULP-RISC-V woke up the main CPU!");
    const int32_t ut_data = (int32_t)ulp_ut_data;
    const int32_t up_data = (int32_t)ulp_up_data;
    Serial.printf("Uncompensated Temperature = %ld\n", (long)ut_data);
    Serial.printf("Uncompensated Pressure = %ld\n", (long)up_data);
    bmp180_read_cal_data();
    print_real_values(ut_data, up_data, true);
    ulp_riscv_timer_resume();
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
