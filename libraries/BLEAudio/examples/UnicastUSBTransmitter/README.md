# LE Audio Unicast USB Transmitter

Unicast client like `UnicastMic`, but fed by a USB speaker instead of an I2S mic. Whatever the PC plays is streamed over LE Audio. No I2S hardware needed.

## Pair with

`UnicastUSBReceiver` (`TARGET_NAME = "LE Audio USB Rx"`) for all-USB loopback with two boards. Point at `"LE Audio Speaker"` to drive an I2S DAC speaker that accepts 24 kHz mono LC3.

## Hardware

Use any board with LE Audio and native USB. The sketch passes 24 kHz, 16-bit mono USB playback to a single 24 kHz mono LC3 stream (`LC3_24_2_1`) without resampling.

On ESP32-S31 Function CoreBoard 1 the TinyUSB audio device is on the USB-A (USB-HS) port, not the Type-C DBG/UART ports. With `USBMode=default,CDCOnBoot=cdc`, `Serial` is also on USB-A. For logs on Type-C UART while audio stays on USB-A, use `CDCOnBoot=default`. A direct USB-A male to USB-C male cable to a Mac does not enumerate (CC `Rp` forces the Mac to device mode). The Mac must stay host via a C-to-A host adapter plus A-to-A cable.

## Flash / run checklist

1. **Board:** `esp32h4` or `esp32s31`, **USBMode:** `default`, **PartitionScheme:** `huge_app`.
2. Connect the native USB port (not the UART bridge) to the PC and pick it as playback device.
3. Start the receiver first, then flash this sketch and open Serial at 115200 on the USB-A CDC port (or use `CDCOnBoot=default` and monitor Type-C UART).
4. Expected log: `Scanning for "LE Audio USB Rx"...`, `Found`, `Link X ready, opening the stream...`, `Streaming to the sink`. Link loss prints `Link X lost` and restarts the scan.

## Sketch options

* **`TARGET_NAME`**: sink name to find. Default is the matching USB receiver.
* `recorder.setPCMSource(onUsbPcmSource)` reads directly from the TinyUSB playback FIFO, so the sketch skips `uac.begin()`, the USB receive task, and a second buffer. At startup and after an underrun, the callback waits for four LC3 frames (40 ms of PCM) to build up in the FIFO. That gives the recorder enough audio for back-to-back reads when it catches up. The recorder fills any missing PCM with silence.
* USB and BLE have separate clocks. If the FIFO runs low or high during playback, the callback inserts an interpolated sample or removes a sample while still returning a full frame of PCM to the recorder.
* Call `recorder.begin()` without pins. Once the LC3 stream is active, `loop()` attaches and starts the recorder.
