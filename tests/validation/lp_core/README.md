# LP Core Validation Test

Loads the sketch-folder LP program and checks that the main CPU can see it run. The LP program increments one shared counter. The test does not enter deep sleep and does not need a button or a sensor.

## Test Cases

| Test Function | Description |
|---|---|
| `test_image_present` | `lp_core_image_len` is greater than 0 and not larger than `CONFIG_ULP_COPROC_RESERVE_MEM` |
| `test_load_and_run` | `ulp_lp_core_load_binary()` and `ulp_lp_core_run()` return `ESP_OK` |
| `test_shared_counter` | The shared count increases when the main CPU reads `ulp_validation_count` |
| `test_stop` | After `ulp_lp_core_stop()` the count stays still |

## Requirements

- **Hardware**: ESP32-C5, ESP32-C6, ESP32-P4, or ESP32-S31
- **Wokwi**: Not supported
- **QEMU**: Not supported
- **SoC Config**: `CONFIG_ULP_COPROC_TYPE_LP_CORE=y`

## Notes

- `arduino_ulp_lp_code.h` in this folder is the coprocessor program. The prebuild hook embeds it. The sketch reads the counter as `ulp_validation_count`.
- Deep-sleep wakeup, touch, I2C, SPI, and the mailbox stay in the LPCore examples.
