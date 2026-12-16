# ULP Examples

These sketches run a second program from RTC slow memory while the main CPU
is in deep sleep. Two coprocessors are available:

- **ULP RISC-V** on the ESP32-S2 and ESP32-S3. The program is C in `arduino_ulp_lp_code.h`.
- **FSM ULP** on the original ESP32, the ESP32-S2, and the ESP32-S3. The program is FSM assembly in `ulp_fsm_main.h`.

`SketchName.ino` is the main CPU. The prebuild hook builds whichever of those
two files is in the sketch folder and embeds the image. The main CPU is
Xtensa. A RISC-V image is compiled with `riscv32-esp-elf-gcc`. An FSM image
is assembled with `esp32ulp-elf`.

On the ESP32-S2 and ESP32-S3 the two coprocessors share one RTC slow-memory
reserve of 4096 bytes and run one at a time. The original ESP32 reserve is
512 bytes, and that chip has the FSM only. A sketch can contain both files.
`Mixed_FSM_RISCV_Counter` loads the FSM image, stops it, then loads the
RISC-V image into the same reserve.

## Supported Targets

| SoC | ULP RISC-V | FSM ULP | In these examples |
| --- | --- | --- | --- |
| ESP32 | No | Yes | `FSM_SmoothBlink`, `TouchButton_ESP32` |
| ESP32-S2 | Yes | Yes | GPIO wakeup, timer, ADC, RTC I2C, bit-banged UART, 1-Wire, touch, FSM |
| ESP32-S3 | Yes | Yes | GPIO wakeup, timer, ADC, RTC I2C, bit-banged UART, touch, FSM |
| ESP32-C2, ESP32-C3, ESP32-C5, ESP32-C6, ESP32-C61, ESP32-H2, ESP32-P4, ESP32-S31 | No | No | Every sketch in this folder stops on `#error` |

## Coprocessor source files

The sketch does not `#include` the coprocessor program. Leave the file in
the sketch folder and include the generated image header instead.

| File | Coprocessor | Language |
| --- | --- | --- |
| `arduino_ulp_lp_code.h` | ULP RISC-V, S2 and S3 | C. The hook compiles it with `riscv32-esp-elf-gcc -x c` and defines `IS_ULP_COCPU`. RISC-V instructions go in this same file as `__asm__` statements. |
| `ulp_fsm_main.h` | FSM, ESP32, S2, and S3 | FSM assembly (`move`, `ld`, `st`, `add`, `sub`, `jump`, `jumpr`, `halt`, `wake`). The hook preprocesses this header and assembles it with `esp32ulp-elf-as`. Use `/* */` comments. |

A global in either file is visible to the sketch as `ulp_<name>`. A `static`
variable in the C file stays inside the RISC-V image. The FSM entry label
`entry` is `ulp_entry`, and `ulp_run()` takes `&ulp_entry - RTC_SLOW_MEM`.

The RISC-V C file can call the headers published under
`tools/esp32-arduino-libs/<chip>/include/ulp/ulp_riscv/ulp_core/include/`.
`main()` runs once when the ULP timer or a GPIO wakeup starts the
coprocessor. Returning from `main()` halts it until the next wakeup. The
guard at the top of `arduino_ulp_lp_code.h` rejects an include from the
sketch.

The calls used inside those files are listed in the [ULP documentation](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html).

The hook assembles only `ulp_fsm_main.h`, and that assembler accepts the FSM
instruction set. A `.S` file in the sketch folder is compiled for the Xtensa
main CPU.

## Examples

| Example | Chips | What it does |
| --- | --- | --- |
| [PinWake](PinWake/README.md) | S2, S3 | A button on GPIO0 wakes the main CPU from deep sleep. |
| [Periodic](Periodic/README.md) | S2, S3 | The ULP timer wakes the main CPU every 2 seconds. |
| [RISCV_AsmCounter](RISCV_AsmCounter/README.md) | S2, S3 | The same 2-second wake. The increment is RISC-V assembly in `arduino_ulp_lp_code.h`, with a C statement beside each instruction. |
| [AnalogRead](AnalogRead/README.md) | S2, S3 | GPIO1 wakes the main CPU when the ADC reading is above 2000. |
| [I2C_BMP180](I2C_BMP180/README.md) | S2, S3 | A BMP180 on GPIO3 and GPIO2 wakes the main CPU above a raw temperature or pressure limit. |
| [LPPrint](LPPrint/README.md) | S2, S3 | The ULP prints a count on GPIO4 while the main CPU is in deep sleep. |
| [DS18B20](DS18B20/README.md) | S2 | A DS18B20 on GPIO4 wakes the main CPU above 32.5 °C. The ULP program is C. |
| [Interrupts](Interrupts/README.md) | S2, S3 | The ULP handles its own software and GPIO interrupts. This is not PinWake. |
| [Mixed_FSM_RISCV_Counter](Mixed_FSM_RISCV_Counter/README.md) | S2, S3 | The FSM counts from 0 to 100, the RISC-V ULP continues to 500, and the main CPU finishes at 1500. |
| [FSM_SmoothBlink](FSM_SmoothBlink/README.md) | ESP32, S2, S3 | The FSM fades GPIO2. The main CPU changes the fade time every 5 seconds of deep sleep. |
| [RISCV_SmoothBlink](RISCV_SmoothBlink/README.md) | S2, S3 | The RISC-V ULP fades GPIO2. The main CPU changes the fade time every 5 seconds of deep sleep. |
| [TouchButton_S2_S3](TouchButton_S2_S3/README.md) | S2, S3 | A debounced touch on GPIO1 wakes the main CPU once per press. |
| [TouchButton_ESP32](TouchButton_ESP32/README.md) | ESP32 | The FSM debounces a touch on GPIO4 and wakes the main CPU once per press. |

## Building and Flashing

1. Open the example `.ino` in the Arduino IDE.
2. Leave `arduino_ulp_lp_code.h`, `ulp_fsm_main.h`, or both in the sketch folder.
3. Select a board listed for that example. RISC-V sketches accept the ESP32-S2 and ESP32-S3. `FSM_SmoothBlink` also accepts the original ESP32. `TouchButton_ESP32` is the original ESP32. `Mixed_FSM_RISCV_Counter` needs both coprocessors, so it is the ESP32-S2 or ESP32-S3.
4. Upload the sketch and open the Serial Monitor at **115200** baud.

The ULP image is built automatically before the Arduino sketch is compiled.
There is no separate menu option and no second flash image.

## Troubleshooting

- **Build stops on `#error`**: the message names the coprocessor that sketch needs. RISC-V sketches need an ESP32-S2 or ESP32-S3. `FSM_SmoothBlink` also accepts the original ESP32. `TouchButton_ESP32` needs the original ESP32. `Mixed_FSM_RISCV_Counter` needs both coprocessors.
- **The build reports an Xtensa `-march` error**: the ULP image must use the
  RISC-V compiler shipped in the core, not the main CPU compiler.
- **No wakeup**: check the GPIO0 button wiring and keep the RTC peripheral
  power domain enabled.
- **USB serial goes quiet after deep sleep**: the main CPU is sleeping; it
  prints again after the ULP wakeup.

## License

These examples are licensed under the Apache License, Version 2.0, except
where a source file states another SPDX license.
