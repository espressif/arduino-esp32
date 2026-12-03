/*
 * USB Host MIDI, delivered from USBHost.task() instead of read().
 *
 * onEvent / onMount / onUnmount run on the loop task. Serial is safe there.
 * Do not also call read(): task() drains the queue into onEvent() first.
 */

#include <Arduino.h>
#include <USBHost.h>
#include <USBHostMIDI.h>

#if !CFG_TUH_MIDI
#error USB MIDI host requires CFG_TUH_MIDI
#endif

USBHostMIDIClass USBHostMIDI;
 
static void onMount() {
  Serial.printf(
    "[host] mounted addr=%u rx=%u tx=%u\n", USBHostMIDI.devAddr(), USBHostMIDI.rxCables(), USBHostMIDI.txCables()
  );
}

static void onUnmount() {
  Serial.println(F("[host] unmounted"));
}

static void onEvent(const usb_host_midi_event_t &ev) {
  if (ev.type == USB_HOST_MIDI_NOTE_ON && ev.data2 != 0) {
    Serial.printf("note on  ch %u note %u vel %u\n", ev.channel, ev.data1, ev.data2);
  } else if (ev.type == USB_HOST_MIDI_NOTE_OFF || (ev.type == USB_HOST_MIDI_NOTE_ON && ev.data2 == 0)) {
    Serial.printf("note off ch %u note %u\n", ev.channel, ev.data1);
  } else if (ev.type == USB_HOST_MIDI_CONTROL_CHANGE) {
    Serial.printf("cc %u = %u ch %u\n", ev.data1, ev.data2, ev.channel);
  }
}

void setup() {
  Serial.begin(115200);
  delay(800);
  Serial.println(F("USB host MIDI callback. Plug in a USB MIDI device."));

  USBHostMIDI.onMount(onMount);
  USBHostMIDI.onUnmount(onUnmount);
  USBHostMIDI.onEvent(onEvent);

  if (!USBHost.begin()) {
    Serial.println(F("USBHost.begin() failed"));
  }
}

void loop() {
  USBHost.task();
}
