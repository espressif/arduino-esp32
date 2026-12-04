# DS18B20

This example reads a DS18B20 on a 1-Wire bus while the main CPU is in deep sleep. The ULP wakes the main CPU when the temperature is above 32.5 °C. It is ESP32-S2 only.

## Supported Targets

| SoC | Wake | Pin |
| --- | --- | --- |
| ESP32-S2 | Temperature above 32.5 °C | `GPIO4` DQ |
| ESP32-S3 and the other chips | This sketch stops on `#error` | — |

## Features

- 1-Wire bit timing on the ULP, in C
- One conversion start and one scratchpad read, 750 ms apart
- Wake only above 32.5 °C

## Hardware Requirements

- An ESP32-S2 board
- A DS18B20
- A 4.7 kΩ resistor from DQ to 3.3 V
- USB serial

## Pin Configuration

| DS18B20 | Board |
| --- | --- |
| DQ | `GPIO4` |
| VDD | 3.3 V |
| GND | GND |

The 4.7 kΩ resistor connects DQ to 3.3 V. The ULP also enables the internal pull-up and drives the pin open-drain. Power the sensor from VDD. This sketch does not use parasitic power.

## ULP Program

`main()` alternates two states. The first wake sends Skip ROM (`0xCC`) and Convert T (`0x44`). The next wake, 750 ms later, sends Skip ROM and Read Scratchpad (`0xBE`) and stores the raw temperature in `temp_reg_val`. The raw value is sixteenths of a degree. Above 520, which is 32.5 °C, it wakes the main CPU. A missing presence pulse stores no temperature and does not wake the main CPU.

The 750 ms period is the conversion time. It is not shortened.

## Sketch and ULP

On a cold boot the sketch prints the DQ pin, loads the image with `ulp_riscv_load_binary()`, sets the 750 ms period, and calls `ulp_riscv_run()`. On a later wake it prints `ulp_temp_reg_val / 16`. `esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON)` keeps the pad powered.

`main()` calls `ulp_riscv_gpio_output_level()` and `ulp_riscv_gpio_get_level()` (`ulp_riscv_gpio.h`) and `ulp_riscv_wakeup_main_processor()` (`ulp_riscv_utils.h`). Returning from `main()` halts the ULP until the next timer tick. The sketch reads the raw value as `ulp_temp_reg_val`.

These headers ship with the chip libraries. The same calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html) and in the [ESP-IDF ULP RISC-V guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s2/api-reference/system/ulp-risc-v.html).

## Building and Flashing

1. Open `DS18B20.ino`.
2. Select ESP32-S2.
3. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
Not a ULP-RISC-V wakeup, initializing it!
DS18B20 DQ is GPIO4. Wake above 32.5 C
Entering deep sleep

ULP-RISC-V woke up the main CPU, temperature is above set limit!
ULP-RISC-V read temperature is 32.5625
Entering deep sleep
```

Below 32.5 °C, the log stays on the first deep-sleep line. The first reading takes two periods, about 1.5 seconds.

## Code Structure

1. **`setup()`** loads the ULP image on a cold boot and prints the DQ pin. On a hot wake it prints the temperature and sleeps again.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** starts a conversion, and on the next wake reads it.

## Troubleshooting

- **Build stops on `#error`**: select ESP32-S2. ESP32-S3 is not this example.
- **No wake**: the sensor is at or below 32.5 °C, or DQ has no 4.7 kΩ pull-up to 3.3 V. Warm the sensor.
- **The temperature is wrong**: DQ, 3.3 V, and GND must be the three DS18B20 pins. A second sensor on the same wire is also answered, because the program sends Skip ROM.

## Related Documentation

- [ULP RISC-V examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `example_config.h` is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` is licensed under Unlicense OR CC0-1.0.
