# AnalogRead

This example wakes the main CPU from deep sleep when the raw ADC reading on GPIO1 is above 2000. The ULP RISC-V coprocessor reads ADC1 once per second and leaves the main CPU asleep while the reading stays at or below that count.

## Supported Targets

| SoC | Wake | Pin |
| --- | --- | --- |
| ESP32-S2, ESP32-S3 | ADC reading above 2000 | `GPIO1` (ADC1 channel 0) |
| ESP32, C2, C3, C5, C6, C61, H2, P4, S31 | No ULP RISC-V coprocessor | — |

## Features

- One ADC sample per second while the main CPU is in deep sleep
- Wake only when the raw reading is above 2000
- Shared threshold and result: `ulp_adc_threshold` and `ulp_wakeup_result`

## Hardware Requirements

- An ESP32-S2 or ESP32-S3 board
- A voltage source on `GPIO1`, from 0 V to 3.3 V, sharing GND with the board
- USB serial

## Pin Configuration

Connect the voltage to `GPIO1`. That pad is ADC1 channel 0 on both chips. The channel uses 12 dB attenuation. Do not apply more than 3.3 V.

The sketch prints the raw ADC count, not millivolts. `ADC_BITWIDTH_DEFAULT` selects the widest RTC reading: 13 bits on the ESP32-S2, so 3.3 V clips at 8191, and 12 bits on the ESP32-S3, so the same voltage clips at 4095. The threshold 2000 is about a quarter of the S2 range and about half of the S3 range. The IDF example polls every 20 ms. This sketch uses 1 second so each wake is visible on the Serial Monitor.

## ULP Program

`adc_threshold` starts at 2000. `main()` reads ADC1 channel 0. When the reading is above `adc_threshold`, it stores that reading in `wakeup_result` and wakes the main CPU. A lower reading returns without a wake. Returning halts the ULP until the next timer tick.

## Sketch and ULP

On a cold boot the sketch calls `ulp_riscv_adc_init()` before `ulp_riscv_load_binary()`. It then sets a 1 second period and calls `ulp_riscv_run()`. On a later wake it prints `ulp_adc_threshold` and `ulp_wakeup_result` and sleeps again. `esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON)` keeps the ADC configuration while the main CPU sleeps.

`main()` calls `ulp_riscv_adc_read_channel()` (`ulp_riscv_adc_ulp_core.h`) and `ulp_riscv_wakeup_main_processor()` (`ulp_riscv_utils.h`). Returning from `main()` halts the ULP. The sketch reads the two globals as `ulp_adc_threshold` and `ulp_wakeup_result`.

These headers ship with the chip libraries. The same calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html) and in the [ESP-IDF ULP RISC-V guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp-risc-v.html).

## Building and Flashing

1. Open `AnalogRead.ino`.
2. Select ESP32-S2 or ESP32-S3.
3. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
Not a ULP-RISC-V wakeup, initializing it!
Entering deep sleep

ULP-RISC-V woke up the main CPU!
Threshold: high = 2000
Value = 2500 was above threshold
Entering deep sleep
```

With `GPIO1` grounded, the log stays on the first deep-sleep line. Above 2000 counts, a new pair of lines appears about once per second until the reading drops. On an ESP32-S2, 3.3 V prints 8191.

## Code Structure

1. **`setup()`** initializes the ADC and loads the ULP image on a cold boot. On an ADC wake it prints the threshold and the reading, then sleeps again.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** samples `GPIO1` and wakes the main CPU only when the raw reading is above 2000.

## Troubleshooting

- **Immediate repeated wakes**: `GPIO1` is above 2000, or it is floating. A finger on a neighboring pin can couple into an open GPIO1. Lower the voltage or tie the pin to GND.
- **No wake**: confirm the source is on `GPIO1`, shares GND, and the printed count would be above 2000. The ULP checks the pin once per second.
- **The value does not match a meter**: the printed number is the raw ADC count. On the ESP32-S2, 8191 means the input is at the top of the 13-bit range.

## Related Documentation

- [ULP RISC-V examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` and `example_config.h` are licensed under Unlicense OR CC0-1.0.
