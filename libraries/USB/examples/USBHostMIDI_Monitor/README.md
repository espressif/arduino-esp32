# USB Host MIDI monitor

Prints every MIDI message from a class-compliant USB MIDI device. Notes, control changes, pitch bend, system real-time and SysEx are decoded. SysEx is kept up to 48 bytes including `F0` and `F7`; longer messages set `sysex_truncated`.

## Bench

1. **Host:** ESP32-S2, S3, S31 or P4, with the same USB mode as [USBHostMouse](../USBHostMouse/README.md). Watch the UART when CDC on boot is off, because the OTG port is the host port.
2. **Device:** a second S2 or S3 running `libraries/USB/examples/MIDI/MidiMusicBox` (USB-OTG, CDC on boot disabled). Plug its native USB port into the host port. Each BOOT press sends the next note of `71, 76, 79, 78, 76, 83, …`.
3. A class-compliant keyboard works in place of the second board. The host claims one MIDI interface (`CFG_TUH_MIDI` is 1).

`USBHost.task()` must run in `loop()`. The sketch declares `USBHostMIDIClass USBHostMIDI;` itself, so a build that never names the class does not keep the MIDI callbacks.

## What you should see

```
[host] MIDI ready, addr=1 rx cables=1 tx cables=1
cable 0 note-on ch 1 data 71 127
cable 0 note-off ch 1 data 71 0
```
