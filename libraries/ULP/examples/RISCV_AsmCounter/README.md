# RISCV_AsmCounter

This example wakes the main CPU from deep sleep every 2 seconds. It is `Periodic` with the counter increment written in RISC-V assembly inside `arduino_ulp_lp_code.h`. Each instruction has the matching C statement in a comment.

## Supported Targets

| SoC | Wake | Period |
| --- | --- | --- |
| ESP32-S2, ESP32-S3 | ULP timer | 2 s |
| ESP32, C2, C3, C5, C6, C61, H2, P4, S31 | No ULP RISC-V coprocessor | — |

## Features

- No wiring
- The increment is four RISC-V instructions: `la`, `lw`, `addi`, `sw`
- Wake count shared as `ulp_wake_count`
- The ULP timer is stopped while the main CPU prints, so the count increases by 1 per wake

## Hardware Requirements

- An ESP32-S2 or ESP32-S3 board
- USB serial

## Pin Configuration

None.

## ULP Program

`wake_count` is a global, so the sketch reads it as `ulp_wake_count`. `main()` adds one with this sequence, then wakes the main CPU and returns. Returning halts the ULP until the next timer tick.

```c
__asm__ volatile (
    "la   t0, wake_count\n"  /* uint32_t *p = &wake_count; */
    "lw   t1, 0(t0)\n"       /* uint32_t value = *p; */
    "addi t1, t1, 1\n"       /* value = value + 1; */
    "sw   t1, 0(t0)\n"       /* *p = value; */
);
```

`t0` holds the address and `t1` holds the value. The C comments are outside the instruction strings. The assembler sees only the four RISC-V lines. The wake of the main CPU stays `ulp_riscv_wakeup_main_processor()`, because that call writes the chip's RTC register.

The period is not in the ULP file. The sketch calls `ulp_set_wakeup_period(0, 2000000)` before `ulp_riscv_run()`.

## Sketch and ULP

On a cold boot the sketch loads the image with `ulp_riscv_load_binary()`. On every wake, including the first, it sets the 2 s period and calls `ulp_riscv_run()`, then `esp_sleep_enable_ulp_wakeup()` and `esp_deep_sleep_start()`. `ulp_riscv_run()` also runs `main()` once while it selects the coprocessor. The sketch puts `ulp_wake_count` back after that run, because deep sleep clears its wakeup and the timer run is the one that should count. While it prints the count it calls `ulp_riscv_timer_stop()`, so the timer does not increment again before the next sleep.

These headers ship with the chip libraries. The same calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html) and in the [ESP-IDF ULP RISC-V guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp-risc-v.html).

## Building and Flashing

1. Open `RISCV_AsmCounter.ino`.
2. Leave `arduino_ulp_lp_code.h` in the sketch folder.
3. Select ESP32-S2 or ESP32-S3.
4. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
Not a ULP-RISC-V wakeup, initializing assembly counter!
Entering deep sleep

ULP-RISC-V woke up the main CPU!
ULP assembly wake count: 1
Entering deep sleep

ULP-RISC-V woke up the main CPU!
ULP assembly wake count: 2
Entering deep sleep
```

The count increases by 1 about every 2 seconds.

## Code Structure

1. **`setup()`** loads the image on a cold boot. On a timer wake it stops the ULP timer, prints the count, and sleeps again.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** increments the shared count in assembly and wakes the main CPU.

## Troubleshooting

- **The count jumps by 2**: `ulp_riscv_run()` ran `main()` once before the timer period, and that run was left in `ulp_wake_count`. The sketch discards it before deep sleep.
- **No second line**: wait 2 seconds. Serial can drop the first characters after deep sleep.

## Related Documentation

- [Periodic](../Periodic/README.md) is the same wake, with the increment written in C.
- [ULP examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` is licensed under the Apache License, Version 2.0.
