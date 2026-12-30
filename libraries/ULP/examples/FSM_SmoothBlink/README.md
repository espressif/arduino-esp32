# FSM_SmoothBlink

This example fades an LED on GPIO2 while the main CPU is in deep sleep. The ULP FSM program does the PWM. The main CPU changes the fade time every 5 seconds.

## Supported Targets

| SoC | Wake | Pin |
| --- | --- | --- |
| ESP32, ESP32-S2, ESP32-S3 | Timer, every 5 seconds | `GPIO2` output |
| C2, C3, C5, C6, C61, H2, P4, S31 | No FSM ULP | — |

## Features

- One FSM program, loaded once
- PWM duty from 0 to 100, stepping by 2
- Fade repeat count from 5 to 195, stepping by 10

## Hardware Requirements

- An ESP32, ESP32-S2, or ESP32-S3 board
- An LED on GPIO2, with a series resistor to GND
- USB serial

Boards that already wire an LED to GPIO2 need no extra parts.

## Pin Configuration

GPIO2 is an RTC GPIO on these chips. The sketch switches it to the RTC controller and drives it as an output. The FSM sets and clears that RTC output bit.

## ULP Program

`ulp_fsm_main.h` is the FSM assembly. `duty` and `direction` stay in RTC slow memory. `fade_delay` is the value the sketch changes. Each instruction has its C statement in a comment. `jumpr` compares `R0`, so the value under test is copied into `R0` first.

Each pass turns GPIO2 on for `duty` loop counts and off for `100 - duty` counts, and repeats that `fade_delay` times. A stored delay of 0 is used as 1, so the repeat count cannot wrap. The duty then moves by 2. It reverses at 0 and at 100.

The program does not halt and does not wake the main CPU. The timer does that.

## Sketch and ULP

`setup()` keeps the RTC peripheral powered during deep sleep, because that is the domain that owns GPIO2. The first boot loads `ulp_fsm_image` with `ulp_load_binary()`, writes `ulp_fade_delay`, and starts the program at `ulp_entry`. Later wakes only change `ulp_fade_delay`. The FSM is still running, and it reads that variable on its next fade step.

The chip then sleeps for 5 seconds. After wake, the delay increases by 10 until it passes 195, then it returns to 5.

`ulp_load_binary()` and `ulp_run()` are the FSM calls from `ulp.h`. These headers ship with the chip libraries.

## Building and Flashing

1. Open `FSM_SmoothBlink.ino`.
2. Leave `ulp_fsm_main.h` in the sketch folder.
3. Select an ESP32, ESP32-S2, or ESP32-S3 board.
4. Upload and open the Serial Monitor at **115200**.

The FSM program is assembled with the `esp32ulp-elf` toolchain bundled with the core (installed under `tools/esp32ulp-elf`); no separate ESP-IDF install is needed.

## Expected Output

```text
Smooth blink fade delay 5
Entering deep sleep
Smooth blink fade delay 15
Entering deep sleep
```

The delay continues in steps of 10 through 195, then returns to 5. The LED fades while the serial line is quiet. On ESP32-S2 and ESP32-S3 the USB serial disconnects for those 5 seconds and connects again for the next line.

## Code Structure

1. **`setup()`** loads the FSM image on the first boot, updates `ulp_fade_delay`, and enters deep sleep.
2. **`loop()`** does not run.
3. **`ulp_fsm_main.h`** contains the FSM assembly that pulses GPIO2 and steps the duty.

## Troubleshooting

- **Build stops on `#error`**: use an ESP32, ESP32-S2, or ESP32-S3 board.
- **`esp32ulp-elf-as` was not found**: the bundled `esp32ulp-elf` toolchain is missing from the core tools install; reinstall the core, or add an `esp32ulp-elf` `bin` directory to PATH.
- **The LED stays off**: confirm the LED is on GPIO2 and that its other side returns to GND through a resistor.
- **USB serial stays quiet**: the main CPU is in deep sleep. It prints again after 5 seconds.

## Related Documentation

- [ULP documentation](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html)
- [ESP32 ULP FSM](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/system/ulp.html)
- [ESP32-S2 ULP FSM](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s2/api-reference/system/ulp.html)
- [ESP32-S3 ULP FSM](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp.html)
- [ULP RISC-V examples](../README.md)
- [RISCV_SmoothBlink](../RISCV_SmoothBlink/README.md)

## License

This example is licensed under the Apache License, Version 2.0. `ulp_fsm_main.h` is licensed under the Unlicense OR CC0-1.0.
