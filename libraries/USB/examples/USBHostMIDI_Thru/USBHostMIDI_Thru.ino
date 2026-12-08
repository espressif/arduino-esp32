/*
 * USB Host MIDI through, plus a small UART command console for the transmit path.
 *
 * Every message read from the device is sent back out on the same cable.
 * Lines typed on Serial send MIDI to the device:
 *
 *   on <note> <vel> [channel]
 *   off <note> [vel] [channel]
 *   cc <num> <value> [channel]
 *   pc <program> [channel]
 *   bend <value> [channel]     value is -8192..8191
 *   clock
 *   syx <hex bytes>            payload without F0/F7; a line that does not fit is rejected
 *
 * To check the transmit path, flash libraries/USB/examples/MIDI/ReceiveMidi
 * on the second board and type "on 60 100".
 */

#include <Arduino.h>
#include <USBHost.h>
#include <USBHostMIDI.h>

#if !CFG_TUH_MIDI
#error USB MIDI host requires CFG_TUH_MIDI
#endif

USBHostMIDIClass USBHostMIDI;

static char s_line[160];
static size_t s_line_len = 0;
static bool s_line_overflow = false;

static int nextInt(const char **cursor, int fallback) {
  const char *p = *cursor;
  while (*p == ' ') {
    p++;
  }
  if (*p == '\0') {
    *cursor = p;
    return fallback;
  }
  char *end = nullptr;
  long value = strtol(p, &end, 0);
  if (end == p) {
    return fallback;
  }
  *cursor = end;
  return (int)value;
}

static void handleLine(char *line) {
  while (*line == ' ') {
    line++;
  }
  if (*line == '\0') {
    return;
  }

  char *cmd = line;
  char *args = strchr(line, ' ');
  if (args != nullptr) {
    *args++ = '\0';
  } else {
    args = line + strlen(line);
  }
  const char *cursor = args;

  bool ok = false;
  if (strcmp(cmd, "on") == 0) {
    int note = nextInt(&cursor, -1);
    int vel = nextInt(&cursor, 127);
    int ch = nextInt(&cursor, 1);
    ok = note >= 0 && USBHostMIDI.noteOn((uint8_t)note, (uint8_t)vel, (uint8_t)ch);
  } else if (strcmp(cmd, "off") == 0) {
    int note = nextInt(&cursor, -1);
    int vel = nextInt(&cursor, 0);
    int ch = nextInt(&cursor, 1);
    ok = note >= 0 && USBHostMIDI.noteOff((uint8_t)note, (uint8_t)vel, (uint8_t)ch);
  } else if (strcmp(cmd, "cc") == 0) {
    int num = nextInt(&cursor, -1);
    int value = nextInt(&cursor, 0);
    int ch = nextInt(&cursor, 1);
    ok = num >= 0 && USBHostMIDI.controlChange((uint8_t)num, (uint8_t)value, (uint8_t)ch);
  } else if (strcmp(cmd, "pc") == 0) {
    int program = nextInt(&cursor, -1);
    int ch = nextInt(&cursor, 1);
    ok = program >= 0 && USBHostMIDI.programChange((uint8_t)program, (uint8_t)ch);
  } else if (strcmp(cmd, "bend") == 0) {
    int value = nextInt(&cursor, 0);
    int ch = nextInt(&cursor, 1);
    ok = USBHostMIDI.pitchBend((int16_t)value, (uint8_t)ch);
  } else if (strcmp(cmd, "clock") == 0) {
    ok = USBHostMIDI.realTime(0xF8);
  } else if (strcmp(cmd, "syx") == 0) {
    uint8_t payload[USB_HOST_MIDI_TX_SYSEX_MAX];
    size_t n = 0;
    while (*cursor != '\0' && n < sizeof(payload)) {
      while (*cursor == ' ') {
        cursor++;
      }
      if (*cursor == '\0') {
        break;
      }
      char *end = nullptr;
      long byte = strtol(cursor, &end, 16);
      if (end == cursor) {
        break;
      }
      payload[n++] = (uint8_t)byte;
      cursor = end;
    }
    ok = USBHostMIDI.sysEx(payload, n);
  } else {
    Serial.println(F("commands: on off cc pc bend clock syx"));
    return;
  }

  Serial.println(ok ? F("queued") : F("not queued (unplugged, bad cable, or TX queue full)"));
}

static void pollSerial() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') {
      continue;
    }
    if (c == '\n') {
      s_line[s_line_len] = '\0';
      if (s_line_overflow) {
        Serial.println(F("line too long"));
      } else {
        handleLine(s_line);
      }
      s_line_len = 0;
      s_line_overflow = false;
      continue;
    }
    if (s_line_len + 1 < sizeof(s_line)) {
      s_line[s_line_len++] = c;
    } else {
      s_line_overflow = true;
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(800);
  Serial.println(F("USB host MIDI through. Received messages are sent back."));
  Serial.println(F("TX from this console: on <note> <vel> [ch]"));

  if (!USBHost.begin()) {
    Serial.println(F("USBHost.begin() failed"));
  }
}

void loop() {
  USBHost.task();
  pollSerial();

  usb_host_midi_event_t ev;
  while (USBHostMIDI.read(ev)) {
    Serial.printf("through cable %u type %u ch %u\n", ev.cable, (unsigned)ev.type, ev.channel);
    if (!USBHostMIDI.send(ev)) {
      Serial.println(F("through queue failed"));
    }
  }
}
