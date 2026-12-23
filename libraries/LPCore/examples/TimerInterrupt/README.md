# TimerInterrupt

This example leaves the main CPU awake. The LP core enables its own timer interrupt, waits in `wfi`, and increments a shared counter every 500 ms.

## Supported Targets

| SoC | This sketch |
| --- | --- |
| ESP32-C5, ESP32-C6, ESP32-P4, ESP32-S31 | LP timer interrupt, 500 ms |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No LP core |

## Features

- No wiring and no deep sleep
- Count shared as `ulp_lp_timer_intr_count`
- The interrupt handler is `ulp_lp_core_lp_timer_intr_handler`

## Hardware Requirements

- One of the boards in the table
- USB serial

## Pin Configuration

None.

## LP Program

`lp_timer_intr_count` is exported as `ulp_lp_timer_intr_count`. The handler clears the timer interrupt, adds one, and arms the next wakeup for 500000 µs. `main()` enables interrupts and then stays in `wfi`, so this image does not halt between ticks.

## Sketch and LP core

The sketch loads the image and calls `ulp_lp_core_run()` with `ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU`. It does not enter deep sleep. `loop()` prints `ulp_lp_timer_intr_count` whenever it changes.

`main()` calls `ulp_lp_core_intr_enable()` (`ulp_lp_core_interrupts.h`), then `ulp_lp_core_lp_timer_set_wakeup_time(500000)` and `ulp_lp_core_lp_timer_intr_enable(true)` (`ulp_lp_core_lp_timer_shared.h`). The handler must be named `ulp_lp_core_lp_timer_intr_handler`. It clears the interrupt, increments the counter, and arms the next 500 ms wakeup. The sketch leaves `lp_timer_sleep_duration_us` unset, so returning from `main()` is not what schedules the timer.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32c6/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `TimerInterrupt.ino`.
2. Select ESP32-C5, C6, P4, or S31.
3. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
LP core loaded. The LP timer interrupt increments a shared counter.
Interrupt count: 1
Interrupt count: 2
Interrupt count: 3
```

## Code Structure

1. **`setup()`** loads the image, starts the LP core, and returns. The main CPU stays awake.
2. **`loop()`** prints `ulp_lp_timer_intr_count` whenever it changes (the loop polls every 100 ms).
3. **`arduino_ulp_lp_code.h`** holds `main()` and the timer ISR.

## Troubleshooting

- **The count stays at 0**: the LP core did not start. Check the serial line from `setup()` for a halt message.
- **This is not Periodic**: `Periodic` sleeps the main CPU. This sketch does not.

## Related Documentation

- [LP Core examples](../README.md)
- [Periodic](../Periodic/README.md)

## License

This example is licensed under the Apache License, Version 2.0.
