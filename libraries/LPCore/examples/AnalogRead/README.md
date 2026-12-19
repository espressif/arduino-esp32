# AnalogRead

This example reads two LP ADC channels on the ESP32-P4 and prints the raw count and the millivolt value on the LP UART. The main CPU configures the ADC, starts the LP core on a 1-second timer, and then enters deep sleep.

The LP program is `arduino_ulp_lp_code.h`. It stores each sample in `adc_raw` and `adc_mv`. The sketch can read those as `ulp_adc_raw` and `ulp_adc_mv`. This example prints them from the LP core instead.

## Supported Targets

| SoC | This sketch | Output |
| --- | --- | --- |
| ESP32-P4 | LP ADC1 channels 4 and 5 | LP UART |
| ESP32-C5, C6, S31 | Stops on `#error`. `SOC_LP_ADC_SUPPORTED` is unset | — |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No LP core | — |

## Features

- LP ADC reads while the main CPU is in deep sleep
- One raw count and one converted millivolt value per channel
- Readings shared as `ulp_adc_raw` and `ulp_adc_mv`
- LP UART output at 115200 baud

## Hardware Requirements

- ESP32-P4 board
- Two analog voltages in the ADC range, or a potentiometer from 3.3 V to GND
- USB-to-UART adapter for the LP UART (the USB serial port goes quiet in deep sleep)

## Pin Configuration

| Signal | Function | Pin |
| --- | --- | --- |
| LP ADC1 channel 4 | Analog input 0, about 0–3.1 V at `ADC_ATTEN_DB_12` | `GPIO20` |
| LP ADC1 channel 5 | Analog input 1, about 0–3.1 V at `ADC_ATTEN_DB_12` | `GPIO21` |
| LP UART TX | LP core console, 115200 8N1 | `GPIO14` |

Connect the adapter RX to `GPIO14` and connect GND.

## LP Program

`main()` runs once per second. It reads channel 4, then channel 5, stores both results, and prints them. The main CPU must call `lp_core_lp_adc_init()` and `lp_core_lp_adc_config_channel()` before `ulp_lp_core_load_binary()`. Skipping that init leaves the readings at 0.

## Sketch and LP core

The sketch calls `lp_core_lp_adc_init(ADC_UNIT_1)` and `lp_core_lp_adc_config_channel()` for channels 4 and 5, then `lp_core_uart_init()`. It loads the image, starts a 1 s LP timer, and enters deep sleep. USB serial stops. The readings are on LP UART TX.

`main()` calls `lp_core_lp_adc_read_channel_raw()` and `lp_core_lp_adc_read_channel_converted()` (`ulp_lp_core_lp_adc_shared.h`). It stores the samples in `adc_raw` and `adc_mv`, which the sketch can read as `ulp_adc_raw` and `ulp_adc_mv`. It prints them with `lp_core_printf()` (`ulp_lp_core_print.h`) and calls `lp_core_uart_tx_flush(LP_UART_NUM_0)` (`ulp_lp_core_uart.h`). Returning from `main()` halts the LP core until the next second.

These headers ship with the chip libraries. The same calls are described in the [LP Core API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html) and in the [ESP-IDF LP core guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/api-reference/system/ulp-lp-core.html).

## Building and Flashing

1. Open `AnalogRead.ino`.
2. Select an ESP32-P4 board.
3. Upload the sketch.
4. Open the LP UART at **115200**. The USB Serial Monitor only shows the startup lines, then the chip sleeps.

## Expected Output

USB serial:

```text
LP ADC1 (GPIO20/GPIO21) & LP UART (TX=GPIO_14) initialized
Entering deep sleep (monitor LP UART for ADC readings)...
```

LP UART, once per second:

```text
lpadc1 chan0 raw value = 0
lpadc1 chan0 converted value = 0 mV
lpadc1 chan1 raw value = 2150
lpadc1 chan1 converted value = 2299 mV
```

The numbers follow the voltages on `GPIO20` and `GPIO21`.

## Code Structure

1. **`setup()`** initializes LP ADC1 and both channels, initializes LP UART, loads the image, starts a 1-second LP timer, and enters deep sleep.
2. **`loop()`** does not run. The main CPU is asleep.
3. **`arduino_ulp_lp_code.h` `main()`** reads the two channels, writes `adc_raw` and `adc_mv`, and prints the lines above.

## Troubleshooting

- **Build stops on `#error`**: the selected chip has no LP ADC. Use ESP32-P4.
- **LP UART stays at 0**: the ADC was not initialized before the image was loaded, or the pin voltage is 0 V.
- **USB serial stops**: that is deep sleep. Read `GPIO14` with a USB-to-UART adapter.

## Related Documentation

- [LP Core examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` is licensed under Unlicense OR CC0-1.0.
