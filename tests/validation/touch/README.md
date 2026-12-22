# Touch Sensor Validation Test

Validates the Arduino `touchRead` and `touchAttachInterrupt` APIs using hardware-level simulation of touch press/release events.

## Test Cases

| Test Function | Description |
|---|---|
| `test_touch_read` | Read all touch channels in unpressed and faked-press states, verify value difference exceeds threshold |
| `test_touch_interrtupt` | Attach interrupts to two touch channels, fake press, verify both callbacks fired |
| `test_touch_errors` | Call `touchRead` on a non-touch GPIO, verify it returns 0 |

## Requirements

- **Hardware**: ESP32, ESP32-S2, ESP32-S3, ESP32-P4, ESP32-S31, or ESP32-H4
- **Wokwi/QEMU**: Not supported
- **SoC Config**: `CONFIG_SOC_TOUCH_SENSOR_SUPPORTED=y`
- **FQBN**: `DebugLevel=verbose`

## Notes

- Touch press/release is simulated by changing the charge speed (v1/v2), the internal capacitor (P4/H4), or the charge-cycle count (S31, which has no internal calibration capacitor). No physical touch input is needed.
- The expected value difference is -200 for ESP32, +200 for touch v3 (P4, S31, H4), and +2000 for ESP32-S2/S3.
- S31 uses GPIO8–12 (PHY inputs on the EV Function board). H4 uses GPIO29–33.
- On S31 the test uses T1 (GPIO7) instead of T2–T6. GPIO8–12 are the RGMII data lines, so on a board with a populated Ethernet PHY (the S31 CoreBoard) those pads are loaded and never oscillate, while T1 is free on both the CI fixtures and the CoreBoard. The pads are read through the Arduino API only; probing pads to discover which ones work breaks the ones that do, because a non-oscillating pad latches the touch FSM for the rest of the controller session.
- The S31 controller is configured with a bounded per-channel measurement timeout. With the driver default of 0 the hardware timeout is disabled, and a single pad that cannot complete a measurement stalls every later read on that controller, so `touchRead()` silently returns a stale value.
