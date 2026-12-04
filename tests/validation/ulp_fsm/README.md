# ULP FSM Validation Test

Loads the sketch-folder FSM program and checks that the main CPU can see it run. Each timer wake runs the program once, adds 1 to a shared counter, and executes `halt`. The test does not enter deep sleep and does not need a button or a sensor.

## Test Cases

| Test Function | Description |
|---|---|
| `test_image_present` | `ulp_fsm_image_len` is a whole number of words, greater than 0, and not larger than `CONFIG_ULP_COPROC_RESERVE_MEM` |
| `test_load_and_run` | `ulp_load_binary()`, `ulp_set_wakeup_period()`, and `ulp_run()` return `ESP_OK` |
| `test_one_increment_per_wake` | The shared count increases by a few counts during 60 ms, matching the 20 ms timer |
| `test_timer_stop` | After `ulp_timer_stop()` the count stays still |

## Requirements

- **Hardware**: ESP32, ESP32-S2, or ESP32-S3
- **Wokwi**: Not supported
- **QEMU**: Not supported
- **SoC Config**: `CONFIG_ULP_COPROC_TYPE_FSM=y`

## Notes

- `ulp_fsm_main.h` in this folder is the FSM assembly. The prebuild hook embeds it. The sketch reads the counter as `ulp_validation_count`.
- The program stops itself with `halt`. `ulp_timer_stop()` keeps the timer from starting it again.
- Deep-sleep wakeup and touch stay in the ULP examples.
