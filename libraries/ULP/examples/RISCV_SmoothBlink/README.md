# RISCV_SmoothBlink

This example fades an LED on GPIO2 while the main CPU is in deep sleep. The ULP RISC-V program does the PWM. The main CPU changes the fade time every 5 seconds.

## Supported Targets

| SoC | Wake | Pin |
| --- | --- | --- |
| ESP32-S2, ESP32-S3 | Timer, every 5 seconds | `GPIO2` output |
| ESP32, C2, C3, C5, C6, C61, H2, P4, S31 | No ULP RISC-V coprocessor | — |

## Features

- One RISC-V program, loaded once
- PWM duty from 0 to 100, stepping by 2
- Fade repeat count from 5 to 195, stepping by 10
- Each PWM count lasts 10 microseconds

## Hardware Requirements

- An ESP32-S2 or ESP32-S3 board
- An LED on GPIO2, with a series resistor to GND
- USB serial

Boards that already wire an LED to GPIO2 need no extra parts.

## Pin Configuration

GPIO2 is an RTC GPIO on these chips. The sketch switches it to the RTC controller. The ULP program enables that output and drives it.

## ULP Program

`main()` configures GPIO2 and does not return. `fade_delay` is the value the sketch changes. The sketch reads it as `ulp_fade_delay`.

Each pass turns GPIO2 on for `duty` counts and off for `100 - duty` counts, and repeats that `fade_delay` times. A stored delay of 0 is used as 1, so the repeat count cannot wrap. Each count waits 10 microseconds. The duty then moves by 2. It reverses at 0 and at 100.

The 20 ms ULP timer only launches `main()`. The fade time comes from the loop.

## Sketch and ULP

`setup()` keeps the RTC peripheral powered during deep sleep, because that is the domain that owns GPIO2. The first boot loads the image with `ulp_riscv_load_binary()`, writes `ulp_fade_delay`, and starts the program with `ulp_riscv_run()`. Later wakes only change `ulp_fade_delay`. The coprocessor is still running, and it reads that variable on its next fade step.

The chip then sleeps for 5 seconds. After wake, the delay increases by 10 until it passes 195, then it returns to 5.

`ulp_riscv_load_binary()`, `ulp_riscv_run()`, and `ulp_set_wakeup_period()` are the RISC-V calls. `ulp_riscv_gpio_output_level()` and `ulp_riscv_delay_us()` run on the coprocessor. These headers ship with the chip libraries. The same calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html).

## Building and Flashing

1. Open `RISCV_SmoothBlink.ino`.
2. Leave `arduino_ulp_lp_code.h` in the sketch folder.
3. Select an ESP32-S2 or ESP32-S3 board.
4. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
RISC-V smooth blink fade delay 5
Entering deep sleep
RISC-V smooth blink fade delay 15
Entering deep sleep
```

The delay continues in steps of 10 through 195, then returns to 5. The LED fades while the serial line is quiet. On these chips the USB serial disconnects for those 5 seconds and connects again for the next line.

## Code Structure

1. **`setup()`** loads the RISC-V image on the first boot, updates `ulp_fade_delay`, and enters deep sleep.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** pulses GPIO2 and steps the duty.

## Troubleshooting

- **Build stops on `#error`**: use an ESP32-S2 or ESP32-S3 board.
- **The LED stays off**: confirm the LED is on GPIO2 and that its other side returns to GND through a resistor.
- **USB serial stays quiet**: the main CPU is in deep sleep. It prints again after 5 seconds.

## Related Documentation

- [ULP RISC-V examples](../README.md)
- [FSM_SmoothBlink](../FSM_SmoothBlink/README.md)

## License

This example is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` is licensed under the Unlicense OR CC0-1.0.
