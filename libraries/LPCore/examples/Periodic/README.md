# Periodic

This example wakes the main CPU from deep sleep every 2 seconds. The LP core increments a shared counter and wakes the main CPU once per period.

## Supported Targets

| SoC | This sketch |
| --- | --- |
| ESP32-C5, ESP32-C6, ESP32-P4, ESP32-S31 | LP timer, 2 s period |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No LP core |

## Features

- No wiring
- Wake count shared as `ulp_lp_timer_intr_count`
- The LP core is stopped while the main CPU prints, so the count increases by 1 per wake

## Hardware Requirements

- One of the boards in the table
- USB serial

## Pin Configuration

None.

## LP Program

`lp_timer_intr_count` is a global, so the sketch reads it as `ulp_lp_timer_intr_count`. `main()` adds one, wakes the main CPU, and returns. Returning halts the LP core until the next timer tick.

The period is not in the LP file. The sketch sets `lp_timer_sleep_duration_us` to `2000000` in `ulp_lp_core_run()`.

## Sketch and LP core

On a cold boot the sketch loads the image. On every wake, including the first, it calls `ulp_lp_core_run()` with `ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER` and a 2 s period, enables ULP wakeup, and enters deep sleep. While it prints the count it calls `ulp_lp_core_stop()`, so the timer does not increment again before the next sleep.

`main()` adds one to `lp_timer_intr_count` and calls `ulp_lp_core_wakeup_main_processor()` (`ulp_lp_core_utils.h`). Returning from `main()` halts the LP core. The sketch reads the count as `ulp_lp_timer_intr_count`.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32c6/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `Periodic.ino`.
2. Select ESP32-C5, C6, P4, or S31.
3. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
Not a ULP wakeup, initializing periodic timer!
Entering deep sleep

ULP woke up the main CPU!
ULP periodic wake count: 1
Entering deep sleep

ULP woke up the main CPU!
ULP periodic wake count: 2
Entering deep sleep
```

## Code Structure

1. **`setup()`** loads the image on a cold boot. On a timer wake it stops the LP core, prints the count, and sleeps again.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** increments the shared count and wakes the main CPU.

## Troubleshooting

- **The count jumps by more than 1**: `ulp_lp_core_stop()` did not run before the print. The LP timer would otherwise keep counting while USB serial is still coming up.
- **No second line**: wait 2 seconds. USB serial can drop the first characters after deep sleep.

## Related Documentation

- [LP Core examples](../README.md)
- [TimerInterrupt](../TimerInterrupt/README.md) uses the same counter while the main CPU stays awake.

## License

This example is licensed under the Apache License, Version 2.0.
