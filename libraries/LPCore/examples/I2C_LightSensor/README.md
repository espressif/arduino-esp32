# I2C_LightSensor

This example reads a BH1750 on the LP I2C bus while the main CPU sleeps. The LP core wakes the main CPU once when the light crosses below 5 lux or above 1000 lux. The reading is shared as `ulp_lux`.

## Supported Targets

| SoC | SDA | SCL | Notes |
| --- | --- | --- | --- |
| ESP32-C6 | `GPIO6` | `GPIO7` | Fixed LP IOMUX pads |
| ESP32-C5 | `GPIO2` | `GPIO3` | Fixed LP IOMUX pads |
| ESP32-P4 | `GPIO5` | `GPIO4` | Default LP GPIO-matrix pads |
| ESP32-S31 | `GPIO2` | `GPIO3` | On header J2 of Function-Coreboard-1 |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | — | — | No LP I2C |

## Features

- BH1750 at address `0x23`, continuous high-resolution mode (`0x10`)
- One wake when the reading enters `lux < 5` or `lux > 1000`. A later sample on the same side does not wake again. The next crossing is armed when the reading returns to range, and a change from the low side to the high side wakes once.
- Shared reading `ulp_lux`
- An I2C NACK retries on the LP core and does not wake the main CPU

## Hardware Requirements

- One of the boards in the table
- BH1750 powered at 3.3 V, `ADDR` tied to GND
- External 4.7 kΩ–10 kΩ pull-ups on SDA and SCL are recommended at 400 kHz

`LP_CORE_I2C_DEFAULT_CONFIG()` also enables the internal weak pull-ups.

## Pin Configuration

Use the SDA and SCL column for the selected chip. The sketch prints the pins it actually programmed.

## LP Program

`lux` is exported as `ulp_lux`. `sensor_on`, `res_update_done`, and `threshold_state` are `static`, so they survive later LP runs and are not visible to the sketch. The main CPU must call `lp_core_i2c_master_init()` before loading the image. If that call fails, the sketch prints the error and does not enter deep sleep.

## Sketch and LP core

On a cold boot the sketch calls `lp_core_i2c_master_init()` on `LP_I2C_NUM_0`, loads the image, and starts it with `ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU`, so the LP core keeps running across deep sleep. After an LP wake the sketch prints `ulp_lux` and sleeps again.

`main()` uses `lp_core_i2c_master_write_to_device()` to power the BH1750 and `lp_core_i2c_master_read_from_device()` to read it (`ulp_lp_core_i2c.h`). After the high-resolution mode command it waits 180 ms, which is the longest that conversion takes. The data register is 0 until then, and that 0 is not a light reading. A NACK returns `ESP_ERR_INVALID_RESPONSE` and does not wake the main CPU. The first reading below 5 lux, or the first above 1000 lux, calls `ulp_lp_core_wakeup_main_processor()`. Further readings on that same side do not.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32c6/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `I2C_LightSensor.ino`.
2. Select ESP32-C5, C6, P4, or S31.
3. Upload and open the Serial Monitor at **115200**.
4. Cover the sensor, then shine a bright light on it.

## Expected Output

```text
Not an LP core wakeup. Causes = 0x1
Initializing LP I2C...
LP I2C initialized (SDA=GPIO_6, SCL=GPIO_7)
LP core loaded and running
Entering deep sleep...

LP core woke up the main CPU
Lux = 3
Entering deep sleep...

LP core woke up the main CPU
Lux = 1222
Entering deep sleep...
```

The GPIO numbers in the init line follow the chip.

## Code Structure

1. **`setup()`** prints `ulp_lux` after an LP wake, or initializes LP I2C and loads the image on a cold boot, then sleeps.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** powers the BH1750, reads lux, and wakes the main CPU only when the threshold is crossed.

## Troubleshooting

- **Init prints an error and the chip stays awake**: SDA or SCL is wrong, or the sensor has no power.
- **No wake with the sensor covered**: the first reading has to finish. A disconnected sensor returns `ESP_ERR_INVALID_RESPONSE` and does not wake the main CPU.
- **S31 pins**: use `GPIO2` and `GPIO3` on header J2, not the touch pads.

## Related Documentation

- [LP Core examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0.
