# LPPrint

This example prints from the ULP RISC-V coprocessor while the main CPU is in deep sleep. The ULP bit-bangs a UART transmit line on GPIO4. The board's USB serial only shows the main CPU going to sleep.

## Supported Targets

| SoC | Output | Pin |
| --- | --- | --- |
| ESP32-S2, ESP32-S3 | 9600 8N1, once per second | `GPIO4` TX |
| ESP32, C2, C3, C5, C6, C61, H2, P4, S31 | No ULP RISC-V coprocessor | — |

## Features

- A count printed by the ULP during deep sleep
- No wake of the main CPU
- Bit-banged TX, not a hardware UART

## Hardware Requirements

- An ESP32-S2 or ESP32-S3 board
- A second USB-to-serial adapter with 3.3 V inputs
- USB serial for the board, used only to see the main CPU sleep

## Pin Configuration

| Board | Adapter |
| --- | --- |
| `GPIO4` | RX |
| GND | GND |

Open the adapter at **9600** baud, 8 data bits, no parity, 1 stop bit. The published ULP runtime is built for 9600. `GPIO4` is an open-drain output with the internal pull-up enabled by the ULP program.

The main CPU's USB serial is a different port, at 115200. It does not show the count.

## ULP Program

`main()` initializes the bit-banged UART and does not return. Each pass prints `Hello World from ULP-RISCV!` and `Cnt: 0x` plus the count in hex, then waits 1 second. The sketch's 20 ms timer only starts the program. The 1 second wait is inside the loop.

## Sketch and ULP

On a cold boot the sketch loads the image with `ulp_riscv_load_binary()`, sets the 20 ms period, and calls `ulp_riscv_run()`. It then enables ULP wakeup and enters deep sleep. `esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON)` keeps the pad powered. The ULP does not call `ulp_riscv_wakeup_main_processor()`, so the board's USB serial stays on the deep-sleep line.

`main()` calls `ulp_riscv_uart_init()` and `ulp_riscv_uart_putc()` (`ulp_riscv_uart_ulp_core.h`) and `ulp_riscv_print_str()` / `ulp_riscv_print_hex()` (`ulp_riscv_print.h`).

These headers ship with the chip libraries. The same calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html) and in the [ESP-IDF ULP RISC-V guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp-risc-v.html).

## Building and Flashing

1. Open `LPPrint.ino`.
2. Select ESP32-S2 or ESP32-S3.
3. Upload and open the Serial Monitor at **115200**.
4. Open the second adapter at **9600**.

## Expected Output

Board USB serial, 115200:

```text
Not a ULP-RISC-V wakeup, initializing it!
ULP UART TX is GPIO4
ULP UART baud rate is 9600
Entering deep sleep
```

Second adapter, 9600, from GPIO4:

```text
Hello World from ULP-RISCV!
Cnt: 0x00000000
Hello World from ULP-RISCV!
Cnt: 0x00000001
```

The count increases by 1 about once per second while the main CPU stays asleep.

## Code Structure

1. **`setup()`** loads the ULP image, prints the TX pin and the baud rate from `CONFIG_ULP_RISCV_UART_BAUDRATE`, and enters deep sleep.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** prints the count forever on `GPIO4`.

## Troubleshooting

- **The board serial stays on the deep-sleep line**: that is this example. Read `GPIO4` with the second adapter.
- **Nothing on GPIO4**: confirm the adapter RX is on `GPIO4`, GND is shared, and the adapter is 3.3 V and set to 9600.
- **Garbled characters**: the runtime baud rate is 9600. A faster adapter setting will not match it.

## Related Documentation

- [ULP RISC-V examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `example_config.h` is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` is licensed under Unlicense OR CC0-1.0.
