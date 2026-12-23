# LE Audio Unicast USB Receiver

Unicast sink like `UnicastSpeaker`, but decoded audio goes to the PC as a USB microphone. No I2S hardware needed.

## Pair with

`UnicastUSBTransmitter`, or a phone/PC with LE Audio. The PC records or listens to the USB microphone.

## Hardware

Use any board with LE Audio and native USB. The sketch presents a 24 kHz, 16-bit mono USB microphone. The BLE peer must support one of the receiver's 24 kHz mono LC3 presets: `LC3_24_1_1` or `LC3_24_2_1`.

On ESP32-S31 Function CoreBoard 1 the TinyUSB audio device is on the USB-A (USB-HS) port, not the Type-C DBG/UART ports. With `USBMode=default,CDCOnBoot=cdc`, `Serial` is also on USB-A. For logs on Type-C UART while audio stays on USB-A, use `CDCOnBoot=default`. A direct USB-A male to USB-C male cable to a Mac does not enumerate (CC `Rp` forces the Mac to device mode). The Mac must stay host via a C-to-A host adapter plus A-to-A cable.

## Flash / run checklist

1. **Board:** `esp32h4` or `esp32s31`, **USBMode:** `default`, **PartitionScheme:** `huge_app`.
2. Connect the native USB port (not the UART bridge) to the PC.
3. Flash this sketch, open Serial at 115200 on the USB-A CDC port (or use `CDCOnBoot=default` and monitor Type-C UART).
4. Expected log: `Ready. Connect to "LE Audio USB Rx"...`, `Sender connected`, `Sender configured 24000 Hz, 1 ch`, `Playing (link X)`, plus `USB mic opened by PC` once the PC opens the mic.

## Sketch options

* **`DEVICE_NAME`** (`"LE Audio USB Rx"`): must match the transmitter `TARGET_NAME`.
* Register `player.setPCMSink(onPlayerPcm)` before calling `player.begin()` without pins. After `onConfigured` fires, `loop()` calls `attach(Rx)` and `startPlayback()`. The PCM callback applies the receiver's VCP volume and mute.
* `build_opt.h` enables synchronous capture with stock TinyUSB. It needs no extra task or SDK patch. The sketch calls `USBAudioCard::enableSynchronousMic()` before USB starts and queues PCM with `uac.write()`. The microphone sends 24 samples per 1 ms full-speed frame or 3 samples per 125 µs high-speed microframe. It sends silence while waiting for audio.
