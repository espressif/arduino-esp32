# I2C_BMP180

This example reads a BMP180 from the RTC I2C peripheral while the main CPU is in deep sleep. The ULP wakes the main CPU when the uncompensated temperature is above 25000 or the uncompensated pressure is above 50000.

The LP-core light-sensor example is a different sketch. This one is the BMP180 temperature and pressure sensor from the ESP-IDF `ulp_riscv/i2c` example.

## Supported Targets

| SoC | Wake | Pins |
| --- | --- | --- |
| ESP32-S2, ESP32-S3 | Raw temperature or pressure above the threshold | SDA `GPIO3`, SCL `GPIO2` |
| ESP32, C2, C3, C5, C6, C61, H2, P4, S31 | No ULP RISC-V coprocessor | — |

## Features

- RTC I2C, not the main I2C controller
- BMP180 address `0x77`
- One sample every 2 seconds while the main CPU sleeps
- Wake only when a raw reading crosses its threshold

## Hardware Requirements

- An ESP32-S2 or ESP32-S3 board
- A BMP180 module at 3.3 V
- USB serial

## Pin Configuration

| Signal | GPIO | BMP180 |
| --- | --- | --- |
| SDA | `GPIO3` | SDA |
| SCL | `GPIO2` | SCL |

RTC I2C can use only `GPIO1` or `GPIO3` for SDA, and only `GPIO0` or `GPIO2` for SCL. This sketch uses the IDF defaults, `GPIO3` and `GPIO2`, and enables the internal pull-ups. Connect the module to 3.3 V and GND.

`GPIO2` is also the pin next to the ADC input used by `AnalogRead`. This sketch does not read that ADC.

## ULP Program

`main()` reads the uncompensated temperature and pressure at oversampling mode 0. It wakes the main CPU when `ut_data` is above 25000 or `up_data` is above 50000. Those limits are raw sensor counts, not degrees or hectopascals. A room-temperature BMP180 is often below both limits, so the chip stays asleep until the sensor is warmed or the pressure rises.

The IDF example polls every 40 ms. This sketch uses 2 seconds.

## Sketch and ULP

On a cold boot the sketch calls `ulp_riscv_i2c_master_init()` with `ULP_RISCV_I2C_DEFAULT_CONFIG()`, checks that the chip id is `0x55`, prints the calibration and the first compensated reading, then loads the image and calls `ulp_riscv_run()`. On a later wake it stops the ULP with `ulp_riscv_timer_stop()` and `ulp_riscv_halt()` before it uses the RTC I2C again, prints `ulp_ut_data` and `ulp_up_data`, and resumes the timer.

`main()` calls `ulp_riscv_i2c_master_set_slave_reg_addr()`, `ulp_riscv_i2c_master_read_from_device()`, and `ulp_riscv_i2c_master_write_to_device()` (`ulp_riscv_i2c_ulp_core.h`). Returning from `main()` halts the ULP. The sketch reads the two results as `ulp_ut_data` and `ulp_up_data`.

These headers ship with the chip libraries. The same calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html) and in the [ESP-IDF ULP RISC-V guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp-risc-v.html).

## Building and Flashing

1. Open `I2C_BMP180.ino`.
2. Select ESP32-S2 or ESP32-S3.
3. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
Not a ULP-RISC-V wakeup, initializing it!
Initializing RTC I2C ...
Reading calibration data from BMP180 ...
ac1 = 7819
Uncompensated Temperature = 22865
Uncompensated Pressure = 41768
Real Temperature = 24.9 deg C
Real Pressure = 990.64 hPa
Entering deep sleep
```

The calibration numbers come from the sensor. With both raw readings under the limits, the log stays on the first deep-sleep line. Warm the BMP180 to cross 25000 counts. The next wake prints `ULP-RISC-V woke up the main CPU!` and `New Real Temperature`.

## Code Structure

1. **`setup()`** initializes RTC I2C and the BMP180 on a cold boot, then loads the ULP image. On a threshold wake it prints the shared raw values and the compensated temperature and pressure.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** samples the BMP180 and wakes the main CPU only when a raw reading is above its limit.

## Troubleshooting

- **Chip id failed**: SDA is `GPIO3`, SCL is `GPIO2`, and the module address is `0x77`. A BMP280 or BME280 will not answer as `0x55`.
- **No second wake**: the raw temperature is still at or below 25000 and the raw pressure is still at or below 50000. Warm the sensor.
- **The bus is stuck after a wake**: the main CPU must call `ulp_riscv_timer_stop()` and `ulp_riscv_halt()` before it uses RTC I2C. The sketch does that.

## Related Documentation

- [ULP RISC-V examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` and `bmp180_defs.h` are licensed under Unlicense OR CC0-1.0.
