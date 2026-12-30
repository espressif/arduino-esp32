# PinWake

This example wakes the main CPU from deep sleep when a button on GPIO0 goes low. The ULP RISC-V coprocessor stays halted until that pin event. It does not poll.

## Supported Targets

| SoC | Wake | Pin |
| --- | --- | --- |
| ESP32-S2, ESP32-S3 | Low level | `GPIO0` |
| ESP32, C2, C3, C5, C6, C61, H2, P4, S31 | No ULP RISC-V coprocessor | — |

`GPIO0` is a bootstrap pin. Release the button before reset.

## Features

- GPIO wakeup through the ULP RISC-V coprocessor
- One wake per press, then the chip returns to deep sleep
- No ULP timer polling

## Hardware Requirements

- An ESP32-S2 or ESP32-S3 board
- The board button on `GPIO0`, or a button from `GPIO0` to GND

## Pin Configuration

Use the button already wired to `GPIO0` on the development board. A separate button connects `GPIO0` to GND.

The sketch enables the internal pull-up, so a released button stays high while the chip sleeps. The wakeup is level triggered. Release the button before the sketch goes back to sleep. Holding it low wakes the chip again.

## ULP Program

`main()` runs because `ULP_RISCV_WAKEUP_SOURCE_GPIO` started the coprocessor. It wakes the main CPU, waits 500 ms so the button can be released, and clears the GPIO wakeup status. There is no shared counter.

## Sketch and ULP

The sketch configures `GPIO0` as an input with the internal pull-up enabled, loads the image with `ulp_riscv_load_binary()`, and starts it with `ulp_riscv_config_and_run()` using `ULP_RISCV_WAKEUP_SOURCE_GPIO`. It then calls `esp_sleep_enable_ulp_wakeup()` and `esp_deep_sleep_start()`. The ULP stays halted until the pin event.

`main()` calls `ulp_riscv_wakeup_main_processor()` and `ulp_riscv_gpio_wakeup_clear()` (`ulp_riscv_utils.h`), then returns. Returning halts the ULP. The sketch prints `ULP-RISC-V woke up the main CPU!` and sleeps again.

These headers ship with the chip libraries. The same calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html) and in the [ESP-IDF ULP RISC-V guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp-risc-v.html).

## Building and Flashing

1. Open `PinWake.ino`.
2. Select ESP32-S2 or ESP32-S3.
3. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
Not a ULP-RISC-V wakeup, initializing it!
Entering deep sleep

ULP-RISC-V woke up the main CPU!
Entering deep sleep
```

With the button released, the log stays on the first deep-sleep line.

## Code Structure

1. **`setup()`** arms the GPIO wakeup, loads the ULP image, and enters deep sleep. After a pin wake it prints and sleeps again.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** reports the pin event to the main CPU.

## Troubleshooting

- **Immediate wake**: the button is still held, or the USB-UART adapter is driving `GPIO0` low. Level wakeup needs the pin high before sleep. The internal pull-up cannot override a pin that is driven low.
- **No wake**: confirm the button is on `GPIO0` and shares GND with the board.
- **Board does not boot**: `GPIO0` was held low during reset. Release it and reset again.

## Related Documentation

- [ULP RISC-V examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` is licensed under Unlicense OR CC0-1.0.
