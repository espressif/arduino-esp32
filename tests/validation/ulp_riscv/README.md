# ULP RISC-V Validation Test

Loads the sketch-folder ULP program and checks that the main CPU can see it run. Each timer wake runs `main()` once and adds 1 to a shared counter. The test does not enter deep sleep and does not need a button or a sensor.

## Test Cases

| Test Function | Description |
|---|---|
| `test_image_present` | `ulp_riscv_image_len` is greater than 0 and not larger than `CONFIG_ULP_COPROC_RESERVE_MEM` |
| `test_load_and_run` | `ulp_riscv_load_binary()`, `ulp_set_wakeup_period()`, and `ulp_riscv_run()` return `ESP_OK` |
| `test_one_increment_per_wake` | The shared count increases by a few counts during 60 ms, matching the 20 ms timer |
| `test_timer_stop_and_halt` | After `ulp_riscv_timer_stop()` and `ulp_riscv_halt()` the count stays still |

## Requirements

- **Hardware**: ESP32-S2 or ESP32-S3
- **Wokwi**: Not supported
- **QEMU**: Not supported
- **SoC Config**: `CONFIG_ULP_COPROC_TYPE_RISCV=y`

## Notes

- `arduino_ulp_lp_code.h` in this folder is the coprocessor program. The prebuild hook embeds it. The sketch reads the counter as `ulp_validation_count`.
- Deep-sleep wakeup, touch, I2C, and 1-Wire stay in the ULP examples.
