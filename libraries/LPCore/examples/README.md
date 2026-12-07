# LP Core Examples

These sketches run a second program on the LP core, the small RISC-V core in the ESP32-C5, ESP32-C6, ESP32-P4, and ESP32-S31. That core keeps running while the main CPU is in deep sleep.

Each sketch folder holds two programs. `SketchName.ino` is the main CPU. `arduino_ulp_lp_code.h` is the LP core. The Arduino prebuild hook compiles the header into an image and embeds it as `lp_core_image`. The sketch loads that image with `ulp_lp_core_load_binary` and starts it with `ulp_lp_core_run`.

A sketch that uses a peripheral the selected chip does not have stops on `#error` before the image is linked.

## Supported Targets

| SoC | LP core | In these examples |
| --- | --- | --- |
| ESP32-C5 | Yes | GPIO, timer, LP I2C, LP UART |
| ESP32-C6 | Yes | GPIO, timer, LP I2C, LP UART |
| ESP32-P4 | Yes | Those, plus LP SPI, LP ADC, LP mailbox, and touch |
| ESP32-S31 | Yes | Those except LP ADC. Touch is a separate sketch from P4 |
| ESP32, ESP32-C2, ESP32-C3, ESP32-C61, ESP32-H2, ESP32-S2, ESP32-S3 | No | Every sketch in this folder is skipped or stops on `#error` |

## The LP program

`arduino_ulp_lp_code.h` is C, compiled with `IS_ULP_COCPU` defined. The sketch must not include it. The guard at the top of the header is what makes an accidental include fail.

`AnalogRead` is the short form of that split:

```c
volatile int adc_raw[2] = {0, 0};
volatile int adc_mv[2] = {0, 0};

int main(void) {
  lp_core_lp_adc_read_channel_raw(ADC_UNIT_1, EXAMPLE_LP_ADC1_CHAN0, &raw0);
  adc_raw[0] = raw0;
  lp_core_printf("lpadc1 chan0 raw value = %d\r\n", raw0);
  return 0;
}
```

- `main()` runs once each time the LP timer or another wakeup source starts the coprocessor. Returning from `main()` halts the LP core until the next wakeup.
- The LP program reserve is all of LP RAM except 3 KB. That 3 KB holds the deep-sleep wake stub and `RTC_DATA_ATTR` variables. ESP32-C5 and ESP32-C6 give the program 13272 bytes. ESP32-P4 gives it 27776 bytes (28032 bytes before v3.00). ESP32-S31 gives it 29656 bytes. A larger image fails the build. A sketch with no `arduino_ulp_lp_code.h` gives those bytes back to `malloc()`. `LP_CORE_IMAGE_DECLARE()` keeps the reserve. The calls used inside `arduino_ulp_lp_code.h` are listed in the [LP Core documentation](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/lp_core.html).
- A global such as `adc_raw` is exported to the sketch as `ulp_adc_raw`. A `static` variable stays inside the LP image and is not exported.
- The main CPU in `AnalogRead` does not print those values. The LP core prints them on the LP UART. The names are still available if a sketch wants to read them after an LP wakeup.
- The sketch initializes the peripheral on the main CPU before the LP core starts. For this example that is `lp_core_lp_adc_init()` and `lp_core_uart_init()`, then `ulp_lp_core_load_binary()` and `ulp_lp_core_run()`.

Other sketches use the same rule. `Periodic` shares `ulp_lp_timer_intr_count`. `I2C_LightSensor` shares `ulp_lux`. `SPI_TemperatureHumiditySensor` shares `ulp_temperature` and `ulp_humidity`. `TouchButton` shares `ulp_touch_data`.

## Examples

| Example | Chips | What it does |
| --- | --- | --- |
| [PinWake](PinWake/README.md) | C5, C6, P4, S31 | A button on LP GPIO wakes the main CPU from deep sleep. |
| [Periodic](Periodic/README.md) | C5, C6, P4, S31 | The LP timer wakes the main CPU every 2 seconds. The wake count is `ulp_lp_timer_intr_count`. |
| [TimerInterrupt](TimerInterrupt/README.md) | C5, C6, P4, S31 | The LP timer interrupt increments `ulp_lp_timer_intr_count` while the main CPU stays awake. |
| [I2C_LightSensor](I2C_LightSensor/README.md) | C5, C6, P4, S31 | A BH1750 on LP I2C wakes the main CPU when the light crosses a threshold. |
| [LPPrint](LPPrint/README.md) | C5, C6, P4, S31 | The LP core prints on the LP UART. |
| [SPI_TemperatureHumiditySensor](SPI_TemperatureHumiditySensor/README.md) | P4, S31 | A BME280 on LP SPI. Temperature above 30 °C wakes the main CPU. |
| [Mailbox](Mailbox/README.md) | P4, S31 | The two cores exchange messages. The printed sum is 2957. |
| [AnalogRead](AnalogRead/README.md) | P4 | The LP ADC reads two pins and prints them on the LP UART. |
| [TouchButton_P4](TouchButton_P4/README.md) | P4 | A debounced touch on `GPIO2` wakes the main CPU. The sketch prints that GPIO, then returns to deep sleep. |
| [TouchButton_S31](TouchButton_S31/README.md) | S31 | A debounced touch on `GPIO6` wakes the main CPU. The sketch prints that GPIO, then returns to deep sleep. |

## Building and Flashing

1. Open the example `.ino` in the Arduino IDE. `arduino_ulp_lp_code.h` appears as a second tab. Leave it in the sketch folder.
2. Select a board from that example's Supported Targets table.
3. Connect the board and click Upload.
4. Open the Serial Monitor at **115200** baud, unless the example says the output is on the LP UART instead.

Selecting a chip without the required peripheral stops the build on that sketch's `#error`.

## Troubleshooting

- **Build stops on `#error`**: the board menu does not match the example. Use the chip named in that example's table.
- **USB serial goes quiet after "Entering deep sleep"**: that is the main CPU sleeping. Examples that print from the LP core need a USB-to-UART adapter on the LP UART pins in that README.
- **No wakeup**: check the wiring table. A touch example on the ESP32-S31 Function-Coreboard-1 cannot be wired on header J2, because the touch pads are not broken out there.

## License

These examples are licensed under the Apache License, Version 2.0, except where a source file states another SPDX license.
