# Mixed_FSM_RISCV_Counter

This example counts from 0 to 1500 in three stages. The ULP FSM counts from 0 to 100, the ULP RISC-V coprocessor continues from 100 to 500, and the main CPU finishes at 1500. The two coprocessors share one RTC slow-memory reserve and run one after the other.

## Supported Targets

| SoC | Wake | Pins |
| --- | --- | --- |
| ESP32-S2, ESP32-S3 | ULP, twice, from light sleep | None |
| ESP32, C2, C3, C5, C6, C61, H2, P4, S31 | No ULP FSM and RISC-V pair | — |

## Features

- No wiring
- FSM stage ends at 100
- RISC-V stage ends at 500
- Main CPU stage ends at 1500

## Hardware Requirements

- An ESP32-S2 or ESP32-S3 board
- USB serial

## Pin Configuration

None.

## ULP Program

`ulp_fsm_main.h` contains the FSM assembly that keeps `fsm_counter` in RTC memory. Each instruction has its C statement in a comment. Each timer wake adds one. At 100 it wakes the main CPU and halts. The sketch reads that value as `ulp_fsm_counter`.

`arduino_ulp_lp_code.h` keeps `riscv_counter`. Each timer wake adds one. At 500 it wakes the main CPU and halts. The sketch reads that value as `ulp_riscv_counter`.

The FSM period is 10 ms. The RISC-V period is 1 ms. Both are set in the sketch.

## Sketch and ULP

`setup()` enables ULP wakeup, loads the FSM image with `ulp_load_binary()`, and starts it with `ulp_run()`. The entry point is `ulp_entry`. Light sleep returns when the FSM reaches 100. `ulp_timer_stop()` runs before the next load, and the sketch keeps the value 100.

`ulp_riscv_load_binary()` then replaces the FSM image in the same reserve. The sketch writes the saved 100 into `ulp_riscv_counter` after that load and starts the RISC-V coprocessor with `ulp_riscv_run()`. Light sleep returns at 500. `ulp_riscv_timer_stop()` runs, and the main CPU counts from that value to 1500.

`ulp_load_binary()`, `ulp_run()`, and `ulp_timer_stop()` are the FSM calls. `ulp_riscv_load_binary()`, `ulp_riscv_run()`, and `ulp_riscv_timer_stop()` are the RISC-V calls. These headers ship with the chip libraries. The RISC-V calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html).

## Building and Flashing

1. Open `Mixed_FSM_RISCV_Counter.ino`.
2. Select ESP32-S2 or ESP32-S3.
3. Upload and open the Serial Monitor at **115200**.

The FSM program needs the `esp32ulp-elf` assembler on PATH, or under the ESP-IDF tools directory. The RISC-V program uses the compiler shipped with this core.

## Expected Output

```text
Mixed FSM and RISC-V counter
Step 1: Starting ULP FSM to count from 0 to 100...
HP core woken up by: ULP
ULP FSM completed. Counter value: 100
Step 2: Starting ULP RISC-V to count from 100 to 500...
HP core woken up by: ULP
ULP RISC-V completed. Counter value: 500
Step 3: Main CPU counting from 500 to 1500...
Main CPU completed. Final counter value: 1500
```

The FSM stage takes about one second. The RISC-V stage takes less than one second. The three final values are 100, 500, and 1500.

## Code Structure

1. **`setup()`** loads the FSM image, sleeps until 100, loads the RISC-V image, sleeps until 500, then counts to 1500.
2. **`loop()`** does not run.
3. **`ulp_fsm_main.h`** contains the FSM assembly that adds one to `fsm_counter` until it reaches 100.
4. **`arduino_ulp_lp_code.h` `main()`** adds one to `riscv_counter` until it reaches 500.

## Troubleshooting

- **Build stops on `#error`**: use an ESP32-S2 or ESP32-S3 board.
- **`esp32ulp-elf-as` was not found**: install the ESP-IDF ULP FSM toolchain, or add its `bin` directory to PATH.
- **The first wake never arrives**: wait about two seconds. The FSM period is 10 ms and it counts to 100.
- **The counter is not 100 or 500**: the two programs must stay in this order. The RISC-V load replaces the FSM image, so the sketch copies 100 across after that load.

## Related Documentation

- [ULP RISC-V examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` and `ulp_fsm_main.h` are licensed under the Unlicense OR CC0-1.0.
