# TouchButton_P4

This example uses one ESP32-P4 touch pad. A debounced press wakes the main CPU, the sketch prints that the wake came from `GPIO2`, and the main CPU returns to deep sleep. It does not drive an LED.

C5 and C6 have no touch sensor. S31 touch uses a different channel map and a configurable LP boot address, so it has [TouchButton_S31](../TouchButton_S31/README.md).

## Supported Targets

| SoC | Pad | This sketch |
| --- | --- | --- |
| ESP32-P4 | Channel 1, `GPIO2` | Yes |
| ESP32-S31 | Different touch map | Use `TouchButton_S31` |
| ESP32-C5, ESP32-C6 | No touch sensor | Stops on `#error` |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No LP-core touch | Stops on `#error` |

## Features

- One pad, `GPIO2`
- Three LP scans to accept a press, and three idle scans before the next press
- A hold wakes the main CPU once
- The sketch prints the GPIO that caused the wake

## Hardware Requirements

- ESP32-P4 board
- A touch electrode on `GPIO2`, or a finger on that pad
- USB serial

## Pin Configuration

| | Channel | GPIO |
| --- | --- | --- |
| Wake pad | 1 | `GPIO2` |

`ESP_PD_DOMAIN_RTC_PERIPH` stays on so the touch controller keeps running in deep sleep.

## LP Program

The LP timer runs `main()` every 50 ms. A press is `smooth[0] - benchmark[0] > 100` on channel 1. Each buffer has one word per enabled sample frequency. `touch_data` is exported as `ulp_touch_data` and is set to 1 for one accepted press. `active_count` and `latched` are `static`, so the debounce state stays in the LP image.

The main CPU clears `ulp_touch_data` and prints the GPIO.

## Sketch and LP core

On a cold boot the sketch starts the touch controller, runs the benchmark scans, loads the image, and starts a 50 ms LP timer. `ESP_PD_DOMAIN_RTC_PERIPH` stays on across deep sleep so the touch peripheral keeps scanning. After a wake, the sketch clears `ulp_touch_data`, prints `Woke from touch on GPIO2`, and sleeps again.

`main()` calls `lp_core_touch_pad_read_benchmark()` and `lp_core_touch_pad_filter_read_smooth()` (`ulp_lp_core_touch.h`). Three scans above the threshold call `ulp_lp_core_wakeup_main_processor()` once. `active_count` and `latched` are `static`, so the debounce survives the halt between timer ticks.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `TouchButton_P4.ino`.
2. Select an ESP32-P4 board.
3. Upload and open the Serial Monitor at **115200**.
4. Touch `GPIO2`, release it, then touch it again.

## Expected Output

```text
Not an LP-core wake, initializing touch
Touch channel 1 on GPIO2
Entering deep sleep

Woke from touch on GPIO2
Entering deep sleep
```

## Code Structure

1. **`setup()`** runs the touch version 3 benchmark on a cold boot, loads the LP image, and sleeps. After a wake it prints the GPIO.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** debounces the pad and wakes the main CPU once per press.

## Troubleshooting

- **Build stops on `#error`**: this folder is P4 only.
- **A tap does nothing**: the pad must stay active for three 50 ms scans.
- **Holding the pad wakes only once**: release it for three scans before the next press.

## Related Documentation

- [LP Core examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0.
