# USB audio validation

Build the Unity sketch with TinyUSB audio enabled and read the results on UART0
at 115200 baud. You can run it without a USB host or an audio fixture.

The descriptor tests check the legacy async macros, the sync descriptors the card
builds, and that a replacement mic starts in async mode before USB starts.
On high-speed targets they also check the sync endpoint limit at both
negotiated speeds and that changing speed leaves async descriptors alone.

The queue tests check startup silence, invalid writes, ring wrap, and whether a
reopened stream rejects an old write and accepts the first new burst even if
the old queue was full. A short 24 kHz burst must drain at startup and after an
underrun, including its final partial packet. A suspended mic must reject writes,
discard queued PCM, and re-prime on resume without reopening its interface.
The tests also check that a stopped 8 kHz stream drains to silence and that
drift corrections stay bounded in both directions at full and high speed.
The 24 kHz drift test feeds 10 ms bursts at ±1,000 ppm.

The API tests check that the card rejects unsupported sync configurations and
writes before USB configuration, and rejects a replacement mic after USB starts
without changing the original rate. They also check the speaker task lifecycle
and stack size, volume and mute, and both USB serial formats derived from the
factory MAC.

Run the suite on a full-speed target (such as ESP32-H4) and a high-speed target
(such as ESP32-S31) to exercise both descriptor versions. The queue checks
simulate both service intervals on either target.

With a USB host, verify known PCM from both microphone modes on open and reopen.
For sync mode, disconnect or reset the device while the mic is open. After
re-enumeration, check that `write()` returns zero at alternate setting 0 and
accepts new PCM once the host opens the mic. Send known PCM to the speaker as
well. Check isochronous timing and underflows on real hardware.

Measure S31 flash size with `KeyboardMessage` (or another non-audio USB example)
and an async audio example. Compare builds before and after the change using the
same SDK, compiler, and board options. The Unity sketch links extra test code, so
its size won't tell you what the examples link.
