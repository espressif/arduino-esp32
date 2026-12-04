# PinWake

This example wakes the main CPU from deep sleep when a button on an LP GPIO changes. The LP core stays halted until the pin event. It does not poll.

## Supported Targets

| SoC | Wake | Pin |
| --- | --- | --- |
| ESP32-C5, ESP32-C6, ESP32-P4 | Falling edge | `GPIO2` |
| ESP32-S31 | Low level. `SOC_RTC_GPIO_EDGE_WAKEUP_SUPPORTED` is unset | `GPIO2` |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No LP core | — |

On the ESP32-S31 Function-Coreboard-1, `GPIO2` is on header J2.

## Features

- LP GPIO wakeup with the internal pull-up enabled
- One wake per press, then the chip returns to deep sleep
- No LP timer polling

## Hardware Requirements

- One of the boards in the table
- A button from `GPIO2` to GND

## Pin Configuration

`GPIO2` is an input with `rtc_gpio_pullup_en`. Leave it open for a quiet serial log. Press it to GND to wake the chip.

On ESP32-S31, release the button before the sketch goes back to sleep. A level wakeup fires again while the pin is still low.

## LP Program

`main()` runs because `ULP_LP_CORE_WAKEUP_SOURCE_LP_IO` started the core. It wakes the main CPU and clears the GPIO interrupt status. There is no shared counter.

## Sketch and LP core

The sketch enables the RTC pull-up, loads the image with `ulp_lp_core_load_binary()`, and starts it with `ulp_lp_core_run()` using `ULP_LP_CORE_WAKEUP_SOURCE_LP_IO`. It then calls `esp_sleep_enable_ulp_wakeup()` and `esp_deep_sleep_start()`. The LP core stays halted until the pin event.

`main()` calls `ulp_lp_core_wakeup_main_processor()` (`ulp_lp_core_utils.h`) and `ulp_lp_core_gpio_clear_intr_status()` (`ulp_lp_core_gpio.h`), then returns. Returning halts the LP core. The sketch prints `ULP woke up the main CPU!` and sleeps again.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32c6/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `PinWake.ino`.
2. Select ESP32-C5, C6, P4, or S31.
3. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
Not a ULP wakeup, initializing LP IO wakeup on GPIO_2!
Entering deep sleep

ULP woke up the main CPU!
Entering deep sleep
```

With the button released, the log stays on the first deep-sleep line.

## Code Structure

1. **`setup()`** arms the RTC GPIO wakeup, loads the LP image, and enters deep sleep. After a pin wake it prints and sleeps again.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** reports the pin event to the main CPU.

## Troubleshooting

- **Immediate wake on S31**: the button is still held. Level wakeup needs the pin high before sleep.
- **No wake**: confirm the button is on `GPIO2` and shares GND with the board.

## Related Documentation

- [LP Core examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` is licensed under Unlicense OR CC0-1.0.
