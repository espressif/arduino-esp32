/*
 * USB Host MIDI monitor.
 *
 * Prints every message from a class-compliant USB MIDI device.
 * Bench setup: a second ESP32-S2/S3 in device mode running
 * libraries/USB/examples/MIDI/MidiMusicBox, plugged into this board's host port.
 * Each button press on that board sends the next note of a fixed melody.
 */

#include <Arduino.h>
#include <USBHost.h>
#include <USBHostMIDI.h>

#if !CFG_TUH_MIDI
#error USB MIDI host requires CFG_TUH_MIDI
#endif

USBHostMIDIClass USBHostMIDI;

static const char *midiTypeName(usb_host_midi_type_t type) {
  switch (type) {
    case USB_HOST_MIDI_NOTE_OFF:         return "note-off";
    case USB_HOST_MIDI_NOTE_ON:          return "note-on";
    case USB_HOST_MIDI_POLY_PRESSURE:    return "poly-pressure";
    case USB_HOST_MIDI_CONTROL_CHANGE:   return "cc";
    case USB_HOST_MIDI_PROGRAM_CHANGE:   return "program";
    case USB_HOST_MIDI_CHANNEL_PRESSURE: return "channel-pressure";
    case USB_HOST_MIDI_PITCH_BEND:       return "pitch-bend";
    case USB_HOST_MIDI_SYSEX:            return "sysex";
    case USB_HOST_MIDI_TIME_CODE:        return "mtc";
    case USB_HOST_MIDI_SONG_POSITION:    return "song-position";
    case USB_HOST_MIDI_SONG_SELECT:      return "song-select";
    case USB_HOST_MIDI_TUNE_REQUEST:     return "tune-request";
    case USB_HOST_MIDI_CLOCK:            return "clock";
    case USB_HOST_MIDI_START:            return "start";
    case USB_HOST_MIDI_CONTINUE:         return "continue";
    case USB_HOST_MIDI_STOP:             return "stop";
    case USB_HOST_MIDI_ACTIVE_SENSING:   return "active-sensing";
    case USB_HOST_MIDI_SYSTEM_RESET:     return "reset";
    default:                             return "none";
  }
}

static void printEvent(const usb_host_midi_event_t &ev) {
  Serial.printf(
    "cable %u %s", ev.cable, midiTypeName(ev.type)
  );
  if (ev.channel != 0) {
    Serial.printf(" ch %u", ev.channel);
  }
  switch (ev.type) {
    case USB_HOST_MIDI_NOTE_OFF:
    case USB_HOST_MIDI_NOTE_ON:
    case USB_HOST_MIDI_POLY_PRESSURE:
      Serial.printf(" data %u %u", ev.data1, ev.data2);
      break;
    case USB_HOST_MIDI_CONTROL_CHANGE:
      Serial.printf(" cc %u = %u", ev.data1, ev.data2);
      break;
    case USB_HOST_MIDI_PROGRAM_CHANGE:
    case USB_HOST_MIDI_CHANNEL_PRESSURE:
    case USB_HOST_MIDI_TIME_CODE:
    case USB_HOST_MIDI_SONG_SELECT:
      Serial.printf(" data %u", ev.data1);
      break;
    case USB_HOST_MIDI_PITCH_BEND:
      Serial.printf(" bend %d", ev.bend);
      break;
    case USB_HOST_MIDI_SONG_POSITION:
      Serial.printf(" data %u %u", ev.data1, ev.data2);
      break;
    case USB_HOST_MIDI_SYSEX:
      Serial.printf(" len %u%s", ev.sysex_len, ev.sysex_truncated ? " truncated" : "");
      for (uint8_t i = 0; i < ev.sysex_len; i++) {
        Serial.printf(" %02X", ev.sysex[i]);
      }
      break;
    default:
      break;
  }
  Serial.println();
}

void setup() {
  Serial.begin(115200);
  delay(800);
  Serial.println(F("USB host MIDI monitor. Plug in a USB MIDI device."));

  if (!USBHost.begin()) {
    Serial.println(F("USBHost.begin() failed"));
    return;
  }
}

void loop() {
  USBHost.task();

  static bool announced = false;
  if (USBHostMIDI) {
    if (!announced) {
      announced = true;
      Serial.printf(
        "[host] MIDI ready, addr=%u rx cables=%u tx cables=%u\n", USBHostMIDI.devAddr(), USBHostMIDI.rxCables(), USBHostMIDI.txCables()
      );
    }
  } else {
    announced = false;
  }

  usb_host_midi_event_t ev;
  while (USBHostMIDI.read(ev)) {
    printEvent(ev);
  }
  if (USBHostMIDI.overflowed()) {
    Serial.println(F("[host] RX queue overflow, some messages were dropped"));
    USBHostMIDI.clearOverflow();
  }
}
