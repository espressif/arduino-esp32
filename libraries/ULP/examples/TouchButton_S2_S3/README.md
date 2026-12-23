# TouchButton_S2_S3

This example uses one touch pad on the ESP32-S2 or ESP32-S3. A debounced press wakes the main CPU, the sketch prints that the wake came from `GPIO1`, and the main CPU returns to deep sleep. It does not drive an LED.

The original ESP32 uses the FSM and touch version 1, so it has [TouchButton_ESP32](../TouchButton_ESP32/README.md).

## Supported Targets

| SoC | Pad | This sketch |
| --- | --- | --- |
| ESP32-S2, ESP32-S3 | Channel 1, `GPIO1` | Yes |
| ESP32 | FSM, touch version 1 | Use `TouchButton_ESP32` |
| C2, C3, C5, C6, C61, H2, P4, S31 | No ULP RISC-V touch | Stops on `#error` |

## Features

- One pad, `GPIO1`
- Three ULP scans to accept a press, and three idle scans before the next press
- A hold wakes the main CPU once
- The sketch prints the GPIO that caused the wake

## Hardware Requirements

- An ESP32-S2 or ESP32-S3 board
- A touch electrode on `GPIO1`, or a finger on that pad
- USB serial

## Pin Configuration

| | Channel | GPIO |
| --- | --- | --- |
| Wake pad | 1 | `GPIO1` |

Channel 0 is the internal denoise pad and has no GPIO. `ESP_PD_DOMAIN_RTC_PERIPH` stays on so the touch controller keeps running in deep sleep.

## ULP Program

The ULP timer runs `main()` every 50 ms. A press is `smooth - benchmark > 1000` on channel 1. `touch_data` is exported as `ulp_touch_data` and is set to 1 for one accepted press. `active_count` and `latched` are `static`, so the debounce state stays in the ULP image.

The main CPU clears `ulp_touch_data` and prints the GPIO.

## Sketch and ULP

On a cold boot the sketch starts the touch controller, loads the image, and starts a 50 ms ULP timer. `ESP_PD_DOMAIN_RTC_PERIPH` stays on across deep sleep so the touch peripheral keeps scanning. After a wake, the sketch clears `ulp_touch_data`, prints `Woke from touch on GPIO1`, and sleeps again.

`main()` calls `ulp_riscv_touch_pad_read_benchmark()` and `ulp_riscv_touch_pad_filter_read_smooth()` (`ulp_riscv_touch_ulp_core.h`). Three scans above the threshold call `ulp_riscv_wakeup_main_processor()` once. `active_count` and `latched` are `static`, so the debounce survives the halt between timer ticks.

These headers ship with the chip libraries. The same calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html).

## Building and Flashing

1. Open `TouchButton_S2_S3.ino`.
2. Select an ESP32-S2 or ESP32-S3 board.
3. Upload and open the Serial Monitor at **115200**.
4. Touch `GPIO1`, release it, then touch it again.

## Expected Output

```text
Not a ULP wake, initializing touch
Touch channel 1 on GPIO1
Entering deep sleep

Woke from touch on GPIO1
Entering deep sleep
```

## Code Structure

1. **`setup()`** starts touch version 2 on a cold boot, loads the ULP image, and sleeps. After a wake it prints the GPIO.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** debounces the pad and wakes the main CPU once per press.

## Troubleshooting

- **Build stops on `#error`**: use an ESP32-S2 or ESP32-S3 board.
- **A tap does nothing**: the pad must stay active for three 50 ms scans.
- **Holding the pad wakes only once**: release it for three scans before the next press.

## Related Documentation

- [ULP RISC-V examples](../README.md)
- [TouchButton_ESP32](../TouchButton_ESP32/README.md)

## License

This example is licensed under the Apache License, Version 2.0.
