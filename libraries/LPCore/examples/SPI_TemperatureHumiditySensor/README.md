# SPI_TemperatureHumiditySensor

This example reads a BME280 on LP SPI once per second while the main CPU sleeps. The main CPU wakes when the temperature is above 30 °C and prints temperature and humidity.

ESP32-C5 and ESP32-C6 have no LP SPI peripheral, so the sketch stops on `#error`.

## Supported Targets

| SoC | MISO | MOSI | SCLK | CS |
| --- | --- | --- | --- | --- |
| ESP32-P4 | `GPIO6` | `GPIO7` | `GPIO8` | `GPIO4` |
| ESP32-S31 | `GPIO0` | `GPIO1` | `GPIO2` | `GPIO3` |
| ESP32-C5, ESP32-C6 | Stops on `#error` | | | |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No LP SPI | | | |

On the ESP32-S31 Function-Coreboard-1, `GPIO0` through `GPIO3` are on header J2. On the ESP32-P4, `GPIO7` and `GPIO8` are also the default I2C pins.

## Features

- BME280 in SPI mode
- Temperature shared as `ulp_temperature`, in hundredths of a degree Celsius
- Humidity shared as `ulp_humidity`, Q22.10 (`value / 1024` is relative humidity in `%RH`)
- Wake only when the temperature is above 30 °C

## Hardware Requirements

- ESP32-P4 or ESP32-S31
- BME280 at 3.3 V
- `CSB` wired to the CS pin in the table. Tying `CSB` to VDDIO (high) selects I2C, and this sketch will not see the chip.

## Pin Configuration

Match MISO, MOSI, SCLK, and CS to the selected chip. Do not swap MISO and MOSI: the BME280 pin names are SDI and SDO as seen from the sensor.

## LP Program

`temperature` and `humidity` are globals, so the sketch reads `ulp_temperature` and `ulp_humidity`. The sensor is initialized on the first LP run. If the chip id is not `0x60`, `init_sensor()` calls `abort()`. That traps the LP core and does not wake the main CPU.

The main CPU must call `lp_core_lp_spi_bus_initialize()` and `lp_core_lp_spi_bus_add_device()` before loading the image.

## Sketch and LP core

On a cold boot the sketch initializes LP SPI, loads the image, and starts a 1 s LP timer, then enters deep sleep. After an LP wake it prints `ulp_temperature / 100` as degrees Celsius and `ulp_humidity / 1024` as relative humidity in `%RH`.

`main()` calls `lp_core_lp_spi_master_transfer()` (`ulp_lp_core_spi.h`) to read the BME280. `ulp_lp_core_delay_us(2000)` waits after the reset command. A temperature above 30 °C calls `ulp_lp_core_wakeup_main_processor()`. A chip id other than `0x60` calls `abort()`, which traps the LP core and does not wake the sketch.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `SPI_TemperatureHumiditySensor.ino`.
2. Select ESP32-P4 or ESP32-S31.
3. Upload and open the Serial Monitor at **115200**.
4. Warm the sensor above 30 °C. At or below 30 °C the chip stays asleep after the first deep-sleep line.

## Expected Output

```text
Not an LP core wakeup. Causes = 0x1
Initializing LP SPI...
LP SPI initialized (MISO=6 MOSI=7 SCLK=8 CS=4)
LP core loaded and running
Entering deep sleep...

LP core woke up the main CPU
Temperature 31.31 degree celsius, humidity 66.01 %RH
Entering deep sleep...
```

The pin numbers in the init line follow the chip.

## Code Structure

1. **`setup()`** prints the shared temperature and humidity after an LP wake, or initializes LP SPI and loads the image on a cold boot, then sleeps.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** reads the BME280 and wakes the main CPU only above 30 °C.

## Troubleshooting

- **Build stops on `#error`**: C5 and C6 have no LP SPI.
- **Repeated resets and no temperature line**: the LP program called `abort()` because the chip id was not `0x60`. Check power, CS, and that `CSB` is not tied to VDDIO.
- **No wake at room temperature**: that is the 30 °C threshold, not a missed wakeup.

## Related Documentation

- [LP Core examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0.
