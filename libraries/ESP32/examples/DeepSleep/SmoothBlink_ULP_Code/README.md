# Smooth Blink ULP FSM Example

This example fades an LED on GPIO 2 from the FSM ULP. The main CPU starts that program once, then deep-sleeps for 5 seconds. Each wake changes a delay kept in RTC slow memory. The FSM keeps running while the main CPU is asleep.

ESP32, ESP32-S2, and ESP32-S3 are the chips with this FSM coprocessor. The sketch picks the matching `ulp.h` and maps the one branch those headers do not share.

## Supported Targets

| SoC      | FSM ULP | This sketch                                      |
| -------- | ------- | ------------------------------------------------ |
| ESP32    | Yes     | `esp32/ulp.h`, `M_BGE` (`R0 >= 1`)               |
| ESP32-S2 | Yes     | `esp32s2/ulp.h`, `M_BG` (`R0 > 0`)               |
| ESP32-S3 | Yes     | `esp32s3/ulp.h`, `M_BG` (`R0 > 0`)               |

Other ESP32-family chips have no FSM ULP. The sketch stops the build with `#error` on those targets.

### Note on the branch macro

`M_BRANCH_R0_GE1(label)` is the chip test used by the PWM loops:

- **ESP32:** `M_BGE(label, 1)` branches when `R0 >= 1`.
- **ESP32-S2 / ESP32-S3:** the FSM has `M_BL` (`R0 < imm`), `M_BG` (`R0 > imm`), and `M_BE` (`R0 == imm`). There is no `M_BGE`. `M_BG(label, 0)` is the same test (`R0 > 0`).

`I_MOVI`, `I_LD`, `I_ST`, `I_WR_REG`, `M_BL`, and `M_BX` keep the same meaning. Each chip header encodes them for that FSM. GPIO 2 is an RTC pad on all three. The output bit is `rtc_io_number_get(GPIO_NUM_2) + RTC_GPIO_OUT_DATA_S` (channel 12 and shift 14 on the ESP32, channel 2 and shift 10 on the S2 and S3).

On the S2 and S3 the same library can also contain the RISC-V ULP. This sketch calls `ulp_run()` only, so the FSM is the coprocessor that runs. The two coprocessors share the RTC slow reserve and do not run together.

## Features

- FSM program written with the ULP instruction macros, with the C statement beside each instruction
- PWM fade on GPIO 2, generated entirely by the FSM
- Fade length stored in `RTC_SLOW_MEM` and updated after every deep sleep
- RTC peripheral domain left on, so the LED keeps fading during deep sleep
- One program image for ESP32, ESP32-S2, and ESP32-S3, with the header and branch selected by `CONFIG_IDF_TARGET_*`

## Hardware Requirements

- ESP32, ESP32-S2, or ESP32-S3 board
- LED and series resistor on GPIO 2, active high
- USB cable for serial and upload

Many ESP32 development boards already wire GPIO 2 to the onboard LED. Most ESP32-S2 and ESP32-S3 boards do not. Connect an LED to GPIO 2 on those boards.

## Pin Configuration

- **LED**: GPIO 2 (`GPIO_NUM_2`)

## Software Setup

### Prerequisites

1. Install the Arduino IDE (2.0 or newer recommended)
2. Install ESP32 Arduino Core
3. The selected chip's libraries must include the FSM ULP (`CONFIG_ULP_COPROC_TYPE_FSM`)

ESP32 ships the FSM ULP. ESP32-S2 and ESP32-S3 need a core build that enables both `CONFIG_ULP_COPROC_TYPE_FSM` and `CONFIG_ULP_COPROC_TYPE_RISCV`.

### Configuration

No sketch constants need editing for the default LED on GPIO 2. The fade delay starts at 5 and the deep-sleep period is 5 seconds:

```cpp
#define RTC_fadeDelay 12
#define TIME_TO_SLEEP 5
```

`*fadeCycleDelay` is `RTC_SLOW_MEM[RTC_fadeDelay]`. Values from 5 to 200 are the intended range. `setup()` adds 10 on each wake and wraps back to 5 above 195.

## Building and Flashing

1. Open the `SmoothBlink_ULP_Code.ino` sketch in the Arduino IDE.
2. Select **ESP32 Dev Module**, **ESP32-S2 Dev Module**, or **ESP32-S3 Dev Module** from **Tools > Board**.
3. Connect the board to your computer via USB.
4. Click the **Upload** button to compile and flash the sketch.

## Expected Output

Open the Serial Monitor at **115200**. The first boot loads the FSM program. Later boots skip that load because `ULP_Started` is kept in RTC memory. The printed delay increases by 10 each wake:

```
Started smooth blink with delay 5
Entering in Deep Sleep

Started smooth blink with delay 15
Entering in Deep Sleep
```

The LED fades in and out on GPIO 2 while the serial monitor shows those lines, including during the 5 second deep sleep. After the delay passes 195 it returns to 5.

## Using the Device

The FSM program is an infinite loop. It does not halt, so `ulp_run()` starts it and it keeps toggling GPIO 2. `esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON)` keeps the RTC pads powered. The main CPU only changes how many PWM cycles run at each duty step.

Duty moves by 2 between 0 and 100. Direction and duty live at `RTC_SLOW_MEM[0]` and `RTC_SLOW_MEM[4]`. The program itself is loaded at word 32, so it does not overlap those variables.

## Code Structure

1. **Chip selection**: `ULP_FSM_TARGET_ESP32`, `ULP_FSM_TARGET_ESP32S2`, or `ULP_FSM_TARGET_ESP32S3`, and the matching `ulp.h`.
2. **`M_BRANCH_R0_GE1()`**: `M_BGE(label, 1)` on the ESP32 and `M_BG(label, 0)` on the S2 and S3.
3. **`ulp_setup()`**: configures GPIO 2 as an RTC output, loads the FSM image at word 32, keeps the RTC peripheral domain on, and calls `ulp_run()`. Runs only on the first boot.
4. **`setup()`**: prints the fade delay, steps it, enables a 5 second timer wakeup, and enters deep sleep.
5. **`loop()`**: not used. `setup()` does not return.

## Troubleshooting

| Symptom | Likely cause |
| --- | --- |
| Build stops with the FSM `#error` | The board is not ESP32, ESP32-S2, or ESP32-S3. |
| `esp32s2/ulp.h` or `esp32s3/ulp.h` is missing, or `ulp_run` does not link | That chip's libraries were built without `CONFIG_ULP_COPROC_TYPE_FSM`. |
| LED never lights | GPIO 2 has no LED on that board, or the LED is active low. |
| LED stops during deep sleep | `ESP_PD_DOMAIN_RTC_PERIPH` was not left on, or another image was loaded into the same RTC slow reserve. |
| No serial output | Serial Monitor is not at **115200**, or USB disconnected before the print. The chip sleeps 5 seconds later. |

## Related Documentation

- [ESP32 ULP FSM](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/system/ulp.html)
- [ESP32-S2 ULP FSM](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s2/api-reference/system/ulp.html)
- [ESP32-S3 ULP FSM](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/ulp.html)
- [Arduino ESP32 deep sleep](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/deepsleep.html)

## License

This example is licensed under the Apache License, Version 2.0.
