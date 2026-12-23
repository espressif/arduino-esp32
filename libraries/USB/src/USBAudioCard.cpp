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
#include "USBAudioCard.h"
#if SOC_USB_OTG_SUPPORTED
#if CONFIG_TINYUSB_AUDIO_ENABLED

#include "esp32-hal-tinyusb.h"
#include "USBAudioCardDescriptors.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <inttypes.h>

#if defined(UAC_USE_SYNCHRONOUS_MIC)
#include "USBAudioCardSyncMic.h"
#include "device/dcd.h"
#endif

ESP_EVENT_DEFINE_BASE(ARDUINO_USB_AUDIO_CARD_EVENTS);
esp_err_t arduino_usb_event_post(esp_event_base_t event_base, int32_t event_id, void *event_data, size_t event_data_size, TickType_t ticks_to_wait);
esp_err_t arduino_usb_event_handler_register_with(esp_event_base_t event_base, int32_t event_id, esp_event_handler_t event_handler, void *event_handler_arg);

static uint8_t _itf_num = 0;
static uint32_t _sample_rate = 48000;
static uint8_t _spk_channels = 2;
static uint8_t _mic_channels = 2;
static uint8_t _bits_per_sample = 24;
static uint8_t _bytes_per_sample = 4;
static bool _mute[3] = {false, false, false};
static int16_t _volume[3] = {0, 0, 0};
//static int32_t *_mic_buf = NULL; //[CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ / 4]
static int32_t *_spk_buf = NULL;  //[CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ / 4]
static arduino_usb_audio_card_data_handler_t _cb = NULL;
static USBAudioCard *_uac = NULL;

#if defined(UAC_USE_SYNCHRONOUS_MIC)
static constexpr uint16_t _usb_frames_per_second = 1000;
static constexpr uint16_t _usb_microframes_per_frame = 8;
static constexpr uint16_t _sync_mic_max_samples_per_frame = 48;
static uint16_t _sync_mic_samples_per_frame = 0;
static USBAudioCardSyncMicQueue _sync_mic_queue;
#endif

static bool _mic_is_synchronous() {
#if defined(UAC_USE_SYNCHRONOUS_MIC)
  return _sync_mic_samples_per_frame != 0;
#else
  return false;
#endif
}

static uint8_t _mic_sync_type() {
  return _mic_is_synchronous() ? TUSB_ISO_EP_ATT_SYNCHRONOUS : TUSB_ISO_EP_ATT_ASYNCHRONOUS;
}

#if defined(UAC_USE_SYNCHRONOUS_MIC)
void arduino_usb_audio_umount_cb(void) {
  _sync_mic_queue.reset();
}

#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
extern "C" void arduino_usb_audio_set_descriptor_speed(uint8_t *config, uint16_t length, tusb_speed_t speed) {
  if (!_mic_is_synchronous()) {
    return;
  }
  // Arduino builds the configuration before the bus negotiates its speed.
  // TinyUSB needs room for one extra sample even though we send fixed packets.
  bool mic_stream = false;
  for (uint16_t offset = 0; offset + 2 <= length;) {
    uint8_t *desc = config + offset;
    const uint8_t size = desc[0];
    if (size < 2 || size > length - offset) {
      return;
    }
    if (desc[1] == TUSB_DESC_INTERFACE && size >= 9) {
      mic_stream = desc[2] == _itf_num + 1 && desc[3] != 0;
    } else if (mic_stream && desc[1] == TUSB_DESC_ENDPOINT && size >= 7 && (desc[2] & TUSB_DIR_IN_MASK) && (desc[3] & 3) == TUSB_XFER_ISOCHRONOUS) {
      const uint16_t bytes = TUD_AUDIO_EP_SIZE(speed == TUSB_SPEED_HIGH, _sample_rate, _bytes_per_sample, _mic_channels);
      desc[4] = tu_u16_low(bytes);
      desc[5] = tu_u16_high(bytes);
      return;
    }
    offset += size;
  }
}
#endif

extern "C" void tud_event_hook_cb(uint8_t, uint32_t event_id, bool) {
  // Suspend preserves the alternate setting; reset and unplug close it.
  switch (event_id) {
#if defined(DCD_EVENT_BUS_RESET)
    case DCD_EVENT_BUS_RESET_START:
#endif
    case DCD_EVENT_BUS_RESET:
    case DCD_EVENT_UNPLUGGED:
      _sync_mic_queue.reset();
      break;
    case DCD_EVENT_SUSPEND:
      _sync_mic_queue.setSuspended(true);
      break;
    case DCD_EVENT_RESUME:
      _sync_mic_queue.setSuspended(false);
      break;
    default:
      break;
  }
}

extern "C" bool tud_audio_tx_done_isr(uint8_t, uint16_t, uint8_t func, uint8_t, uint8_t) {
  if (func != 0 || !_mic_is_synchronous()) {
    return true;
  }
  tu_fifo_t *fifo = tud_audio_n_get_ep_in_ff(func);
  if (fifo == nullptr) {
    return true;
  }
  // TinyUSB has scheduled an IN transfer. Keep one nominal packet in its FIFO
  // for the following interval, so its stock controller sees no level variation.
  const uint8_t intervals_per_ms = tud_speed_get() == TUSB_SPEED_HIGH ? _usb_microframes_per_frame : 1;
  const uint16_t samples = _sync_mic_samples_per_frame / intervals_per_ms;
  const uint16_t packet_bytes = samples * sizeof(int16_t);
  tud_audio_n_set_ep_in_fifo_threshold(func, packet_bytes);
  const uint16_t queued = tu_fifo_count(fifo);
  if (queued >= packet_bytes) {
    return true;
  }
  int16_t packet[_sync_mic_max_samples_per_frame]{};
  const uint16_t missing_samples = (packet_bytes - queued) / sizeof(int16_t);
  _sync_mic_queue.readPacket(packet, missing_samples, intervals_per_ms);
  tud_audio_n_write(func, packet, missing_samples * sizeof(int16_t));
  return true;
}
#endif

// The multi-rate state is opt-in via UAC_USE_MULTIPLE_RATES. The UAC1 descriptor
// builders that follow are enabled only for the selected full-speed port; the
// high-speed (UAC2) path advertises rates through its clock source controls.
#if defined(UAC_USE_MULTIPLE_RATES)
static uint32_t _sample_rates[USBAudioCard::UAC_MAX_SAMPLE_RATES] = {48000};
static uint8_t _num_sample_rates = 1;
static uint32_t _max_sample_rate = 48000;

static bool _is_sample_rate_supported(uint32_t rate) {
  for (uint8_t i = 0; i < _num_sample_rates; i++) {
    if (_sample_rates[i] == rate) {
      return true;
    }
  }
  return false;
}
#endif

#if defined(UAC_USE_MULTIPLE_RATES) && (!TUD_OPT_HIGH_SPEED || ARDUINO_USB_PORT != 0)

// UAC1 (full-speed) multi-rate descriptor builders.
//
// TUD_AUDIO10_DESC_TYPE_I_FORMAT derives the advertised sample-rate COUNT from
// the number of macro arguments (bSamFreqType = TU_ARGS_NUM(...)), so the count
// must be a compile-time value while the values stay runtime (_sample_rates[]).
// Each topology is therefore expanded once per admissible count via a switch on
// _num_sample_rates, using numeric literals (token-pasting does not expand
// identifiers, so templates on N cannot be used here).

#define _UAC10_FREQS_1(_r)   (_r)[0]
#define _UAC10_FREQS_2(_r)   (_r)[0], (_r)[1]
#define _UAC10_FREQS_3(_r)   (_r)[0], (_r)[1], (_r)[2]
#define _UAC10_FREQS_4(_r)   (_r)[0], (_r)[1], (_r)[2], (_r)[3]
#define _UAC10_FREQS_5(_r)   (_r)[0], (_r)[1], (_r)[2], (_r)[3], (_r)[4]
#define _UAC10_FREQS_6(_r)   (_r)[0], (_r)[1], (_r)[2], (_r)[3], (_r)[4], (_r)[5]
#define _UAC10_FREQS_7(_r)   (_r)[0], (_r)[1], (_r)[2], (_r)[3], (_r)[4], (_r)[5], (_r)[6]
#define _UAC10_FREQS_8(_r)   (_r)[0], (_r)[1], (_r)[2], (_r)[3], (_r)[4], (_r)[5], (_r)[6], (_r)[7]
#define _UAC10_FREQS(_n, _r) _UAC10_FREQS_##_n(_r)  // _n MUST be a numeric literal

#define _UAC10_CASES(_m) _m(1) _m(2) _m(3) _m(4) _m(5) _m(6) _m(7) _m(8)

// Keep the public cap in sync with the cases above. Lowering it is safe (the constructor rejects
// larger counts and the extra cases become dead code), but raising it would require additional
// cases in _UAC10_CASES and corresponding TinyUSB macro expansion support.
static_assert(
  USBAudioCard::UAC_MAX_SAMPLE_RATES <= 8, "UAC_MAX_SAMPLE_RATES must not exceed the 8 cases expanded by _UAC10_CASES (TinyUSB TU_ARGS_APPLY_EXPAND limit)"
);

#define _UAC10_CASE_HEADSET_STEREO(_n)                                                                                                            \
  case _n:                                                                                                                                        \
  {                                                                                                                                               \
    uint8_t descriptor[TUD_AUDIO10_HEADSET_STEREO_DESC_LEN(_n)] = {TUD_AUDIO10_HEADSET_STEREO_DESCRIPTOR(                                         \
      _itf_num, str_index, ep_num, (uint8_t)(ep_num | 0x80), _max_sample_rate, _spk_channels, _mic_channels, _bytes_per_sample, _bits_per_sample, \
      _UAC10_FREQS(_n, _sample_rates)                                                                                                             \
    )};                                                                                                                                           \
    *itf += 3;                                                                                                                                    \
    memcpy(dst, descriptor, sizeof(descriptor));                                                                                                  \
    return sizeof(descriptor);                                                                                                                    \
  }

#define _UAC10_CASE_HEADSET_MONO(_n)                                                                                                              \
  case _n:                                                                                                                                        \
  {                                                                                                                                               \
    uint8_t descriptor[TUD_AUDIO10_HEADSET_MONO_DESC_LEN(_n)] = {TUD_AUDIO10_HEADSET_MONO_DESCRIPTOR(                                             \
      _itf_num, str_index, ep_num, (uint8_t)(ep_num | 0x80), _max_sample_rate, _spk_channels, _mic_channels, _bytes_per_sample, _bits_per_sample, \
      _UAC10_FREQS(_n, _sample_rates)                                                                                                             \
    )};                                                                                                                                           \
    *itf += 3;                                                                                                                                    \
    memcpy(dst, descriptor, sizeof(descriptor));                                                                                                  \
    return sizeof(descriptor);                                                                                                                    \
  }

#define _UAC10_CASE_SPEAKER_STEREO(_n)                                                                                                   \
  case _n:                                                                                                                               \
  {                                                                                                                                      \
    uint8_t descriptor[TUD_AUDIO10_SPEAKER_STEREO_DESC_LEN(_n)] = {TUD_AUDIO10_SPEAKER_STEREO_DESCRIPTOR(                                \
      _itf_num, str_index, ep_num, _max_sample_rate, _spk_channels, _bytes_per_sample, _bits_per_sample, _UAC10_FREQS(_n, _sample_rates) \
    )};                                                                                                                                  \
    *itf += 2;                                                                                                                           \
    memcpy(dst, descriptor, sizeof(descriptor));                                                                                         \
    return sizeof(descriptor);                                                                                                           \
  }

#define _UAC10_CASE_SPEAKER_MONO(_n)                                                                                                     \
  case _n:                                                                                                                               \
  {                                                                                                                                      \
    uint8_t descriptor[TUD_AUDIO10_SPEAKER_MONO_DESC_LEN(_n)] = {TUD_AUDIO10_SPEAKER_MONO_DESCRIPTOR(                                    \
      _itf_num, str_index, ep_num, _max_sample_rate, _spk_channels, _bytes_per_sample, _bits_per_sample, _UAC10_FREQS(_n, _sample_rates) \
    )};                                                                                                                                  \
    *itf += 2;                                                                                                                           \
    memcpy(dst, descriptor, sizeof(descriptor));                                                                                         \
    return sizeof(descriptor);                                                                                                           \
  }

#define _UAC10_CASE_MICROPHONE(_n)                                                                                                           \
  case _n:                                                                                                                                   \
  {                                                                                                                                          \
    uint8_t descriptor[TUD_AUDIO10_MICROPHONE_DESC_LEN(_n)] = {TUD_AUDIO10_MICROPHONE_DESCRIPTOR_WITH_SYNC(                                  \
      _itf_num, str_index, (uint8_t)(ep_num | 0x80), _mic_sync_type(), _max_sample_rate, _mic_channels, _bytes_per_sample, _bits_per_sample, \
      _UAC10_FREQS(_n, _sample_rates)                                                                                                        \
    )};                                                                                                                                      \
    *itf += 2;                                                                                                                               \
    memcpy(dst, descriptor, sizeof(descriptor));                                                                                             \
    return sizeof(descriptor);                                                                                                               \
  }

static uint16_t _uac10_headset_stereo(uint8_t *dst, uint8_t *itf, uint8_t str_index) {
  uint8_t ep_num = tinyusb_get_free_duplex_endpoint();
  TU_VERIFY(ep_num != 0);
  switch (_num_sample_rates) {
    _UAC10_CASES(_UAC10_CASE_HEADSET_STEREO)
    default: return 0;
  }
}

static uint16_t _uac10_headset_mono(uint8_t *dst, uint8_t *itf, uint8_t str_index) {
  uint8_t ep_num = tinyusb_get_free_duplex_endpoint();
  TU_VERIFY(ep_num != 0);
  switch (_num_sample_rates) {
    _UAC10_CASES(_UAC10_CASE_HEADSET_MONO)
    default: return 0;
  }
}

static uint16_t _uac10_speaker_stereo(uint8_t *dst, uint8_t *itf, uint8_t str_index) {
  uint8_t ep_num = tinyusb_get_free_out_endpoint();
  TU_VERIFY(ep_num != 0);
  switch (_num_sample_rates) {
    _UAC10_CASES(_UAC10_CASE_SPEAKER_STEREO)
    default: return 0;
  }
}

static uint16_t _uac10_speaker_mono(uint8_t *dst, uint8_t *itf, uint8_t str_index) {
  uint8_t ep_num = tinyusb_get_free_out_endpoint();
  TU_VERIFY(ep_num != 0);
  switch (_num_sample_rates) {
    _UAC10_CASES(_UAC10_CASE_SPEAKER_MONO)
    default: return 0;
  }
}

static uint16_t _uac10_microphone(uint8_t *dst, uint8_t *itf, uint8_t str_index) {
  uint8_t ep_num = tinyusb_get_free_in_endpoint();
  TU_VERIFY(ep_num != 0);
  switch (_num_sample_rates) {
    _UAC10_CASES(_UAC10_CASE_MICROPHONE)
    default: return 0;
  }
}

#endif  // defined(UAC_USE_MULTIPLE_RATES) && (!TUD_OPT_HIGH_SPEED || ARDUINO_USB_PORT != 0)

uint16_t tusb_audio_load_descriptor(uint8_t *dst, uint8_t *itf) {
  _itf_num = *itf;
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  uint8_t str_index = tinyusb_add_string_descriptor("TinyUSB UAC2");
  if (_spk_channels == 2 && _mic_channels > 0) {
    // Stereo Headset
    uint8_t ep_num = tinyusb_get_free_duplex_endpoint();
    TU_VERIFY(ep_num != 0);
    uint8_t int_ep_num = tinyusb_get_free_in_endpoint();
    TU_VERIFY(int_ep_num != 0);
    uint8_t descriptor[TUD_AUDIO20_HEADSET_STEREO_DESC_LEN] = {
      // Interface number, string index, EP Out & EP In & EP Interrupt address, max sample rate, speaker channels, mic channels, bytes per sample RX/TX, bits used per sample RX/TX
      TUD_AUDIO20_HEADSET_STEREO_DESCRIPTOR(
        _itf_num, str_index, ep_num, (uint8_t)(ep_num | 0x80), (uint8_t)(int_ep_num | 0x80), CFG_TUD_AUDIO_MAX_SAMPLE_RATE, _spk_channels, _mic_channels,
        _bytes_per_sample, _bits_per_sample
      )
    };
    *itf += 3;
    memcpy(dst, descriptor, TUD_AUDIO20_HEADSET_STEREO_DESC_LEN);
    return TUD_AUDIO20_HEADSET_STEREO_DESC_LEN;
  } else if (_spk_channels == 1 && _mic_channels > 0) {
    // Mono Headset
    uint8_t ep_num = tinyusb_get_free_duplex_endpoint();
    TU_VERIFY(ep_num != 0);
    uint8_t int_ep_num = tinyusb_get_free_in_endpoint();
    TU_VERIFY(int_ep_num != 0);
    uint8_t descriptor[TUD_AUDIO20_HEADSET_MONO_DESC_LEN] = {
      // Interface number, string index, EP Out & EP In & EP Interrupt address, max sample rate, speaker channels, mic channels, bytes per sample RX/TX, bits used per sample RX/TX
      TUD_AUDIO20_HEADSET_MONO_DESCRIPTOR(
        _itf_num, str_index, ep_num, (uint8_t)(ep_num | 0x80), (uint8_t)(int_ep_num | 0x80), CFG_TUD_AUDIO_MAX_SAMPLE_RATE, _spk_channels, _mic_channels,
        _bytes_per_sample, _bits_per_sample
      )
    };
    *itf += 3;
    memcpy(dst, descriptor, TUD_AUDIO20_HEADSET_MONO_DESC_LEN);
    return TUD_AUDIO20_HEADSET_MONO_DESC_LEN;
  } else if (_spk_channels == 2 && _mic_channels == 0) {
    // Stereo Speaker
    uint8_t ep_num = tinyusb_get_free_out_endpoint();
    TU_VERIFY(ep_num != 0);
    uint8_t int_ep_num = tinyusb_get_free_in_endpoint();
    TU_VERIFY(int_ep_num != 0);
    uint8_t descriptor[TUD_AUDIO20_SPEAKER_STEREO_DESC_LEN] = {
      // Interface number, string index, EP Out & EP In & EP Interrupt address, max sample rate, speaker channels, mic channels, bytes per sample RX/TX, bits used per sample RX/TX
      TUD_AUDIO20_SPEAKER_STEREO_DESCRIPTOR(
        _itf_num, str_index, ep_num, (uint8_t)(int_ep_num | 0x80), CFG_TUD_AUDIO_MAX_SAMPLE_RATE, _spk_channels, _bytes_per_sample, _bits_per_sample
      )
    };
    *itf += 2;
    memcpy(dst, descriptor, TUD_AUDIO20_SPEAKER_STEREO_DESC_LEN);
    return TUD_AUDIO20_SPEAKER_STEREO_DESC_LEN;
  } else if (_spk_channels == 1 && _mic_channels == 0) {
    // Mono Speaker
    uint8_t ep_num = tinyusb_get_free_out_endpoint();
    TU_VERIFY(ep_num != 0);
    uint8_t int_ep_num = tinyusb_get_free_in_endpoint();
    TU_VERIFY(int_ep_num != 0);
    uint8_t descriptor[TUD_AUDIO20_SPEAKER_MONO_DESC_LEN] = {
      // Interface number, string index, EP Out & EP In & EP Interrupt address, max sample rate, speaker channels, mic channels, bytes per sample RX/TX, bits used per sample RX/TX
      TUD_AUDIO20_SPEAKER_MONO_DESCRIPTOR(
        _itf_num, str_index, ep_num, (uint8_t)(int_ep_num | 0x80), CFG_TUD_AUDIO_MAX_SAMPLE_RATE, _spk_channels, _bytes_per_sample, _bits_per_sample
      )
    };
    *itf += 2;
    memcpy(dst, descriptor, TUD_AUDIO20_SPEAKER_MONO_DESC_LEN);
    return TUD_AUDIO20_SPEAKER_MONO_DESC_LEN;
  } else if (_spk_channels == 0 && _mic_channels > 0) {
    // Microphone(s)
    uint8_t ep_num = tinyusb_get_free_in_endpoint();
    TU_VERIFY(ep_num != 0);
    uint8_t int_ep_num = tinyusb_get_free_in_endpoint();
    TU_VERIFY(int_ep_num != 0);
    const bool synchronous = _mic_is_synchronous();
    const uint8_t clock_attributes =
      synchronous ? (AUDIO20_CLOCK_SOURCE_ATT_INT_FIX_CLK | AUDIO20_CLOCK_SOURCE_ATT_CLK_SYC_SOF) : AUDIO20_CLOCK_SOURCE_ATT_INT_PRO_CLK;
    const uint8_t frequency_control = synchronous ? AUDIO20_CTRL_R : AUDIO20_CTRL_RW;
    const uint8_t clock_controls = (frequency_control << AUDIO20_CLOCK_SOURCE_CTRL_CLK_FRQ_POS) | (AUDIO20_CTRL_R << AUDIO20_CLOCK_SOURCE_CTRL_CLK_VAL_POS);
    // Use the full-speed limit until TinyUSB requests the configuration at the negotiated speed.
    const uint32_t max_rate = synchronous ? _sample_rate : CFG_TUD_AUDIO_MAX_SAMPLE_RATE;
    const uint16_t max_packet_bytes = TUD_AUDIO_EP_SIZE(!synchronous, max_rate, _bytes_per_sample, _mic_channels);
    uint8_t descriptor[TUD_AUDIO20_MICROPHONE_DESC_LEN] = {TUD_AUDIO20_MICROPHONE_DESCRIPTOR_WITH_SYNC(
      _itf_num, str_index, (uint8_t)(ep_num | 0x80), (uint8_t)(int_ep_num | 0x80), _mic_sync_type(), clock_attributes, clock_controls, max_packet_bytes,
      _mic_channels, _bytes_per_sample, _bits_per_sample
    )};
    *itf += 2;
    memcpy(dst, descriptor, TUD_AUDIO20_MICROPHONE_DESC_LEN);
    return TUD_AUDIO20_MICROPHONE_DESC_LEN;
  }
#else
  uint8_t str_index = tinyusb_add_string_descriptor("TinyUSB UAC1");
#ifdef UAC_USE_MULTIPLE_RATES
  if (_spk_channels == 2 && _mic_channels > 0) {
    // Stereo Headset
    return _uac10_headset_stereo(dst, itf, str_index);
  } else if (_spk_channels == 1 && _mic_channels > 0) {
    // Mono Headset
    return _uac10_headset_mono(dst, itf, str_index);
  } else if (_spk_channels == 2 && _mic_channels == 0) {
    // Stereo Speaker
    return _uac10_speaker_stereo(dst, itf, str_index);
  } else if (_spk_channels == 1 && _mic_channels == 0) {
    // Mono Speaker
    return _uac10_speaker_mono(dst, itf, str_index);
  } else if (_spk_channels == 0 && _mic_channels > 0) {
    // Microphone(s)
    return _uac10_microphone(dst, itf, str_index);
  }
#else
  if (_spk_channels == 2 && _mic_channels > 0) {
    // Stereo Headset
    uint8_t ep_num = tinyusb_get_free_duplex_endpoint();
    TU_VERIFY(ep_num != 0);
    uint8_t descriptor[TUD_AUDIO10_HEADSET_STEREO_DESC_LEN(1)] = {
      // Interface number, string index, EP Out & EP In address, max sample rate, speaker channels, mic channels, bytes per sample RX/TX, bits used per sample RX/TX, sample rate
      TUD_AUDIO10_HEADSET_STEREO_DESCRIPTOR(
        _itf_num, str_index, ep_num, (uint8_t)(ep_num | 0x80), 48000, _spk_channels, _mic_channels, _bytes_per_sample, _bits_per_sample, _sample_rate
      )
    };
    *itf += 3;
    memcpy(dst, descriptor, TUD_AUDIO10_HEADSET_STEREO_DESC_LEN(1));
    return TUD_AUDIO10_HEADSET_STEREO_DESC_LEN(1);
  } else if (_spk_channels == 1 && _mic_channels > 0) {
    // Mono Headset
    uint8_t ep_num = tinyusb_get_free_duplex_endpoint();
    TU_VERIFY(ep_num != 0);
    uint8_t descriptor[TUD_AUDIO10_HEADSET_MONO_DESC_LEN(1)] = {
      // Interface number, string index, EP Out & EP In address, max sample rate, speaker channels, mic channels, bytes per sample RX/TX, bits used per sample RX/TX, sample rate
      TUD_AUDIO10_HEADSET_MONO_DESCRIPTOR(
        _itf_num, str_index, ep_num, (uint8_t)(ep_num | 0x80), 48000, _spk_channels, _mic_channels, _bytes_per_sample, _bits_per_sample, _sample_rate
      )
    };
    *itf += 3;
    memcpy(dst, descriptor, TUD_AUDIO10_HEADSET_MONO_DESC_LEN(1));
    return TUD_AUDIO10_HEADSET_MONO_DESC_LEN(1);
  } else if (_spk_channels == 2 && _mic_channels == 0) {
    // Stereo Speaker
    uint8_t ep_num = tinyusb_get_free_out_endpoint();
    TU_VERIFY(ep_num != 0);
    uint8_t descriptor[TUD_AUDIO10_SPEAKER_STEREO_DESC_LEN(1)] = {
      // Interface number, string index, EP Out address, max sample rate, speaker channels, bytes per sample RX/TX, bits used per sample RX/TX, sample rate
      TUD_AUDIO10_SPEAKER_STEREO_DESCRIPTOR(_itf_num, str_index, ep_num, 48000, _spk_channels, _bytes_per_sample, _bits_per_sample, _sample_rate)
    };
    *itf += 2;
    memcpy(dst, descriptor, TUD_AUDIO10_SPEAKER_STEREO_DESC_LEN(1));
    return TUD_AUDIO10_SPEAKER_STEREO_DESC_LEN(1);
  } else if (_spk_channels == 1 && _mic_channels == 0) {
    // Mono Speaker
    uint8_t ep_num = tinyusb_get_free_out_endpoint();
    TU_VERIFY(ep_num != 0);
    uint8_t descriptor[TUD_AUDIO10_SPEAKER_MONO_DESC_LEN(1)] = {
      // Interface number, string index, EP Out address, max sample rate, speaker channels, bytes per sample RX/TX, bits used per sample RX/TX, sample rate
      TUD_AUDIO10_SPEAKER_MONO_DESCRIPTOR(_itf_num, str_index, ep_num, 48000, _spk_channels, _bytes_per_sample, _bits_per_sample, _sample_rate)
    };
    *itf += 2;
    memcpy(dst, descriptor, TUD_AUDIO10_SPEAKER_MONO_DESC_LEN(1));
    return TUD_AUDIO10_SPEAKER_MONO_DESC_LEN(1);
  } else if (_spk_channels == 0 && _mic_channels > 0) {
    // Microphone(s)
    uint8_t ep_num = tinyusb_get_free_in_endpoint();
    TU_VERIFY(ep_num != 0);
    // The descriptor macro reserves an extra sample for TinyUSB's size check.
    const uint32_t max_rate = _mic_is_synchronous() ? _sample_rate : 48000;
    uint8_t descriptor[TUD_AUDIO10_MICROPHONE_DESC_LEN(1)] = {
      // Interface number, string index, EP In address, max sample rate, microphone channels, bytes per sample RX/TX, bits used per sample RX/TX, sample rate
      TUD_AUDIO10_MICROPHONE_DESCRIPTOR_WITH_SYNC(
        _itf_num, str_index, (uint8_t)(ep_num | 0x80), _mic_sync_type(), max_rate, _mic_channels, _bytes_per_sample, _bits_per_sample, _sample_rate
      )
    };
    *itf += 2;
    memcpy(dst, descriptor, TUD_AUDIO10_MICROPHONE_DESC_LEN(1));
    return TUD_AUDIO10_MICROPHONE_DESC_LEN(1);
  }
#endif  // UAC_USE_MULTIPLE_RATES
#endif  // TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  return 0;
}

static constexpr size_t _uacSpkBufSize = 2 * CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX;
static constexpr size_t _uacSpkMaxReads = (CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ + _uacSpkBufSize - 1) / _uacSpkBufSize;
TaskHandle_t _uacReceiveTaskHandle = NULL;
void _uacReceiveTask(void *pvParameters) {
  for (;;) {
    // Drain up to one FIFO's worth per poll so incoming data can't prevent the task from sleeping.
    for (size_t i = 0; i < _uacSpkMaxReads; ++i) {
      uint16_t len = tud_audio_read(_spk_buf, _uacSpkBufSize);
      if (len > 0 && _cb != NULL) {
        _cb(_spk_buf, len);
      }
      if (len < _uacSpkBufSize) {
        break;
      }
    }
    delay(2);
  }
}

#define dump_control_request(p_request)                                                                                                          \
  log_v(                                                                                                                                         \
    "Control request: bRequest = 0x%x, wValue = 0x%x, wIndex = 0x%x, wLength = 0x%x", p_request->bRequest, p_request->wValue, p_request->wIndex, \
    p_request->wLength                                                                                                                           \
  )

// Invoked when audio class specific set request received for an EP
bool tud_audio_set_req_ep_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *pBuff) {
  (void)rhport;
  dump_control_request(p_request);
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  (void)pBuff;
  (void)p_request;
  return false;
#else
  uint8_t ctrlSel = TU_U16_HIGH(p_request->wValue);
  if (ctrlSel == AUDIO10_EP_CTRL_SAMPLING_FREQ && p_request->bRequest == AUDIO10_CS_REQ_SET_CUR && p_request->wLength == 3) {
    uint32_t rate = (uint32_t)pBuff[0] | ((uint32_t)pBuff[1] << 8) | ((uint32_t)pBuff[2] << 16);
    if (_mic_is_synchronous() && rate != _sample_rate) {
      log_w("Cannot change the synchronous microphone rate from %" PRIu32 " Hz to %" PRIu32 " Hz", _sample_rate, rate);
      return false;
    }
#ifdef UAC_USE_MULTIPLE_RATES
    if (!_is_sample_rate_supported(rate)) {
      log_w("Sample rate %" PRIu32 " is not in the advertised list, rejecting", rate);
      return false;
    }
#endif
    _sample_rate = rate;
    log_d("EP set current freq: %" PRIu32, _sample_rate);
    // Send SAMPLE RATE Event
    arduino_usb_audio_card_event_data_t p;
    p.sample_rate.rate = _sample_rate;
    arduino_usb_event_post(
      ARDUINO_USB_AUDIO_CARD_EVENTS, ARDUINO_USB_AUDIO_CARD_SAMPLE_RATE_EVENT, &p, sizeof(arduino_usb_audio_card_event_data_t), portMAX_DELAY
    );
    return true;
  }
  log_w("Set EP request not handled, ctrlSel = %d, bRequest = %d, wLength = %d", ctrlSel, p_request->bRequest, p_request->wLength);
  return false;
#endif  // TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
}

// Invoked when audio class specific get request received for an EP
bool tud_audio_get_req_ep_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
  dump_control_request(p_request);
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  (void)rhport;
  (void)p_request;
  return false;
#else
  uint8_t ctrlSel = TU_U16_HIGH(p_request->wValue);
  if (ctrlSel == AUDIO10_EP_CTRL_SAMPLING_FREQ && p_request->bRequest == AUDIO10_CS_REQ_GET_CUR) {
    log_d("EP get current freq");
    uint8_t freq[3];
    freq[0] = (uint8_t)(_sample_rate & 0xFF);
    freq[1] = (uint8_t)((_sample_rate >> 8) & 0xFF);
    freq[2] = (uint8_t)((_sample_rate >> 16) & 0xFF);
    return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, freq, sizeof(freq));
  }
  log_w("Get EP request not handled, ctrlSel = %d, bRequest = %d, wLength = %d", ctrlSel, p_request->bRequest, p_request->wLength);
  return false;
#endif
}

// Invoked when audio class specific get request received for an entity
bool tud_audio_get_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
  uint8_t channelNum = TU_U16_LOW(p_request->wValue);
  uint8_t ctrlSel = TU_U16_HIGH(p_request->wValue);
  uint8_t entityID = TU_U16_HIGH(p_request->wIndex);

  dump_control_request(p_request);

#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  if (entityID == UAC2_ENTITY_CLOCK) {
    if (ctrlSel == AUDIO20_CS_CTRL_SAM_FREQ) {
      if (p_request->bRequest == AUDIO20_CS_REQ_CUR) {
        log_d("Clock get current freq %" PRIu32, _sample_rate);
        audio20_control_cur_4_t curf = {(int32_t)tu_htole32(_sample_rate)};
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &curf, sizeof(curf));
      } else if (p_request->bRequest == AUDIO20_CS_REQ_RANGE) {
#ifdef UAC_USE_MULTIPLE_RATES
        audio20_control_range_4_n_t(USBAudioCard::UAC_MAX_SAMPLE_RATES) rangef = {};
        rangef.wNumSubRanges = tu_htole16(_num_sample_rates);
        for (uint8_t i = 0; i < _num_sample_rates; i++) {
          rangef.subrange[i].bMin = (int32_t)tu_htole32(_sample_rates[i]);
          rangef.subrange[i].bMax = (int32_t)tu_htole32(_sample_rates[i]);
          rangef.subrange[i].bRes = tu_htole32(0);
          log_d("Clock Range %u: %" PRIu32 ", %" PRIu32 ", %u", i, _sample_rates[i], _sample_rates[i], 0);
        }
        uint16_t range_len = sizeof(rangef.wNumSubRanges) + _num_sample_rates * sizeof(rangef.subrange[0]);
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &rangef, range_len);
#else
        audio20_control_range_4_n_t(1) rangef = {.wNumSubRanges = tu_htole16(1)};
        rangef.subrange[0].bMin = (int32_t)tu_htole32(_sample_rate);
        rangef.subrange[0].bMax = (int32_t)tu_htole32(_sample_rate);
        rangef.subrange[0].bRes = (int32_t)tu_htole32(0);
        log_d("Clock Range %" PRIu32 ", %" PRIu32 ", %d", _sample_rate, _sample_rate, 0);
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &rangef, sizeof(rangef));
#endif
      }
    } else if (ctrlSel == AUDIO20_CS_CTRL_CLK_VALID && p_request->bRequest == AUDIO20_CS_REQ_CUR) {
      audio20_control_cur_1_t cur_valid = {.bCur = 1};
      log_d("Clock get is valid %u", cur_valid.bCur);
      return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &cur_valid, sizeof(cur_valid));
    }
    log_w("Clock get request not supported, entityID = %u, ctrlSel = %u, bRequest = %u", entityID, ctrlSel, p_request->bRequest);
    return false;
  } else if (entityID == UAC2_ENTITY_SPK_FEATURE_UNIT) {
    uint8_t channel = channelNum;
    if (channel != 0 && channel > _spk_channels) {
      log_w("Invalid speaker channel %u for feature unit get request (spk_channels=%u)", channel, _spk_channels);
      return false;
    }
    if (ctrlSel == AUDIO20_FU_CTRL_MUTE && p_request->bRequest == AUDIO20_CS_REQ_CUR) {
      audio20_control_cur_1_t mute1 = {.bCur = _mute[channelNum]};
      log_d("Get channel %u mute %d", channelNum, mute1.bCur);
      return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &mute1, sizeof(mute1));
    } else if (ctrlSel == AUDIO20_FU_CTRL_VOLUME) {
      if (p_request->bRequest == AUDIO20_CS_REQ_RANGE) {
        audio20_control_range_2_n_t(1)
          range_vol = {.wNumSubRanges = tu_htole16(1), .subrange = {{.bMin = tu_htole16(-50 * 256), .bMax = tu_htole16(0), .bRes = tu_htole16(256)}}};
        log_d(
          "Get channel %u volume range (%d, %d, %u) dB", channelNum, range_vol.subrange[0].bMin / 256, range_vol.subrange[0].bMax / 256,
          range_vol.subrange[0].bRes / 256
        );
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &range_vol, sizeof(range_vol));
      } else if (p_request->bRequest == AUDIO20_CS_REQ_CUR) {
        audio20_control_cur_2_t cur_vol = {.bCur = tu_htole16(_volume[channelNum])};
        log_d("Get channel %u volume %d dB", channelNum, cur_vol.bCur / 256);
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &cur_vol, sizeof(cur_vol));
      }
    }
    log_w("Feature unit get request not supported, entityID = %u, ctrlSel = %u, bRequest = %u", entityID, ctrlSel, p_request->bRequest);
    return false;
  }
  log_w("Get request not handled, entityID = %d, ctrlSel = %d, bRequest = %d", entityID, ctrlSel, p_request->bRequest);
  return false;
#else
  if (entityID == UAC1_ENTITY_SPK_FEATURE_UNIT) {
    if (ctrlSel == AUDIO10_FU_CTRL_MUTE) {
      uint8_t muted = _mute[channelNum];
      log_d("Get Mute of channel: %u", channelNum);
      return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &muted, 1);
    } else if (ctrlSel == AUDIO10_FU_CTRL_VOLUME) {
      if (p_request->bRequest == AUDIO10_CS_REQ_GET_CUR) {
        log_d("Get Volume of channel: %u", channelNum);
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &_volume[channelNum], sizeof(_volume[channelNum]));
      } else if (p_request->bRequest == AUDIO10_CS_REQ_GET_MIN) {
        log_d("Get Volume min of channel: %u", channelNum);
        int16_t vol_min = (int16_t)(-50 * 256);
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &vol_min, sizeof(vol_min));
      } else if (p_request->bRequest == AUDIO10_CS_REQ_GET_MAX) {
        log_d("Get Volume max of channel: %u", channelNum);
        int16_t vol_max = 0;
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &vol_max, sizeof(vol_max));
      } else if (p_request->bRequest == AUDIO10_CS_REQ_GET_RES) {
        log_d("Get Volume res of channel: %u", channelNum);
        int16_t vol_res = 256;  // 1 dB in 1/256 dB units
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &vol_res, sizeof(vol_res));
      } else {
        log_w(
          "Get Volume request not supported, entityID = %d, ctrlSel = %d, bRequest = %d, wLength = %d", entityID, ctrlSel, p_request->bRequest,
          p_request->wLength
        );
        return false;
      }
    }
  }
  log_w("Get request not handled, entityID = %d, ctrlSel = %d, bRequest = %d, wLength = %d", entityID, ctrlSel, p_request->bRequest, p_request->wLength);
  return false;
#endif
}

// Invoked when audio class specific set request received for an entity
bool tud_audio_set_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *buf) {
  (void)rhport;
  uint8_t channelNum = TU_U16_LOW(p_request->wValue);
  uint8_t ctrlSel = TU_U16_HIGH(p_request->wValue);
  uint8_t entityID = TU_U16_HIGH(p_request->wIndex);

  dump_control_request(p_request);

#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  if (entityID == UAC2_ENTITY_SPK_FEATURE_UNIT && p_request->bRequest == AUDIO20_CS_REQ_CUR) {
    if (ctrlSel == AUDIO20_FU_CTRL_MUTE) {
      TU_VERIFY(p_request->wLength == sizeof(audio20_control_cur_1_t));
      _mute[channelNum] = ((audio20_control_cur_1_t const *)buf)->bCur;
      log_d("Set channel %d Mute: %d", channelNum, _mute[channelNum]);
      // Send MUTE Event
      arduino_usb_audio_card_event_data_t p;
      p.mute.channel = (UAC_Channel)channelNum;
      p.mute.muted = _mute[channelNum];
      arduino_usb_event_post(ARDUINO_USB_AUDIO_CARD_EVENTS, ARDUINO_USB_AUDIO_CARD_MUTE_EVENT, &p, sizeof(arduino_usb_audio_card_event_data_t), portMAX_DELAY);
      return true;
    } else if (ctrlSel == AUDIO20_FU_CTRL_VOLUME) {
      TU_VERIFY(p_request->wLength == sizeof(audio20_control_cur_2_t));
      _volume[channelNum] = ((audio20_control_cur_2_t const *)buf)->bCur;
      log_d("Set channel %d volume: %d dB", channelNum, _volume[channelNum] / 256);
      // Send Volume Event
      arduino_usb_audio_card_event_data_t p;
      p.volume.channel = (UAC_Channel)channelNum;
      p.volume.db = _volume[channelNum] / 256;
      arduino_usb_event_post(
        ARDUINO_USB_AUDIO_CARD_EVENTS, ARDUINO_USB_AUDIO_CARD_VOLUME_EVENT, &p, sizeof(arduino_usb_audio_card_event_data_t), portMAX_DELAY
      );
      return true;
    }
    log_w("Feature unit set request not supported, entityID = %u, ctrlSel = %u, bRequest = %u", entityID, ctrlSel, p_request->bRequest);
    return false;
  } else if (entityID == UAC2_ENTITY_CLOCK && p_request->bRequest == AUDIO20_CS_REQ_CUR) {
    if (ctrlSel == AUDIO20_CS_CTRL_SAM_FREQ) {
      if (_mic_is_synchronous()) {
        log_w("The synchronous microphone clock is read-only");
        return false;
      }
      TU_VERIFY(p_request->wLength == sizeof(audio20_control_cur_4_t));
      uint32_t rate = tu_le32toh((uint32_t)((audio20_control_cur_4_t const *)buf)->bCur);
#ifdef UAC_USE_MULTIPLE_RATES
      if (!_is_sample_rate_supported(rate)) {
        log_w("Sample rate %" PRIu32 " is not in the advertised list, rejecting", rate);
        return false;
      }
#endif
      _sample_rate = rate;
      log_d("Clock set current freq: %" PRIu32, _sample_rate);
      // Send SAMPLE RATE Event
      arduino_usb_audio_card_event_data_t p;
      p.sample_rate.rate = _sample_rate;
      arduino_usb_event_post(
        ARDUINO_USB_AUDIO_CARD_EVENTS, ARDUINO_USB_AUDIO_CARD_SAMPLE_RATE_EVENT, &p, sizeof(arduino_usb_audio_card_event_data_t), portMAX_DELAY
      );
      return true;
    }
    log_w("Clock set request not supported, entityID = %u, ctrlSel = %u, bRequest = %u", entityID, ctrlSel, p_request->bRequest);
    return false;
  }
  log_w("Set request not handled, entityID = %d, ctrlSel = %d, bRequest = %d", entityID, ctrlSel, p_request->bRequest);
  return false;
#else
  if (entityID == UAC1_ENTITY_SPK_FEATURE_UNIT && p_request->bRequest == AUDIO10_CS_REQ_SET_CUR) {
    if (ctrlSel == AUDIO10_FU_CTRL_MUTE && p_request->wLength == 1) {
      _mute[channelNum] = buf[0];
      log_d("Set Mute: %d of channel: %u", _mute[channelNum], channelNum);
      // Send MUTE Event
      arduino_usb_audio_card_event_data_t p;
      p.mute.channel = (UAC_Channel)channelNum;
      p.mute.muted = _mute[channelNum];
      arduino_usb_event_post(ARDUINO_USB_AUDIO_CARD_EVENTS, ARDUINO_USB_AUDIO_CARD_MUTE_EVENT, &p, sizeof(arduino_usb_audio_card_event_data_t), portMAX_DELAY);
      return true;
    } else if (ctrlSel == AUDIO10_FU_CTRL_VOLUME && p_request->wLength == 2) {
      _volume[channelNum] = (int16_t)tu_unaligned_read16(buf);
      log_d("Set Volume: %d dB of channel: %u", _volume[channelNum] / 256, channelNum);
      // Send Volume Event
      arduino_usb_audio_card_event_data_t p;
      p.volume.channel = (UAC_Channel)channelNum;
      p.volume.db = _volume[channelNum] / 256;
      arduino_usb_event_post(
        ARDUINO_USB_AUDIO_CARD_EVENTS, ARDUINO_USB_AUDIO_CARD_VOLUME_EVENT, &p, sizeof(arduino_usb_audio_card_event_data_t), portMAX_DELAY
      );
      return true;
    }
  }
  log_w("Set request not handled, entityID = %d, ctrlSel = %d, bRequest = %d, wLength = %d", entityID, ctrlSel, p_request->bRequest, p_request->wLength);
  return false;
#endif
}

bool tud_audio_set_itf_close_ep_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
  (void)rhport;
  dump_control_request(p_request);
#if ARDUHAL_LOG_LEVEL >= ARDUHAL_LOG_LEVEL_DEBUG
  uint8_t const itf = tu_u16_low(tu_le16toh(p_request->wIndex)) - _itf_num;
  uint8_t const alt = tu_u16_low(tu_le16toh(p_request->wValue));
  log_d("Close EP interface %d alt %d", itf, alt);
#endif
  return true;
}

bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request) {
  (void)rhport;
  dump_control_request(p_request);
  uint8_t const itf = tu_u16_low(tu_le16toh(p_request->wIndex)) - _itf_num;
  uint8_t const alt = tu_u16_low(tu_le16toh(p_request->wValue));
  log_d("Set interface %d alt %d", itf, alt);
  arduino_usb_audio_card_event_data_t p;
  p.interface_enable.interface = _spk_channels > 0 && itf == 1 ? UAC_INTERFACE_SPK : UAC_INTERFACE_MIC;
  p.interface_enable.enable = alt != 0;
#if defined(UAC_USE_SYNCHRONOUS_MIC)
  // In microphone-only mode, the streaming interface follows the control interface.
  if (_mic_is_synchronous() && itf == 1) {
    _sync_mic_queue.setStreaming(p.interface_enable.enable);
  }
#endif
  arduino_usb_event_post(
    ARDUINO_USB_AUDIO_CARD_EVENTS, ARDUINO_USB_AUDIO_CARD_INTERFACE_ENABLE_EVENT, &p, sizeof(arduino_usb_audio_card_event_data_t), portMAX_DELAY
  );
  return true;
}

#if defined(UAC_USE_MULTIPLE_RATES)
USBAudioCard::USBAudioCard(uint32_t sample_rate, UAC_Bits_Per_Sample bps, UAC_SPK_Channels spk_channels, UAC_MIC_Channels mic_channels)
  : USBAudioCard(&sample_rate, 1, bps, spk_channels, mic_channels) {}
USBAudioCard::USBAudioCard(
  const uint32_t *sample_rates, uint8_t num_rates, UAC_Bits_Per_Sample bps, UAC_SPK_Channels spk_channels, UAC_MIC_Channels mic_channels
) {
#else
USBAudioCard::USBAudioCard(uint32_t sample_rate, UAC_Bits_Per_Sample bps, UAC_SPK_Channels spk_channels, UAC_MIC_Channels mic_channels) {
#endif  // defined(UAC_USE_MULTIPLE_RATES)
  if (_uac == NULL) {
    if (tud_inited()) {
      log_e("Construct the USB audio card before starting USB");
      return;
    }
    if ((uint8_t)spk_channels > 2) {
      log_e("Maximum of 2 speaker channels supported!");
      return;
    }
#if defined(UAC_USE_MULTIPLE_RATES)
    if (num_rates == 0 || num_rates > USBAudioCard::UAC_MAX_SAMPLE_RATES) {
      log_e("Invalid number of sample rates %u (1..%u) supported!", num_rates, USBAudioCard::UAC_MAX_SAMPLE_RATES);
      return;
    }
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
    if (num_rates > USBAudioCard::UAC2_MAX_SAMPLE_RATES) {
      log_e("UAC2 supports at most %u sample rates!", USBAudioCard::UAC2_MAX_SAMPLE_RATES);
      return;
    }
#endif
    if (sample_rates == NULL) {
      log_e("sample_rates pointer is NULL!");
      return;
    }
    for (uint8_t i = 0; i < num_rates; i++) {
      // Zero is invalid for a UAC sample frequency. Do not impose a generic non-zero minimum here:
      // the application is responsible for choosing rates supported by its I2S/codec hardware.
      if (sample_rates[i] == 0) {
        log_e("Sample rate at index %u must be greater than zero!", i);
        return;
      }
      // Each advertised rate must be distinct; duplicate UAC ranges add no capability.
      for (uint8_t j = 0; j < i; j++) {
        if (sample_rates[j] == sample_rates[i]) {
          log_e("Duplicate sample rate %" PRIu32 " at index %u!", sample_rates[i], i);
          return;
        }
      }
    }
    _uac = this;
    _num_sample_rates = num_rates;
    _max_sample_rate = 0;
    for (uint8_t i = 0; i < num_rates; i++) {
      _sample_rates[i] = sample_rates[i];
      if (_sample_rates[i] > _max_sample_rate) {
        _max_sample_rate = _sample_rates[i];
      }
    }
    _sample_rate = _sample_rates[0];
#else
    _uac = this;
    _sample_rate = sample_rate;
#endif  // defined(UAC_USE_MULTIPLE_RATES)
    _bits_per_sample = (uint8_t)bps;
    _bytes_per_sample = (_bits_per_sample <= 16) ? 2 : 4;
    _spk_channels = (uint8_t)spk_channels;
    _mic_channels = (uint8_t)mic_channels;

    uint16_t descriptor_len = 0;
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
#ifdef UAC_USE_MULTIPLE_RATES
    if (_max_sample_rate > CFG_TUD_AUDIO_MAX_SAMPLE_RATE) {
#else
    if (_sample_rate > CFG_TUD_AUDIO_MAX_SAMPLE_RATE) {
#endif
      log_e("Maximum %u sample rate supported!", CFG_TUD_AUDIO_MAX_SAMPLE_RATE);
      _uac = NULL;
      return;
    }
    if (_spk_channels == 2 && _mic_channels > 0) {
      // Stereo Headset
      descriptor_len = TUD_AUDIO20_HEADSET_STEREO_DESC_LEN;
    } else if (_spk_channels == 1 && _mic_channels > 0) {
      // Mono Headset
      descriptor_len = TUD_AUDIO20_HEADSET_MONO_DESC_LEN;
    } else if (_spk_channels == 2 && _mic_channels == 0) {
      // Stereo Speaker
      descriptor_len = TUD_AUDIO20_SPEAKER_STEREO_DESC_LEN;
    } else if (_spk_channels == 1 && _mic_channels == 0) {
      // Mono Speaker
      descriptor_len = TUD_AUDIO20_SPEAKER_MONO_DESC_LEN;
    } else if (_spk_channels == 0 && _mic_channels > 0) {
      // Microphone(s)
      descriptor_len = TUD_AUDIO20_MICROPHONE_DESC_LEN;
    }
#else
#ifdef UAC_USE_MULTIPLE_RATES
    if (_max_sample_rate > 48000) {
#else
    if (_sample_rate > 48000) {
#endif  // UAC_USE_MULTIPLE_RATES
      log_e("Maximum 48000 sample rate supported!");
      _uac = NULL;
      return;
    }
    // The SDK's P4 audio buffers are sized for HS packets. FS packets cover
    // one millisecond, so reject formats that exceed those compiled buffers.
#ifdef UAC_USE_MULTIPLE_RATES
    uint32_t max_rate = _max_sample_rate;
#else
    uint32_t max_rate = _sample_rate;
#endif
    if (TUD_AUDIO_EP_SIZE(false, max_rate, _bytes_per_sample, _spk_channels) > CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX
        || TUD_AUDIO_EP_SIZE(false, max_rate, _bytes_per_sample, _mic_channels) > CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX) {
      log_e("Audio format exceeds the SDK full-speed endpoint buffer size");
      _uac = NULL;
      return;
    }
    if (((_spk_channels + _mic_channels) * _bytes_per_sample) > 8) {
      log_e("Too many channels or too high bits per sample selected! Audio might not work!");
    }

#ifdef UAC_USE_MULTIPLE_RATES
    if (_spk_channels == 2 && _mic_channels > 0) {
      // Stereo Headset
      descriptor_len = TUD_AUDIO10_HEADSET_STEREO_DESC_LEN(_num_sample_rates);
    } else if (_spk_channels == 1 && _mic_channels > 0) {
      // Mono Headset
      descriptor_len = TUD_AUDIO10_HEADSET_MONO_DESC_LEN(_num_sample_rates);
    } else if (_spk_channels == 2 && _mic_channels == 0) {
      // Stereo Speaker
      descriptor_len = TUD_AUDIO10_SPEAKER_STEREO_DESC_LEN(_num_sample_rates);
    } else if (_spk_channels == 1 && _mic_channels == 0) {
      // Mono Speaker
      descriptor_len = TUD_AUDIO10_SPEAKER_MONO_DESC_LEN(_num_sample_rates);
    } else if (_spk_channels == 0 && _mic_channels > 0) {
      // Microphone(s)
      descriptor_len = TUD_AUDIO10_MICROPHONE_DESC_LEN(_num_sample_rates);
    }
#else
    if (_spk_channels == 2 && _mic_channels > 0) {
      // Stereo Headset
      descriptor_len = TUD_AUDIO10_HEADSET_STEREO_DESC_LEN(1);
    } else if (_spk_channels == 1 && _mic_channels > 0) {
      // Mono Headset
      descriptor_len = TUD_AUDIO10_HEADSET_MONO_DESC_LEN(1);
    } else if (_spk_channels == 2 && _mic_channels == 0) {
      // Stereo Speaker
      descriptor_len = TUD_AUDIO10_SPEAKER_STEREO_DESC_LEN(1);
    } else if (_spk_channels == 1 && _mic_channels == 0) {
      // Mono Speaker
      descriptor_len = TUD_AUDIO10_SPEAKER_MONO_DESC_LEN(1);
    } else if (_spk_channels == 0 && _mic_channels > 0) {
      // Microphone(s)
      descriptor_len = TUD_AUDIO10_MICROPHONE_DESC_LEN(1);
    }
#endif  // UAC_USE_MULTIPLE_RATES
#endif  // TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
    tinyusb_enable_interface(USB_INTERFACE_AUDIO, descriptor_len, tusb_audio_load_descriptor);
  }
}

USBAudioCard::~USBAudioCard() {
  if (_uac != this) {
    return;
  }
  end();
#if defined(UAC_USE_SYNCHRONOUS_MIC)
  if (!tud_inited()) {
    _sync_mic_samples_per_frame = 0;
    _sync_mic_queue.reset();
  }
#endif
  _uac = NULL;
}

bool USBAudioCard::enableSynchronousMic() {
#if defined(UAC_USE_SYNCHRONOUS_MIC)
  if (_uac != this) {
    log_e("No registered USB audio card for synchronous microphone mode");
    return false;
  }
  if (tud_inited()) {
    log_e("Enable synchronous microphone mode before starting USB");
    return false;
  }
  if (_spk_channels != 0 || _mic_channels != 1 || _bits_per_sample != 16) {
    log_e("Synchronous microphone mode requires a 16-bit mono microphone and no speakers");
    return false;
  }
#if defined(UAC_USE_MULTIPLE_RATES)
  if (_num_sample_rates != 1) {
    log_e("Synchronous microphone mode requires one fixed sample rate");
    return false;
  }
#endif
  constexpr uint32_t min_rate = 8000;
  constexpr uint32_t max_rate = _sync_mic_max_samples_per_frame * _usb_frames_per_second;
  if (_sample_rate < min_rate || _sample_rate > max_rate || _sample_rate % _usb_frames_per_second != 0) {
    log_e("Synchronous microphone rate %" PRIu32 " Hz must be a whole kHz from 8 to 48 kHz", _sample_rate);
    return false;
  }
  const uint16_t samples_per_frame = _sample_rate / _usb_frames_per_second;
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  if (samples_per_frame % _usb_microframes_per_frame != 0) {
    log_e("Synchronous microphone rate %" PRIu32 " Hz must be a multiple of 8 kHz for high-speed USB", _sample_rate);
    return false;
  }
#endif
  if (TUD_AUDIO_EP_SIZE(false, _sample_rate, _bytes_per_sample, _mic_channels) > CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX) {
    log_e("Synchronous microphone rate %" PRIu32 " Hz exceeds the SDK full-speed IN endpoint buffer size", _sample_rate);
    return false;
  }
  _sync_mic_samples_per_frame = samples_per_frame;
  log_d("Synchronous USB microphone configured at %" PRIu32 " Hz", _sample_rate);
  return true;
#else
  log_e("Build with -DUAC_USE_SYNCHRONOUS_MIC to enable synchronous microphone mode");
  return false;
#endif
}

void USBAudioCard::setTaskStackSize(uint32_t size) {
  if (size == 0) {
    log_e("Receive task stack size must be greater than zero");
    return;
  }
  if (_uacReceiveTaskHandle != NULL) {
    log_e("Receive task already running. Set its stack size before begin() or after end()");
    return;
  }
  _rxTaskStackSize = size;
}

bool USBAudioCard::begin() {
  if (_uac != this) {
    log_e("Cannot begin an unregistered USB audio card");
    return false;
  }
  if (_spk_channels > 0 && _spk_buf == NULL) {
    _spk_buf = (int32_t *)malloc(_uacSpkBufSize);
    if (_spk_buf == NULL) {
      log_e("Failed to allocate speaker data buffer!");
      return false;
    }
    // spawn receive task
    BaseType_t created = xTaskCreate(_uacReceiveTask, "uacReceiveTask", _rxTaskStackSize, this, 5, &_uacReceiveTaskHandle);
    if (created != pdPASS || _uacReceiveTaskHandle == NULL) {
      log_e("Failed to create receive task!");
      free(_spk_buf);
      _spk_buf = NULL;
      return false;
    }
  }
  return true;
}

void USBAudioCard::end() {
  if (_uacReceiveTaskHandle != NULL) {
    vTaskDelete(_uacReceiveTaskHandle);
    _uacReceiveTaskHandle = NULL;
  }
  if (_spk_buf != NULL) {
    free(_spk_buf);
    _spk_buf = NULL;
  }
}

UAC_SPK_Channels USBAudioCard::speakerChannels() {
  return (UAC_SPK_Channels)_spk_channels;
}
UAC_MIC_Channels USBAudioCard::micChannels() {
  return (UAC_MIC_Channels)_mic_channels;
}
UAC_Bits_Per_Sample USBAudioCard::bitsPerSample() {
  return (UAC_Bits_Per_Sample)_bits_per_sample;
}
uint8_t USBAudioCard::bytesPerSample() {
  return _bytes_per_sample;
}
uint32_t USBAudioCard::sampleRate() {
  return _sample_rate;
}

bool USBAudioCard::mute(UAC_Channel channel) {
  if (_spk_channels == 0 || channel > _spk_channels) {
    log_e("Bad speaker channel %u", channel);
    return false;
  }
  return _mute[channel];
}

bool USBAudioCard::mute(UAC_Channel channel, bool muted) {
#if CFG_TUD_AUDIO_ENABLE_INTERRUPT_EP
  if (_spk_channels == 0 || channel > _spk_channels) {
    log_e("Bad speaker channel %u", channel);
    return false;
  }

  _mute[channel] = muted;

  // 6.1 Interrupt Data Message
  const audio_interrupt_data_t data =
    {.v2 = {
       .bInfo = 0,                                        // Class-specific interrupt, originated from an interface
       .bAttribute = AUDIO20_CS_REQ_CUR,                  // Caused by current settings
       .wValue_cn_or_mcn = (uint8_t)channel,              // CH0: master volume
       .wValue_cs = AUDIO20_FU_CTRL_MUTE,                 // Volume change
       .wIndex_ep_or_int = 0,                             // From the interface itself
       .wIndex_entity_id = UAC2_ENTITY_SPK_FEATURE_UNIT,  // From feature unit
     }};

  if (tud_audio_int_write(&data)) {
    // Send MUTE Event
    arduino_usb_audio_card_event_data_t p;
    p.mute.channel = channel;
    p.mute.muted = _mute[channel];
    arduino_usb_event_post(ARDUINO_USB_AUDIO_CARD_EVENTS, ARDUINO_USB_AUDIO_CARD_MUTE_EVENT, &p, sizeof(arduino_usb_audio_card_event_data_t), portMAX_DELAY);
    return true;
  }
  return false;
#else
  return false;
#endif
}

int8_t USBAudioCard::volume(UAC_Channel channel) {
  if (_spk_channels == 0 || channel > _spk_channels) {
    log_e("Bad speaker channel %u", channel);
    return INT8_MIN;
  }
  return _volume[channel] / 256;
}

bool USBAudioCard::volume(UAC_Channel channel, int8_t volume_db) {
#if CFG_TUD_AUDIO_ENABLE_INTERRUPT_EP
  if (_spk_channels == 0 || channel > _spk_channels) {
    log_e("Bad speaker channel %u", channel);
    return false;
  }
  _volume[channel] = volume_db * 256;

  // 6.1 Interrupt Data Message
  const audio_interrupt_data_t data =
    {.v2 = {
       .bInfo = 0,                                        // Class-specific interrupt, originated from an interface
       .bAttribute = AUDIO20_CS_REQ_CUR,                  // Caused by current settings
       .wValue_cn_or_mcn = (uint8_t)channel,              // CH0: master volume
       .wValue_cs = AUDIO20_FU_CTRL_VOLUME,               // Volume change
       .wIndex_ep_or_int = 0,                             // From the interface itself
       .wIndex_entity_id = UAC2_ENTITY_SPK_FEATURE_UNIT,  // From feature unit
     }};

  if (tud_audio_int_write(&data)) {
    // Send Volume Event
    arduino_usb_audio_card_event_data_t p;
    p.volume.channel = channel;
    p.volume.db = _volume[channel] / 256;
    arduino_usb_event_post(ARDUINO_USB_AUDIO_CARD_EVENTS, ARDUINO_USB_AUDIO_CARD_VOLUME_EVENT, &p, sizeof(arduino_usb_audio_card_event_data_t), portMAX_DELAY);
    return true;
  }
  return false;
#else
  return false;
#endif
}

// Apply currently set channel volumes directly to audio data (if DAC does not support setting volume)
void USBAudioCard::applyVolume(void *data, uint16_t len) {
  if (_spk_channels == 0) {
    return;
  }
  // Convert volume from 1/256 dB to linear multiplier (Q16 fixed-point)
  // volume[0] ranges from -12800 (-50 dB) to 0 (0 dB) in 1/256 dB units
  if (_mute[0]) {
    memset(data, 0, len);
  } else if (_volume[0] != 0) {
    int32_t vol_mul = _mute[0] ? 0 : (int32_t)(powf(10.0f, _volume[0] / 256.0f / 20.0f) * 65536.0f);
    if (_bits_per_sample == 16) {
      int16_t *src = (int16_t *)data;
      int16_t *limit = (int16_t *)data + len / 2;
      while (src < limit) {
        *src = (int16_t)(((int32_t)*src * vol_mul) >> 16);
        src++;
      }
    } else {
      int32_t *src = (int32_t *)data;
      int32_t *limit = (int32_t *)data + len / 4;
      while (src < limit) {
        *src = (int32_t)(((int64_t)*src * vol_mul) >> 16);
        src++;
      }
    }
  }

  // Apply volume to secondary channels
  if (_volume[1] != 0 || _volume[2] != 0 || _mute[1] || _mute[2]) {
    int32_t vol_mul1 = _mute[1] ? 0 : (int32_t)(powf(10.0f, _volume[1] / 256.0f / 20.0f) * 65536.0f);
    int32_t vol_mul2 = _mute[2] ? 0 : (int32_t)(powf(10.0f, _volume[2] / 256.0f / 20.0f) * 65536.0f);
    if (_bits_per_sample == 16) {
      int16_t *src = (int16_t *)data;
      int16_t *limit = (int16_t *)data + len / 2;
      while (src < limit) {
        *src = (int16_t)(((int32_t)*src * vol_mul1) >> 16);
        src++;
        if (_spk_channels == 2) {
          *src = (int16_t)(((int32_t)*src * vol_mul2) >> 16);
          src++;
        }
      }
    } else {
      int32_t *src = (int32_t *)data;
      int32_t *limit = (int32_t *)data + len / 4;
      while (src < limit) {
        *src = (int32_t)(((int64_t)*src * vol_mul1) >> 16);
        src++;
        if (_spk_channels == 2) {
          *src = (int32_t)(((int64_t)*src * vol_mul2) >> 16);
          src++;
        }
      }
    }
  }
}

void USBAudioCard::onData(arduino_usb_audio_card_data_handler_t callback) {
  _cb = callback;
}

uint16_t USBAudioCard::write(const void *data, uint16_t len) {
  if (_uac == this) {
#if defined(UAC_USE_SYNCHRONOUS_MIC)
    if (_mic_is_synchronous()) {
      return tud_mounted() ? _sync_mic_queue.write(data, len) : 0;
    }
#endif
    return tud_audio_write(data, len);
  }
  return 0;
}

void USBAudioCard::onEvent(esp_event_handler_t callback) {
  onEvent(ARDUINO_USB_AUDIO_CARD_ANY_EVENT, callback);
}

void USBAudioCard::onEvent(arduino_usb_audio_card_event_t event, esp_event_handler_t callback) {
  arduino_usb_event_handler_register_with(ARDUINO_USB_AUDIO_CARD_EVENTS, event, callback, this);
}

#endif /* CONFIG_TINYUSB_AUDIO_ENABLED */
#endif /* SOC_USB_OTG_SUPPORTED */
