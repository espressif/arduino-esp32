# LPPrint

This example prints from the LP core on the LP UART once per second. USB serial is only the startup log. The LP UART keeps printing if the main CPU later enters deep sleep.

## Supported Targets

| SoC | LP UART TX | LP UART RX |
| --- | --- | --- |
| ESP32-C5, ESP32-C6 | `GPIO5` | `GPIO4` |
| ESP32-P4 | `GPIO14` | `GPIO15` |
| ESP32-S31 | `GPIO2` | `GPIO3` |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No LP UART | — |

On the ESP32-S31 Function-Coreboard-1, `GPIO2` and `GPIO3` are on header J2. The LP UART is 115200 baud, 8N1.

## Features

- LP UART print while the main CPU is awake or asleep
- Prints with `lp_core_print_str()` and `lp_core_print_char()`
- Optional deep sleep, selected in the sketch

## Hardware Requirements

- One of the boards in the table
- USB-to-UART adapter: adapter RX to the LP UART TX pin, and GND connected

## Pin Configuration

Connect only TX and GND to see the LP output. RX is listed because it is the other pin of `LP_UART_NUM_0`.

## LP Program

There is no shared counter. `print_uint()` writes decimal digits with `lp_core_print_char()`. `lp_core_printf()` pulls in large helpers on chips without an LP ROM, so this example does not use it.

## Configuration

In `LPPrint.ino`:

```cpp
#define LP_PRINT_ENTER_DEEP_SLEEP 0
```

Leave it at `0` to keep the main CPU awake. Set it to `1` to call `esp_deep_sleep_start()` and confirm that the LP UART continues after USB serial stops.

## Sketch and LP core

The sketch calls `lp_core_uart_init()` on `LP_UART_NUM_0`, loads the image, and starts a 1 s LP timer. With deep sleep left off, the main CPU stays in `loop()` and USB serial only shows the startup lines. The banner is on the LP UART.

`main()` calls `lp_core_print_str()` and `lp_core_print_char()` (`ulp_lp_core_print.h`), then `lp_core_uart_tx_flush(LP_UART_NUM_0)` (`ulp_lp_core_uart.h`). The run count is `static`, so the sketch has no `ulp_` name for it. Returning from `main()` halts the LP core until the next second.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32c6/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `LPPrint.ino`.
2. Select ESP32-C5, C6, P4, or S31.
3. Upload.
4. Open the LP UART at **115200**. USB serial shows only the startup line unless deep sleep is left off.

## Expected Output

LP UART, once per second:

```text
Hello from the LP core!!
This program has run 1 times
**************************
```

The run count increases by one each second.

## Code Structure

1. **`setup()`** initializes `LP_UART_NUM_0`, loads the image, and starts a 1-second LP timer. Deep sleep is optional.
2. **`loop()`** is empty. With deep sleep off, the main CPU stays in `loop()` and does not print the LP text.
3. **`arduino_ulp_lp_code.h` `main()`** prints the banner and the run count.

## Troubleshooting

- **USB serial is silent after startup**: the text is on the LP UART pin, not the USB connector.
- **Nothing on the LP UART**: TX and RX are swapped, or the adapter is not at 115200.
- **The image is too large**: the build prints the image size and the reserve (13272 bytes on ESP32-C5 and ESP32-C6, 27776 on ESP32-P4 v3.00 or newer, 28032 on ESP32-P4 before v3.00, 29656 on ESP32-S31). This example prints with `lp_core_print_char()`.

## Related Documentation

- [LP Core examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0.
