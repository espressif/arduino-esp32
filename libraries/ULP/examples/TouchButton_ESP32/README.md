# TouchButton_ESP32

This example uses one original-ESP32 touch pad. A debounced press wakes the main CPU, the sketch prints that the wake came from `GPIO4`, and the main CPU returns to deep sleep. It does not drive an LED.

The FSM program reads the hardware count. A finger lowers that count. ESP32-S2 and ESP32-S3 use touch version 2 and the RISC-V ULP, so they have [TouchButton_S2_S3](../TouchButton_S2_S3/README.md).

## Supported Targets

| SoC | Pad | This sketch |
| --- | --- | --- |
| ESP32 | Channel 0, `GPIO4` | Yes |
| ESP32-S2, ESP32-S3 | Touch version 2 | Use `TouchButton_S2_S3` |
| C2, C3, C5, C6, C61, H2, P4, S31 | No FSM touch | Stops on `#error` |

## Features

- One pad, `GPIO4`
- Three FSM scans to accept a press, and three idle scans before the next press
- A hold wakes the main CPU once
- The sketch prints the GPIO that caused the wake

## Hardware Requirements

- ESP32 board
- A touch electrode on `GPIO4`, or a finger on that pad
- USB serial

## Pin Configuration

| | Channel | GPIO |
| --- | --- | --- |
| Wake pad | 0 | `GPIO4` |

`ESP_PD_DOMAIN_RTC_PERIPH` stays on so the touch controller keeps running in deep sleep.

## ULP Program

`ulp_fsm_main.h` is the FSM assembly. Each instruction has its C statement in a comment. The ULP timer runs it every 50 ms, and the program halts at the end of each scan. It reads the pad 0 count from `SENS_SAR_TOUCH_OUT1`. A count of 0 is ignored. A count below `threshold` is a press. `threshold` is the idle reading minus 1000, stored by the sketch as `ulp_threshold`. `touch_data` is exported as `ulp_touch_data` and is set to 1 for one accepted press. `active_count` and `latched` stay in RTC memory across the timer wakes.

The main CPU clears `ulp_touch_data` and prints the GPIO.

## Sketch and ULP

On a cold boot the sketch starts the touch controller, takes three measurements, and keeps the raw count. It then loads the FSM image and writes `ulp_threshold` after that load, because the load clears the FSM variables. The timer period is 50 ms. `ESP_PD_DOMAIN_RTC_PERIPH` stays on across deep sleep so the touch peripheral keeps scanning. After a wake, the sketch clears `ulp_touch_data`, prints `Woke from touch on GPIO4`, and sleeps again.

The FSM program uses `READ_RTC_REG` and `wake`. `ulp_load_binary()` and `ulp_run()` are the FSM calls from `ulp.h`. These headers ship with the chip libraries.

## Building and Flashing

1. Open `TouchButton_ESP32.ino`.
2. Leave `ulp_fsm_main.h` in the sketch folder.
3. Select an ESP32 board.
4. Upload and open the Serial Monitor at **115200**.
5. Touch `GPIO4`, release it, then touch it again.

The FSM program needs the `esp32ulp-elf` assembler on PATH, or under the ESP-IDF tools directory.

## Expected Output

```text
Not a ULP wake, initializing touch
Touch channel 0 on GPIO4
Entering deep sleep

Woke from touch on GPIO4
Entering deep sleep
```

## Code Structure

1. **`setup()`** starts touch version 1 on a cold boot, loads the FSM image, and sleeps. After a wake it prints the GPIO.
2. **`loop()`** does not run.
3. **`ulp_fsm_main.h`** debounces the pad and wakes the main CPU once per press.

## Troubleshooting

- **Build stops on `#error`**: this folder is the original ESP32 only.
- **`esp32ulp-elf-as` was not found**: install the ESP-IDF ULP FSM toolchain, or add its `bin` directory to PATH.
- **A tap does nothing**: the pad must stay below the threshold for three 50 ms scans.
- **Holding the pad wakes only once**: release it for three scans before the next press.
- **`Touch baseline is too low`**: the idle count was 1000 or less. Check the electrode on `GPIO4`.

## Related Documentation

- [ULP documentation](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html)
- [ESP32 ULP FSM](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/system/ulp.html)
- [ULP RISC-V examples](../README.md)
- [TouchButton_S2_S3](../TouchButton_S2_S3/README.md)

## License

This example is licensed under the Apache License, Version 2.0.
