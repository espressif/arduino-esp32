# Interrupts

This example demonstrates software and GPIO interrupts handled by the ULP RISC-V coprocessor. The ULP triggers a software interrupt once per second and wakes the main CPU after five triggers. A GPIO transition also wakes the main CPU.

This example requires S2 and S3 runtimes built with `CONFIG_ULP_RISCV_INTERRUPT_ENABLE=y`.

## Supported Targets

| SoC | Wake | GPIO |
| --- | --- | --- |
| ESP32-S2, ESP32-S3 | Five ULP software interrupts, or a GPIO transition | `GPIO0` |
| ESP32, C3, C5, C6, H2, P4, S31 | No ULP RISC-V coprocessor | — |

`GPIO0` is the BOOT button on the S2 and S3 development boards. The interrupt is a rising edge. BOOT is active-low, so the edge happens when the button is released.

## Features

- A ULP-side software interrupt handler
- A ULP-side RTC GPIO interrupt handler
- Wake after five software interrupts
- Shared interrupt flags read by the main CPU

## Hardware Requirements

- An ESP32-S2 or ESP32-S3 board
- The board BOOT button on `GPIO0`, or a GPIO signal that produces a rising edge
- USB serial

## Pin Configuration

The default interrupt pin is `GPIO0`. It is selected in `example_config.h` and is the default from the IDF example. Change that value to another RTC GPIO from `GPIO0` through `GPIO21` if needed.

`RTC_IO_TOUCH_PAD0_REG` is the RTC pad register for `GPIO0` on both S2 and S3 (`DR_REG_RTCIO_BASE + 0x84`). Its reset value enables the internal pull-down (`RDE`, bit 28) and leaves the internal pull-up off (`RUE`, bit 27). The same defaults apply to the other RTC pads. While the pin is still on the digital IO mux, the ROM holds `GPIO0` high with the digital pull-up. `ulp_riscv_gpio_init()` sets `MUX_SEL` and moves the pad onto `RTC_IO`, which drops that digital pull-up. With `RDE` still set, the pad is then pulled to 0 V.

BOOT connects `GPIO0` to ground. A pad that is already at 0 V has no rising edge when the button is pressed or released, so the interrupt fires at most once, while the digital pull-up is still in effect, and never again after the pad has settled on the RTC pull-down. The ULP program calls `ulp_riscv_gpio_pullup()` and `ulp_riscv_gpio_pulldown_disable()` after enabling the input. The pad idles high through deep sleep, and releasing BOOT is the rising edge the handler is registered for.

## ULP Program

`main()` registers a software interrupt handler and a GPIO interrupt handler, then stays in its loop. Each pass triggers one software interrupt and waits one second. The software handler increments `sw_int_cnt`. On every fifth count the loop stores that count in `sw_wake_cnt`, sets `wake_by_sw`, and wakes the main CPU. `sw_wake_cnt` is the count for that wake. `sw_int_cnt` keeps increasing while the main CPU is awake. The GPIO handler sets `wake_by_gpio` and wakes the main CPU.

`sw_wake_cnt` exists because the loop does not stop when the main CPU wakes. `sw_int_cnt` advances again while the main CPU is printing and returning to sleep. Reading `sw_int_cnt` from the sketch therefore prints 6, 11, 16, and so on, one step past the threshold that actually caused the wake. `sw_wake_cnt` is the value at the wakeup call, so the sketch prints 5, 10, 15, and so on. The GPIO handler sets `wake_by_gpio` and wakes the main CPU on its own.

The shared variables are `volatile`. The interrupt handlers write them, and the main CPU reads and clears them.

## Sketch and ULP

On a cold boot the sketch loads the image with `ulp_riscv_load_binary()`, sets the 20 ms timer period, and calls `ulp_riscv_run()`. The timer starts the ULP. The one-second loop delay sets the software interrupt rate. On a wake the sketch prints which shared flag is set, clears it, and returns to deep sleep.

The sketch tests `wake_by_sw` and `wake_by_gpio` separately. Both can be set for the same wake, and each one that is set is cleared.

Before `esp_deep_sleep_start()` the sketch calls `esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON)`. On S2 and S3, `esp_sleep_enable_ulp_wakeup()` sets `RTC_COCPU_TRIG_EN` and `RTC_COCPU_TRAP_TRIG_EN` and does not change the RTC peripheral power domain. That domain defaults to `ESP_PD_OPTION_AUTO`. In `get_power_down_flags()`, `AUTO` keeps `RTC_PERIPH` on only when EXT0 wakeup or GPIO wakeup is enabled. The ULP wakeup bit is not one of those triggers. LP-core chips force the domain on when `RTC_LP_CORE_TRIG_EN` is set; S2 and S3 have no equivalent for `RTC_COCPU_TRIG_EN`. Left at `AUTO`, deep sleep sets `RTC_SLEEP_PD_RTC_PERIPH`, and `rtc_sleep_init()` sets `RTC_CNTL_PD_EN` so `RTC_IO` powers down for the sleep.

`RTC_SLOW_MEM` is a different domain and stays powered, which is why the ULP program, `sw_int_cnt`, and the handler table survive. The GPIO configuration does not. It lives in `RTC_IO` and in `SENS_SAR_IO_MUX_CONF_REG` (`SENS_IOMUX_CLK_GATE_EN`, the clock for the RTC pad mux). Powering that domain down clears `MUX_SEL`, `FUN_IE`, `RTC_GPIO_PIN0_INT_TYPE`, and the IOMUX clock gate. Because `main()` is still inside `while (1)`, it never calls `ulp_riscv_gpio_init()`, `ulp_riscv_gpio_input_enable()`, or `ulp_riscv_gpio_isr_register()` again. The first press after reset works: `RTC_IO` is still on. After the first deep sleep the pad is no longer an RTC input and the interrupt type is back to disabled, so later presses do nothing.

Software interrupts are unaffected by that power-down. `ulp_riscv_trigger_sw_intr()` writes `RTC_CNTL_COCPU_SW_INT_TRIGGER` in `RTCCNTL`, and the enable, status, and clear bits are in `SENS_SAR_COCPU_INT_*`. Those blocks stay clocked, which is why the five-second wake continues after the GPIO wake has gone dead.

`main()` calls `ulp_riscv_enable_sw_intr()`, `ulp_riscv_trigger_sw_intr()`, and `ulp_riscv_gpio_isr_register()`. The generated image exports `sw_int_cnt`, `sw_wake_cnt`, `wake_by_sw`, and `wake_by_gpio` as `ulp_sw_int_cnt`, `ulp_sw_wake_cnt`, `ulp_wake_by_sw`, and `ulp_wake_by_gpio`.

The interrupt APIs are available only when the published runtime and `sdkconfig.h` define `CONFIG_ULP_RISCV_INTERRUPT_ENABLE`. The current lib-builder configs enable it for S2 and S3; rebuild and publish those runtimes before compiling this example.

These headers ship with the chip libraries. The same calls are described in the [ULP RISC-V API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/ulp_riscv.html), the [ESP-IDF ULP RISC-V guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp-risc-v.html), and the IDF [interrupts example](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/system/ulp/ulp_riscv/interrupts).

## Building and Flashing

1. Rebuild the S2/S3 Arduino libraries with `CONFIG_ULP_RISCV_INTERRUPT_ENABLE=y`.
2. Open `Interrupts.ino`.
3. Select ESP32-S2 or ESP32-S3.
4. Upload and open the Serial Monitor at **115200**.

## Expected Output

```text
Not a ULP-RISC-V wakeup, initializing it!
ULP GPIO interrupt is GPIO0
Entering deep sleep

ULP-RISC-V woke up the main CPU!
ULP-RISC-V SW interrupt triggered 5 times.
Entering deep sleep
```

Press and release BOOT. The wake is the rising edge on release:

```text
ULP-RISC-V woke up the main CPU!
ULP-RISC-V GPIO interrupt triggered.
Entering deep sleep
```

## Code Structure

1. **`setup()`** loads the interrupt-enabled ULP image on a cold boot and prints the wake reason on later boots.
2. **`loop()`** does not run.
3. **`arduino_ulp_lp_code.h` `main()`** registers both handlers, enables the RTC pull-up, and stays in its loop while the main CPU sleeps. The sketch holds `RTC_PERIPH` on so that GPIO configuration survives deep sleep.

## Troubleshooting

- **Build stops on `CONFIG_ULP_RISCV_INTERRUPT_ENABLE`**: rebuild the S2/S3 lib-builder runtime with that option enabled.
- **No software wake**: wait about 5 seconds after entering deep sleep. The ULP triggers one software interrupt per second.
- **No GPIO wake**: press and release BOOT. The interrupt is the rising edge on release.
- **The main CPU wakes repeatedly**: the GPIO signal is still changing, or a wake flag was not cleared before deep sleep.

## Related Documentation

- [ULP RISC-V examples](../README.md)

## License

This example is licensed under the Apache License, Version 2.0. `example_config.h` is licensed under the Apache License, Version 2.0. `arduino_ulp_lp_code.h` is licensed under Unlicense OR CC0-1.0.
