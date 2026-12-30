# Mailbox

This example sends 32-bit messages between the LP core and the main CPU. The LP core sends ten values. The main CPU squares each one and sends the squares back. The LP core adds those squares. The printed total is 2957.

## Supported Targets

| SoC | This sketch |
| --- | --- |
| ESP32-P4, ESP32-S31 | Hardware LP mailbox |
| ESP32-C5, ESP32-C6 | This example requires the hardware mailbox, not compatible |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No LP mailbox |

On C5 and C6, [Periodic](../Periodic/README.md) and [TimerInterrupt](../TimerInterrupt/README.md) are the shared-memory examples.

## Features

- No wiring
- Hardware mailbox on P4 and S31
- The main CPU side of the exchange is `mailbox_hp.c`

## Hardware Requirements

- ESP32-P4 or ESP32-S31
- USB serial

## Pin Configuration

None.

## LP Program

Messages go through `lp_core_mailbox_send()` and `lp_core_mailbox_receive()`. The values are 2, 5, 7, 9, 11, 13, 17, 23, 27, and 31. Their squares sum to 2957.

`mailbox_exchange()` waits 100 ms after the LP core starts, then initializes the mailbox.

## Sketch and LP core

The sketch loads the image, starts the LP core with `ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU`, and calls `mailbox_exchange()` in `mailbox_hp.c` (which waits 100 ms for the LP core to initialize the mailbox). That function receives the ten values, squares each one, and sends the squares back. The sketch prints the sum the LP core returns.

`main()` calls `lp_core_mailbox_init()`, `lp_core_mailbox_send()`, and `lp_core_mailbox_receive()` (`ulp_lp_core_mailbox.h`). A timeout of `-1` waits until the message moves. After the ten squares are added, `ulp_lp_core_delay_us(10000)` runs and `lp_core_mailbox_send_async()` sends the sum. The LP program does not export that sum as a `ulp_` variable.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `Mailbox.ino`.
2. Select ESP32-P4 or ESP32-S31.
3. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
LP Mailbox initialized successfully
Final sum: 2957
```

## Code Structure

1. **`setup()`** loads the LP image, waits, and calls `mailbox_exchange()`.
2. **`loop()`** is empty. The exchange finishes in `setup()`.
3. **`arduino_ulp_lp_code.h` `main()`** sends the ten values, receives the squares, and sends the sum.
4. **`mailbox_hp.c`** is the C side of the main CPU. The sketch does not call the mailbox API directly.

## Troubleshooting

- **Build stops on `#error`**: this example runs on ESP32-P4 and ESP32-S31.
- **The sum is not 2957**: one side timed out. Reset and read both serial lines. The LP side does not print.

## Related Documentation

- [LP Core examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0.
