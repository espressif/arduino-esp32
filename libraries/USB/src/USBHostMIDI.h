// Copyright 2015-2026 Espressif Systems (Shanghai) PTE LTD
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#pragma once

#include "soc/soc_caps.h"
#if SOC_USB_OTG_SUPPORTED

#include "sdkconfig.h"
#if CONFIG_TINYUSB_ENABLED

#include "tusb_config.h"
#if CFG_TUH_ENABLED && CFG_TUH_MIDI

#include <stddef.h>
#include <stdint.h>
#include <functional>

/** Bytes of a received SysEx message kept on the event, including F0 and F7. */
#define USB_HOST_MIDI_SYSEX_MAX 48
/** Payload bytes accepted by sysEx(), not counting the F0 and F7 wrappers. */
#define USB_HOST_MIDI_TX_SYSEX_MAX 254

/**
 * Decoded MIDI 1.0 message from a USB MIDI device.
 * Channel messages use channel 1–16. System messages leave channel at 0.
 * sysex[] holds a SysEx message including F0 and F7, truncated to
 * USB_HOST_MIDI_SYSEX_MAX when sysex_truncated is set.
 */
typedef enum {
  USB_HOST_MIDI_NONE = 0,
  USB_HOST_MIDI_NOTE_OFF,
  USB_HOST_MIDI_NOTE_ON,
  USB_HOST_MIDI_POLY_PRESSURE,
  USB_HOST_MIDI_CONTROL_CHANGE,
  USB_HOST_MIDI_PROGRAM_CHANGE,
  USB_HOST_MIDI_CHANNEL_PRESSURE,
  USB_HOST_MIDI_PITCH_BEND,
  USB_HOST_MIDI_SYSEX,
  USB_HOST_MIDI_TIME_CODE,
  USB_HOST_MIDI_SONG_POSITION,
  USB_HOST_MIDI_SONG_SELECT,
  USB_HOST_MIDI_TUNE_REQUEST,
  USB_HOST_MIDI_CLOCK,
  USB_HOST_MIDI_START,
  USB_HOST_MIDI_CONTINUE,
  USB_HOST_MIDI_STOP,
  USB_HOST_MIDI_ACTIVE_SENSING,
  USB_HOST_MIDI_SYSTEM_RESET,
} usb_host_midi_type_t;

typedef struct {
  usb_host_midi_type_t type;
  uint8_t cable;
  uint8_t channel;
  uint8_t data1;
  uint8_t data2;
  int16_t bend;
  uint8_t sysex_len;
  uint8_t sysex_truncated;
  uint8_t sysex[USB_HOST_MIDI_SYSEX_MAX];
} usb_host_midi_event_t;

typedef std::function<void(const usb_host_midi_event_t &event)> USBHostMIDIEventCb;
typedef std::function<void(void)> USBHostMIDINotifyCb;

/**
 * USB Host MIDI 1.0.
 *
 * Declare one instance in the sketch. Call USBHost.begin(), then USBHost.task()
 * in loop(). The prebuilt libraries set CFG_TUH_MIDI to 1, so one MIDI interface
 * is claimed.
 *
 * Received messages are parsed on the TinyUSB worker and queued. Read them with
 * read() from loop(), or set onEvent() and let USBHost.task() deliver them.
 * Use one of those, not both: task() drains the queue into onEvent() first.
 *
 * noteOn() and the other send helpers queue bytes. The worker puts them on the
 * bus. From loop(), while the worker is running, they return once the whole
 * message is queued. A message that does not fit is not queued at all. A device
 * with no OUT cable makes them return false.
 */
class USBHostMIDIClass {
public:
  USBHostMIDIClass();
  ~USBHostMIDIClass();

  /** Arduino-side mount cache (loop-safe; does not call TinyUSB). */
  bool mounted() const;

  operator bool() const {
    return mounted();
  }

  void onEvent(USBHostMIDIEventCb cb) {
    _on_event = cb;
  }
  void onMount(USBHostMIDINotifyCb cb) {
    _on_mount = cb;
  }
  void onUnmount(USBHostMIDINotifyCb cb) {
    _on_unmount = cb;
  }

  /** Cable used by the channel helpers. 0–15, default 0. */
  void setCable(uint8_t cable) {
    _cable = (uint8_t)(cable & 0x0f);
  }
  uint8_t cable() const {
    return _cable;
  }

  uint8_t devAddr() const {
    return _dev_addr;
  }
  uint8_t interfaceIndex() const {
    return _idx;
  }
  uint8_t rxCables() const {
    return _rx_cables;
  }
  uint8_t txCables() const {
    return _tx_cables;
  }

  /** Messages waiting for read(). Zero while onEvent() is draining them. */
  int available() const;

  /** True after a received message was dropped because the queue was full. */
  bool overflowed() const {
    return _rx_overflow;
  }
  void clearOverflow() {
    _rx_overflow = false;
  }

  bool read(usb_host_midi_event_t &event);

  bool noteOn(uint8_t note, uint8_t velocity = 127, uint8_t channel = 1);
  bool noteOff(uint8_t note, uint8_t velocity = 0, uint8_t channel = 1);
  bool controlChange(uint8_t control, uint8_t value = 0, uint8_t channel = 1);
  bool programChange(uint8_t program, uint8_t channel = 1);
  bool polyPressure(uint8_t note, uint8_t pressure, uint8_t channel = 1);
  bool channelPressure(uint8_t pressure, uint8_t channel = 1);
  bool pitchBend(int16_t value, uint8_t channel = 1);
  bool pitchBend(uint16_t value, uint8_t channel = 1);
  bool pitchBend(double value, uint8_t channel = 1);

  /** One system real-time byte, 0xF8–0xFF. */
  bool realTime(uint8_t status);

  /**
   * SysEx payload without F0/F7. At most USB_HOST_MIDI_TX_SYSEX_MAX bytes.
   * The wrappers are added here.
   */
  bool sysEx(const uint8_t *data, size_t len);

  /** Raw MIDI bytes on a cable, already including status and any F0/F7. */
  bool send(uint8_t cable, const uint8_t *data, size_t len);

  /** Rebuild a received event and queue it (MIDI through). */
  bool send(const usb_host_midi_event_t &event);

  /** @internal TinyUSB mount / unmount / RX, and the host worker TX flush. */
  void onMidiMount(uint8_t idx, uint8_t daddr, uint8_t rx_cables, uint8_t tx_cables);
  void onMidiUnmount(uint8_t idx);
  void onMidiRx(uint8_t idx, const uint8_t *data, size_t len, uint8_t cable);
  void serviceTx();
  void dispatch();

private:
  struct TxFrame {
    uint8_t cable;
    uint8_t len;
    uint8_t data[64];
  };

  struct ParseState {
    uint8_t status;
    uint8_t got;
    uint8_t need;
    uint8_t data1;
    uint8_t data2;
    uint8_t sysex_len;
    uint8_t sysex_truncated;
    uint8_t sysex[USB_HOST_MIDI_SYSEX_MAX];
  };

  bool ensureQueues();
  bool enqueue(uint8_t cable, const uint8_t *data, size_t len);
  void pushLife(uint8_t kind, uint8_t idx, uint8_t addr, uint8_t rx_cables, uint8_t tx_cables);
  bool enqueueChannel(uint8_t status, uint8_t data1, uint8_t data2, uint8_t nbytes, uint8_t channel);
  void feedByte(uint8_t cable, uint8_t byte);
  void emit(const usb_host_midi_event_t &event);
  void resetParser();
  static uint8_t channelStatus(uint8_t cin, uint8_t channel);
  static uint8_t clamp7(uint8_t value);

  void *_rx_queue;
  void *_tx_queue;
  void *_life_queue;
  USBHostMIDIEventCb _on_event;
  USBHostMIDINotifyCb _on_mount;
  USBHostMIDINotifyCb _on_unmount;
  ParseState _parse[16];
  TxFrame _tx_hold_frame;
  bool _tx_hold;

  volatile bool _mounted;
  volatile bool _rx_overflow;
  volatile uint8_t _idx;
  volatile uint8_t _dev_addr;
  volatile uint8_t _rx_cables;
  volatile uint8_t _tx_cables;
  uint8_t _cable;
  bool _in_dispatch;
};

#endif /* CFG_TUH_ENABLED && CFG_TUH_MIDI */
#endif /* CONFIG_TINYUSB_ENABLED */
#endif /* SOC_USB_OTG_SUPPORTED */
