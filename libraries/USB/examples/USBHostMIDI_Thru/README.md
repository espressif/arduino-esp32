# USB Host MIDI through

Forwards every received message back to the device on the same cable, and accepts transmit commands from the Serial monitor. Host wiring is the same as [USBHostMIDI_Monitor](../USBHostMIDI_Monitor/README.md).

## Checking both directions

* **Device to host.** Run `MidiMusicBox` on the second board and press BOOT. This sketch prints `through ...` and sends the note back. A keyboard does the same: the note returns to the keyboard's MIDI OUT.
* **Host to device.** Flash `libraries/USB/examples/MIDI/ReceiveMidi` on the second board and type a command here. `ReceiveMidi` prints the USB MIDI packet it got.

```
on 60 100
off 60
cc 7 80
pc 4
bend 0
clock
syx 7E 7F 06 01
```

`on` / `off` / `cc` / `pc` / `bend` take an optional channel (1–16, default 1). `bend` is −8192..8191. `syx` is the SysEx payload without `F0` and `F7`, hex bytes. A line that does not fit (159 characters) is rejected and nothing is sent. `queued` means the worker will send it; it does not mean the device has answered.

`send(event)` rebuilds a decoded message. A truncated SysEx is forwarded as stored, with `F7` forced into the last byte when the 48-byte cap was hit.
