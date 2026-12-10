# TouchButton_S31

This example uses one ESP32-S31 touch pad. A debounced press wakes the main CPU, the sketch prints that the wake came from `GPIO6`, and the main CPU returns to deep sleep. It does not drive an LED.

C5 and C6 have no touch sensor. P4 touch starts at channel 1 and has no configurable LP boot address, so it has [TouchButton_P4](../TouchButton_P4/README.md).

## Supported Targets

| SoC | Pad | This sketch |
| --- | --- | --- |
| ESP32-S31 | Channel 0, `GPIO6` | Yes |
| ESP32-P4 | Different touch map | Use `TouchButton_P4` |
| ESP32-C5, ESP32-C6 | No touch sensor | Stops on `#error` |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No LP-core touch | Stops on `#error` |

Touch pads on this chip are fixed to `GPIO6` through `GPIO19`. The ESP32-S31 Function-Coreboard-1 header J2 does not break those pins out, so this example cannot be wired on that header.

## Features

- One pad, `GPIO6`
- Three LP scans to accept a press, and three idle scans before the next press
- A hold wakes the main CPU once
- The sketch prints the GPIO that caused the wake

## Hardware Requirements

- ESP32-S31 board that brings `GPIO6` out to a pad
- USB serial

## Pin Configuration

| | Channel | GPIO |
| --- | --- | --- |
| Wake pad | 0 | `GPIO6` |

`ESP_PD_DOMAIN_RTC_PERIPH` stays on so the touch controller keeps running in deep sleep.

## LP Program

The LP timer runs `main()` every 50 ms. A press is `smooth[0] - benchmark[0] > 100` on channel 0. Each buffer has one word per enabled sample frequency. `touch_data` is exported as `ulp_touch_data` and is set to 1 for one accepted press. `active_count` and `latched` are `static`, so the debounce state stays in the LP image.

The main CPU clears `ulp_touch_data` and prints the GPIO.

## Sketch and LP core

On a cold boot the sketch starts the touch controller, runs the benchmark scans, loads the image, and starts a 50 ms LP timer. `ESP_PD_DOMAIN_RTC_PERIPH` stays on across deep sleep so the touch peripheral keeps scanning. After a wake, the sketch clears `ulp_touch_data`, prints `Woke from touch on GPIO6`, and sleeps again.

`main()` calls `lp_core_touch_pad_read_benchmark()` and `lp_core_touch_pad_filter_read_smooth()` (`ulp_lp_core_touch.h`). Three scans above the threshold call `ulp_lp_core_wakeup_main_processor()` once. `active_count` and `latched` are `static`, so the debounce survives the halt between timer ticks.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s31/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `TouchButton_S31.ino`.
2. Select an ESP32-S31 board.
3. Upload and open the Serial Monitor at **115200**.
4. Touch `GPIO6`, release it, then touch it again.

## Expected Output

```text
Not an LP-core wake, initializing touch
Touch channel 0 on GPIO6
Entering deep sleep

Woke from touch on GPIO6
Entering deep sleep
```

## Code Structure

1. **`setup()`** runs the touch version 3 benchmark on a cold boot, loads the LP image, and sleeps. After a wake it prints the GPIO.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** debounces the pad and wakes the main CPU once per press.

## Troubleshooting

- **Build stops on `#error`**: this folder is S31 only.
- **Function-Coreboard-1**: header J2 has no touch pad. `GPIO6` is not on that header.
- **A tap does nothing**: the pad must stay active for three 50 ms scans.

## Related Documentation

- [LP Core examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0.
