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

#include "USBHostMIDI.h"

#if SOC_USB_OTG_SUPPORTED && CONFIG_TINYUSB_ENABLED && CFG_TUH_ENABLED && CFG_TUH_MIDI

#include "USBHost.h"
#include "Arduino.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "class/midi/midi_host.h"

enum {
  USB_HOST_MIDI_RX_DEPTH = 24,
  USB_HOST_MIDI_TX_DEPTH = 16,
  USB_HOST_MIDI_LIFE_DEPTH = 8,
  USB_HOST_MIDI_LIFE_MOUNT = 1,
  USB_HOST_MIDI_LIFE_UNMOUNT = 2,
};

struct UsbHostMidiLife {
  uint8_t kind;
  uint8_t idx;
  uint8_t addr;
  uint8_t rx_cables;
  uint8_t tx_cables;
};

/* One interface in the prebuilt libs (CFG_TUH_MIDI == 1). A sketch that never
 * names USBHostMIDIClass leaves this null and the callbacks stay idle. */
static USBHostMIDIClass *s_usb_host_midi = nullptr;

static QueueHandle_t rxQueue(void *q) {
  return static_cast<QueueHandle_t>(q);
}

static QueueHandle_t txQueue(void *q) {
  return static_cast<QueueHandle_t>(q);
}

static QueueHandle_t lifeQueue(void *q) {
  return static_cast<QueueHandle_t>(q);
}

USBHostMIDIClass::USBHostMIDIClass()
  : _rx_queue(nullptr), _tx_queue(nullptr), _life_queue(nullptr), _tx_hold(false), _mounted(false), _rx_overflow(false), _idx(0), _dev_addr(0), _rx_cables(0),
    _tx_cables(0), _cable(0), _in_dispatch(false) {
  memset(_parse, 0, sizeof(_parse));
  memset(&_tx_hold_frame, 0, sizeof(_tx_hold_frame));
  if (s_usb_host_midi == nullptr) {
    s_usb_host_midi = this;
  } else {
    log_e("[USBHostMIDI] only one instance can receive MIDI events");
  }
  ensureQueues();
}

USBHostMIDIClass::~USBHostMIDIClass() {
  if (s_usb_host_midi == this) {
    s_usb_host_midi = nullptr;
  }
  if (_rx_queue != nullptr) {
    vQueueDelete(rxQueue(_rx_queue));
    _rx_queue = nullptr;
  }
  if (_tx_queue != nullptr) {
    vQueueDelete(txQueue(_tx_queue));
    _tx_queue = nullptr;
  }
  if (_life_queue != nullptr) {
    vQueueDelete(lifeQueue(_life_queue));
    _life_queue = nullptr;
  }
}

bool USBHostMIDIClass::ensureQueues() {
  if (_rx_queue == nullptr) {
    _rx_queue = xQueueCreate(USB_HOST_MIDI_RX_DEPTH, sizeof(usb_host_midi_event_t));
  }
  if (_tx_queue == nullptr) {
    _tx_queue = xQueueCreate(USB_HOST_MIDI_TX_DEPTH, sizeof(TxFrame));
  }
  if (_life_queue == nullptr) {
    _life_queue = xQueueCreate(USB_HOST_MIDI_LIFE_DEPTH, sizeof(UsbHostMidiLife));
  }
  return _rx_queue != nullptr && _tx_queue != nullptr && _life_queue != nullptr;
}

bool USBHostMIDIClass::mounted() const {
  return _mounted;
}

int USBHostMIDIClass::available() const {
  if (_rx_queue == nullptr) {
    return 0;
  }
  return (int)uxQueueMessagesWaiting(rxQueue(_rx_queue));
}

bool USBHostMIDIClass::read(usb_host_midi_event_t &event) {
  if (_rx_queue == nullptr) {
    return false;
  }
  return xQueueReceive(rxQueue(_rx_queue), &event, 0) == pdTRUE;
}

uint8_t USBHostMIDIClass::clamp7(uint8_t value) {
  return (value > 127) ? 127 : value;
}

uint8_t USBHostMIDIClass::channelStatus(uint8_t cin, uint8_t channel) {
  uint8_t ch = channel;
  if (ch < 1) {
    ch = 1;
  } else if (ch > 16) {
    ch = 16;
  }
  return (uint8_t)((cin << 4) | (ch - 1));
}

bool USBHostMIDIClass::enqueue(uint8_t cable, const uint8_t *data, size_t len) {
  if (!mounted() || data == nullptr || len == 0 || !ensureQueues()) {
    return false;
  }
  if (cable >= _tx_cables) {
    return false;
  }

  /* One message occupies every frame or none. A short write would leave F0 on the wire without F7. */
  const size_t frame_cap = sizeof(TxFrame::data);
  size_t frames = (len + frame_cap - 1) / frame_cap;
  if (frames > uxQueueSpacesAvailable(txQueue(_tx_queue))) {
    log_w("[USBHostMIDI] TX queue full");
    return false;
  }

  size_t off = 0;
  while (off < len) {
    TxFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.cable = cable;
    size_t chunk = len - off;
    if (chunk > sizeof(frame.data)) {
      chunk = sizeof(frame.data);
    }
    frame.len = (uint8_t)chunk;
    memcpy(frame.data, data + off, chunk);
    if (xQueueSend(txQueue(_tx_queue), &frame, 0) != pdTRUE) {
      log_w("[USBHostMIDI] TX queue full");
      return false;
    }
    off += chunk;
  }

  /* The worker owns TinyUSB. From loop(), queue only; serviceTx() runs after tuh_task(). */
  if (!USBHost.tuhBackgroundActive()) {
    serviceTx();
  }
  return true;
}

bool USBHostMIDIClass::enqueueChannel(uint8_t status, uint8_t data1, uint8_t data2, uint8_t nbytes, uint8_t channel) {
  uint8_t buf[3];
  buf[0] = channelStatus(status, channel);
  buf[1] = data1;
  buf[2] = data2;
  if (nbytes < 2) {
    nbytes = 2;
  }
  if (nbytes > 3) {
    nbytes = 3;
  }
  return enqueue(_cable, buf, nbytes);
}

bool USBHostMIDIClass::noteOn(uint8_t note, uint8_t velocity, uint8_t channel) {
  return enqueueChannel(0x9, clamp7(note), clamp7(velocity), 3, channel);
}

bool USBHostMIDIClass::noteOff(uint8_t note, uint8_t velocity, uint8_t channel) {
  return enqueueChannel(0x8, clamp7(note), clamp7(velocity), 3, channel);
}

bool USBHostMIDIClass::controlChange(uint8_t control, uint8_t value, uint8_t channel) {
  return enqueueChannel(0xB, clamp7(control), clamp7(value), 3, channel);
}

bool USBHostMIDIClass::programChange(uint8_t program, uint8_t channel) {
  return enqueueChannel(0xC, clamp7(program), 0, 2, channel);
}

bool USBHostMIDIClass::polyPressure(uint8_t note, uint8_t pressure, uint8_t channel) {
  return enqueueChannel(0xA, clamp7(note), clamp7(pressure), 3, channel);
}

bool USBHostMIDIClass::channelPressure(uint8_t pressure, uint8_t channel) {
  return enqueueChannel(0xD, clamp7(pressure), 0, 2, channel);
}

bool USBHostMIDIClass::pitchBend(int16_t value, uint8_t channel) {
  int32_t bend = (int32_t)value;
  if (bend < -8192) {
    bend = -8192;
  } else if (bend > 8191) {
    bend = 8191;
  }
  return pitchBend((uint16_t)(bend + 8192), channel);
}

bool USBHostMIDIClass::pitchBend(uint16_t value, uint8_t channel) {
  if (value > 16383) {
    value = 16383;
  }
  uint8_t lsb = (uint8_t)(value & 0x7f);
  uint8_t msb = (uint8_t)((value >> 7) & 0x7f);
  return enqueueChannel(0xE, lsb, msb, 3, channel);
}

bool USBHostMIDIClass::pitchBend(double value, uint8_t channel) {
  if (value < -1.0) {
    value = -1.0;
  } else if (value > 1.0) {
    value = 1.0;
  }
  double scaled = value * 8191.0;
  if (scaled >= 0) {
    scaled += 0.5;
  } else {
    scaled -= 0.5;
  }
  return pitchBend((int16_t)scaled, channel);
}

bool USBHostMIDIClass::realTime(uint8_t status) {
  if (status < 0xF8) {
    return false;
  }
  return enqueue(_cable, &status, 1);
}

bool USBHostMIDIClass::sysEx(const uint8_t *data, size_t len) {
  if (len > USB_HOST_MIDI_TX_SYSEX_MAX) {
    return false;
  }
  if (len > 0 && data == nullptr) {
    return false;
  }
  uint8_t buf[USB_HOST_MIDI_TX_SYSEX_MAX + 2];
  buf[0] = MIDI_STATUS_SYSEX_START;
  if (len > 0) {
    memcpy(buf + 1, data, len);
  }
  buf[len + 1] = MIDI_STATUS_SYSEX_END;
  return enqueue(_cable, buf, len + 2);
}

bool USBHostMIDIClass::send(uint8_t cable, const uint8_t *data, size_t len) {
  return enqueue(cable, data, len);
}

bool USBHostMIDIClass::send(const usb_host_midi_event_t &event) {
  uint8_t saved = _cable;
  _cable = event.cable;
  bool ok = false;
  uint8_t ch = event.channel;
  switch (event.type) {
    case USB_HOST_MIDI_NOTE_OFF:         ok = noteOff(event.data1, event.data2, ch); break;
    case USB_HOST_MIDI_NOTE_ON:          ok = noteOn(event.data1, event.data2, ch); break;
    case USB_HOST_MIDI_POLY_PRESSURE:    ok = polyPressure(event.data1, event.data2, ch); break;
    case USB_HOST_MIDI_CONTROL_CHANGE:   ok = controlChange(event.data1, event.data2, ch); break;
    case USB_HOST_MIDI_PROGRAM_CHANGE:   ok = programChange(event.data1, ch); break;
    case USB_HOST_MIDI_CHANNEL_PRESSURE: ok = channelPressure(event.data1, ch); break;
    case USB_HOST_MIDI_PITCH_BEND:       ok = pitchBend((uint16_t)(event.bend + 8192), ch); break;
    case USB_HOST_MIDI_SYSEX:            ok = enqueue(event.cable, event.sysex, event.sysex_len); break;
    case USB_HOST_MIDI_TIME_CODE:
    {
      uint8_t buf[2] = {MIDI_STATUS_SYSCOM_TIME_CODE_QUARTER_FRAME, event.data1};
      ok = enqueue(event.cable, buf, 2);
      break;
    }
    case USB_HOST_MIDI_SONG_POSITION:
    {
      uint8_t buf[3] = {MIDI_STATUS_SYSCOM_SONG_POSITION_POINTER, event.data1, event.data2};
      ok = enqueue(event.cable, buf, 3);
      break;
    }
    case USB_HOST_MIDI_SONG_SELECT:
    {
      uint8_t buf[2] = {MIDI_STATUS_SYSCOM_SONG_SELECT, event.data1};
      ok = enqueue(event.cable, buf, 2);
      break;
    }
    case USB_HOST_MIDI_TUNE_REQUEST:
    {
      uint8_t b = MIDI_STATUS_SYSCOM_TUNE_REQUEST;
      ok = enqueue(event.cable, &b, 1);
      break;
    }
    case USB_HOST_MIDI_CLOCK:          ok = realTime(MIDI_STATUS_SYSREAL_TIMING_CLOCK); break;
    case USB_HOST_MIDI_START:          ok = realTime(MIDI_STATUS_SYSREAL_START); break;
    case USB_HOST_MIDI_CONTINUE:       ok = realTime(MIDI_STATUS_SYSREAL_CONTINUE); break;
    case USB_HOST_MIDI_STOP:           ok = realTime(MIDI_STATUS_SYSREAL_STOP); break;
    case USB_HOST_MIDI_ACTIVE_SENSING: ok = realTime(MIDI_STATUS_SYSREAL_ACTIVE_SENSING); break;
    case USB_HOST_MIDI_SYSTEM_RESET:   ok = realTime(MIDI_STATUS_SYSREAL_SYSTEM_RESET); break;
    default:                           ok = false; break;
  }
  _cable = saved;
  return ok;
}

void USBHostMIDIClass::resetParser() {
  memset(_parse, 0, sizeof(_parse));
}

void USBHostMIDIClass::emit(const usb_host_midi_event_t &event) {
  if (_rx_queue == nullptr) {
    return;
  }
  if (xQueueSend(rxQueue(_rx_queue), &event, 0) != pdTRUE) {
    _rx_overflow = true;
  }
}

static uint8_t dataBytesForStatus(uint8_t status) {
  if (status < 0xF0) {
    uint8_t hi = (uint8_t)(status & 0xF0);
    if (hi == 0xC0 || hi == 0xD0) {
      return 1;
    }
    if (hi >= 0x80 && hi <= 0xE0) {
      return 2;
    }
    return 0;
  }
  switch (status) {
    case MIDI_STATUS_SYSCOM_TIME_CODE_QUARTER_FRAME:
    case MIDI_STATUS_SYSCOM_SONG_SELECT:             return 1;
    case MIDI_STATUS_SYSCOM_SONG_POSITION_POINTER:   return 2;
    case MIDI_STATUS_SYSCOM_TUNE_REQUEST:            return 0;
    default:                                         return 0xFF;
  }
}

void USBHostMIDIClass::feedByte(uint8_t cable, uint8_t byte) {
  if (cable > 15) {
    cable = 0;
  }
  ParseState &st = _parse[cable];

  if (byte >= MIDI_STATUS_SYSREAL_TIMING_CLOCK) {
    usb_host_midi_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.cable = cable;
    switch (byte) {
      case MIDI_STATUS_SYSREAL_TIMING_CLOCK:   ev.type = USB_HOST_MIDI_CLOCK; break;
      case MIDI_STATUS_SYSREAL_START:          ev.type = USB_HOST_MIDI_START; break;
      case MIDI_STATUS_SYSREAL_CONTINUE:       ev.type = USB_HOST_MIDI_CONTINUE; break;
      case MIDI_STATUS_SYSREAL_STOP:           ev.type = USB_HOST_MIDI_STOP; break;
      case MIDI_STATUS_SYSREAL_ACTIVE_SENSING: ev.type = USB_HOST_MIDI_ACTIVE_SENSING; break;
      case MIDI_STATUS_SYSREAL_SYSTEM_RESET:   ev.type = USB_HOST_MIDI_SYSTEM_RESET; break;
      default:                                 return;
    }
    emit(ev);
    return;
  }

  if (byte == MIDI_STATUS_SYSEX_START) {
    memset(&st, 0, sizeof(st));
    st.status = MIDI_STATUS_SYSEX_START;
    st.sysex[0] = MIDI_STATUS_SYSEX_START;
    st.sysex_len = 1;
    return;
  }

  if (byte == MIDI_STATUS_SYSEX_END) {
    if (st.status != MIDI_STATUS_SYSEX_START) {
      return;
    }
    usb_host_midi_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = USB_HOST_MIDI_SYSEX;
    ev.cable = cable;
    ev.sysex_truncated = st.sysex_truncated;
    if (st.sysex_len < USB_HOST_MIDI_SYSEX_MAX) {
      st.sysex[st.sysex_len++] = MIDI_STATUS_SYSEX_END;
    } else {
      ev.sysex_truncated = 1;
      st.sysex[USB_HOST_MIDI_SYSEX_MAX - 1] = MIDI_STATUS_SYSEX_END;
      st.sysex_len = USB_HOST_MIDI_SYSEX_MAX;
    }
    ev.sysex_len = st.sysex_len;
    memcpy(ev.sysex, st.sysex, st.sysex_len);
    emit(ev);
    memset(&st, 0, sizeof(st));
    return;
  }

  if (byte >= 0x80) {
    memset(&st, 0, sizeof(st));
    uint8_t need = dataBytesForStatus(byte);
    if (need == 0xFF) {
      return;
    }
    st.status = byte;
    st.need = need;
    if (need == 0) {
      usb_host_midi_event_t ev;
      memset(&ev, 0, sizeof(ev));
      ev.cable = cable;
      ev.type = USB_HOST_MIDI_TUNE_REQUEST;
      emit(ev);
      memset(&st, 0, sizeof(st));
    }
    return;
  }

  if (st.status == MIDI_STATUS_SYSEX_START) {
    if (st.sysex_len < USB_HOST_MIDI_SYSEX_MAX) {
      st.sysex[st.sysex_len++] = byte;
    } else {
      st.sysex_truncated = 1;
    }
    return;
  }

  if (st.status < 0x80 || st.got >= st.need) {
    return;
  }
  if (st.got == 0) {
    st.data1 = byte;
  } else {
    st.data2 = byte;
  }
  st.got++;
  if (st.got < st.need) {
    return;
  }

  usb_host_midi_event_t ev;
  memset(&ev, 0, sizeof(ev));
  ev.cable = cable;
  ev.data1 = st.data1;
  ev.data2 = st.data2;
  if (st.status < 0xF0) {
    ev.channel = (uint8_t)((st.status & 0x0f) + 1);
    switch (st.status & 0xF0) {
      case 0x80: ev.type = USB_HOST_MIDI_NOTE_OFF; break;
      case 0x90: ev.type = USB_HOST_MIDI_NOTE_ON; break;
      case 0xA0: ev.type = USB_HOST_MIDI_POLY_PRESSURE; break;
      case 0xB0: ev.type = USB_HOST_MIDI_CONTROL_CHANGE; break;
      case 0xC0: ev.type = USB_HOST_MIDI_PROGRAM_CHANGE; break;
      case 0xD0: ev.type = USB_HOST_MIDI_CHANNEL_PRESSURE; break;
      case 0xE0:
        ev.type = USB_HOST_MIDI_PITCH_BEND;
        ev.bend = (int16_t)(((uint16_t)st.data2 << 7 | st.data1) - 8192);
        break;
      default: memset(&st, 0, sizeof(st)); return;
    }
  } else if (st.status == MIDI_STATUS_SYSCOM_TIME_CODE_QUARTER_FRAME) {
    ev.type = USB_HOST_MIDI_TIME_CODE;
  } else if (st.status == MIDI_STATUS_SYSCOM_SONG_POSITION_POINTER) {
    ev.type = USB_HOST_MIDI_SONG_POSITION;
  } else if (st.status == MIDI_STATUS_SYSCOM_SONG_SELECT) {
    ev.type = USB_HOST_MIDI_SONG_SELECT;
  } else {
    memset(&st, 0, sizeof(st));
    return;
  }
  emit(ev);
  memset(&st, 0, sizeof(st));
}

void USBHostMIDIClass::onMidiRx(uint8_t idx, const uint8_t *data, size_t len, uint8_t cable) {
  if (!_mounted || idx != _idx || data == nullptr) {
    return;
  }
  for (size_t i = 0; i < len; i++) {
    feedByte(cable, data[i]);
  }
}

void USBHostMIDIClass::onMidiMount(uint8_t idx, uint8_t daddr, uint8_t rx_cables, uint8_t tx_cables) {
  ensureQueues();
  if (_rx_queue != nullptr) {
    xQueueReset(rxQueue(_rx_queue));
  }
  if (_tx_queue != nullptr) {
    xQueueReset(txQueue(_tx_queue));
  }
  resetParser();
  _tx_hold = false;
  _idx = idx;
  _dev_addr = daddr;
  _rx_cables = rx_cables;
  _tx_cables = tx_cables;
  _rx_overflow = false;
  _mounted = true;
  pushLife(USB_HOST_MIDI_LIFE_MOUNT, idx, daddr, rx_cables, tx_cables);
}

void USBHostMIDIClass::onMidiUnmount(uint8_t idx) {
  if (_mounted && idx != _idx) {
    return;
  }
  _mounted = false;
  _tx_hold = false;
  _dev_addr = 0;
  _rx_cables = 0;
  _tx_cables = 0;
  resetParser();
  if (_rx_queue != nullptr) {
    xQueueReset(rxQueue(_rx_queue));
  }
  if (_tx_queue != nullptr) {
    xQueueReset(txQueue(_tx_queue));
  }
  pushLife(USB_HOST_MIDI_LIFE_UNMOUNT, idx, 0, 0, 0);
}

void USBHostMIDIClass::pushLife(uint8_t kind, uint8_t idx, uint8_t addr, uint8_t rx_cables, uint8_t tx_cables) {
  if (_life_queue == nullptr) {
    return;
  }
  UsbHostMidiLife note;
  note.kind = kind;
  note.idx = idx;
  note.addr = addr;
  note.rx_cables = rx_cables;
  note.tx_cables = tx_cables;
  if (xQueueSend(lifeQueue(_life_queue), &note, 0) == pdTRUE) {
    return;
  }
  /* Keep the newest transitions. Loop has not drained the queue. */
  UsbHostMidiLife drop;
  if (xQueueReceive(lifeQueue(_life_queue), &drop, 0) == pdTRUE) {
    (void)xQueueSend(lifeQueue(_life_queue), &note, 0);
  }
}

void USBHostMIDIClass::serviceTx() {
  if (!_mounted || _tx_queue == nullptr) {
    return;
  }
  bool any = false;
  for (;;) {
    if (!_mounted) {
      _tx_hold = false;
      break;
    }
    if (!_tx_hold) {
      TxFrame frame;
      if (xQueueReceive(txQueue(_tx_queue), &frame, 0) != pdTRUE) {
        break;
      }
      _tx_hold_frame = frame;
      _tx_hold = true;
    }
    uint32_t wrote = tuh_midi_stream_write(_idx, _tx_hold_frame.cable, _tx_hold_frame.data, _tx_hold_frame.len);
    any = true;
    if (wrote < _tx_hold_frame.len) {
      if (wrote > 0) {
        memmove(_tx_hold_frame.data, _tx_hold_frame.data + wrote, _tx_hold_frame.len - wrote);
        _tx_hold_frame.len = (uint8_t)(_tx_hold_frame.len - wrote);
      }
      /* Endpoint FIFO is full. The rest goes out on the next worker pass. */
      break;
    }
    _tx_hold = false;
  }
  if (any) {
    (void)tuh_midi_write_flush(_idx);
  }
}

void USBHostMIDIClass::dispatch() {
  if (_in_dispatch) {
    return;
  }
  _in_dispatch = true;
  if (_life_queue != nullptr) {
    UsbHostMidiLife note;
    while (xQueueReceive(lifeQueue(_life_queue), &note, 0) == pdTRUE) {
      if (note.kind == USB_HOST_MIDI_LIFE_MOUNT) {
        log_i("[USBHostMIDI] mount idx=%u addr=%u rx_cables=%u tx_cables=%u", note.idx, note.addr, note.rx_cables, note.tx_cables);
        if (_on_mount) {
          _on_mount();
        }
      } else {
        log_i("[USBHostMIDI] unmount idx=%u", note.idx);
        if (_on_unmount) {
          _on_unmount();
        }
      }
    }
  }
  if (_rx_queue != nullptr) {
    usb_host_midi_event_t event;
    while (_on_event && xQueueReceive(rxQueue(_rx_queue), &event, 0) == pdTRUE) {
      _on_event(event);
    }
  }
  _in_dispatch = false;
}

extern "C" {

void tuh_midi_mount_cb(uint8_t idx, const tuh_midi_mount_cb_t *mount_cb_data) {
  if (s_usb_host_midi == nullptr || mount_cb_data == nullptr) {
    return;
  }
  s_usb_host_midi->onMidiMount(idx, mount_cb_data->daddr, mount_cb_data->rx_cable_count, mount_cb_data->tx_cable_count);
}

void tuh_midi_umount_cb(uint8_t idx) {
  if (s_usb_host_midi != nullptr) {
    s_usb_host_midi->onMidiUnmount(idx);
  }
}

void tuh_midi_rx_cb(uint8_t idx, uint32_t xferred_bytes) {
  if (s_usb_host_midi == nullptr || xferred_bytes == 0) {
    return;
  }
  uint8_t buf[64];
  uint8_t cable = 0;
  for (;;) {
    uint32_t n = tuh_midi_stream_read(idx, &cable, buf, sizeof(buf));
    if (n == 0) {
      break;
    }
    s_usb_host_midi->onMidiRx(idx, buf, n, cable);
  }
}

void arduino_usb_host_midi_service(void) {
  if (s_usb_host_midi != nullptr) {
    s_usb_host_midi->serviceTx();
  }
}

void arduino_usb_host_midi_dispatch(void) {
  if (s_usb_host_midi != nullptr) {
    s_usb_host_midi->dispatch();
  }
}

}  // extern "C"

#endif /* SOC_USB_OTG_SUPPORTED && CONFIG_TINYUSB_ENABLED && CFG_TUH_ENABLED && CFG_TUH_MIDI */
