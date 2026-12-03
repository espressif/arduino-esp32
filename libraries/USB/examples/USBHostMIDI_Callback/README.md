# USB Host MIDI callback

Same host setup as [USBHostMIDI_Monitor](../USBHostMIDI_Monitor/README.md). Messages are delivered to `onEvent()` from `USBHost.task()`, on the loop task, so `Serial` is safe. `onMount()` and `onUnmount()` fire on the same task.

Do not call `read()` as well. `USBHost.task()` empties the queue into `onEvent()` before `loop()` continues.

`noteOn()` from `onEvent()` is fine: it only queues, and the host worker sends it after `tuh_task()`.
