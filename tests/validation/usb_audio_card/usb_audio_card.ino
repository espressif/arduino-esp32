// SPDX-License-Identifier: Apache-2.0

#include <Arduino.h>
#include <USB.h>
#include <USBAudioCard.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <esp32-hal-tinyusb.h>
#include <USBAudioCardDescriptors.h>
#include <USBAudioCardSyncMic.h>
#include <freertos/freertos_debug.h>
#include <unity.h>
#include <algorithm>

// Build descriptors without starting the USB device stack.
extern uint16_t tusb_audio_load_descriptor(uint8_t *dst, uint8_t *itf);
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
extern "C" void arduino_usb_audio_set_descriptor_speed(uint8_t *config, uint16_t length, tusb_speed_t speed);
#endif

struct USBAudioCardSyncMicQueueTestAccess {
  template<typename Transition>
  static void check_interrupted_write(USBAudioCardSyncMicQueue &queue, const void *data, uint16_t len, Transition transition) {
    const auto pending = queue._copy_for_write(data, len);
    TEST_ASSERT_EQUAL_UINT32(len / sizeof(int16_t), pending.samples);
    transition();
    int16_t packet[3]{};
    queue.readPacket(packet, 3, 8);
    TEST_ASSERT_EQUAL_UINT16(0, queue._publish_write(pending));
  }
};

// Simulate USB service intervals without a USB host or audio fixture.
static USBAudioCardSyncMicQueue queue;
static int16_t pcm[1024];
static constexpr int16_t sample_value = 1234;

static void reset_queue() {
  queue.reset();
  int16_t packet = 0;
  queue.readPacket(&packet, 1, 1);
}

void setUp() {
  reset_queue();
}

void tearDown() {}

static void test_factory_mac_serial_formats() {
  uint8_t mac[6]{};
  // Read the six factory bytes directly because the default MAC API adds an EUI-64 extension on 802.15.4 targets.
  TEST_ASSERT_EQUAL(ESP_OK, esp_efuse_read_field_blob(ESP_EFUSE_MAC_FACTORY, mac, sizeof(mac) * 8));
  char expected[18], actual[18];
  snprintf(expected, sizeof(expected), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  tinyusb_format_mac_serial(actual, true);
  TEST_ASSERT_EQUAL_STRING(expected, actual);
  snprintf(expected, sizeof(expected), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  tinyusb_format_mac_serial(actual, false);
  TEST_ASSERT_EQUAL_STRING(expected, actual);
}

static void test_sync_mic_configuration() {
  for (uint32_t rate : {7000, 24001, 56000}) {
    USBAudioCard invalid(rate, UAC_BPS_16, UAC_SPK_NONE, UAC_MIC_MONO);
    TEST_ASSERT_FALSE(invalid.enableSynchronousMic());
  }
  {
    USBAudioCard invalid(24000, UAC_BPS_24, UAC_SPK_NONE, UAC_MIC_MONO);
    TEST_ASSERT_FALSE(invalid.enableSynchronousMic());
  }
  {
    USBAudioCard invalid(24000, UAC_BPS_16, UAC_SPK_NONE, UAC_MIC_STEREO);
    TEST_ASSERT_FALSE(invalid.enableSynchronousMic());
  }
  USBAudioCard mic(24000, UAC_BPS_16, UAC_SPK_NONE, UAC_MIC_MONO);
  {
    USBAudioCard unregistered(24000, UAC_BPS_16, UAC_SPK_NONE, UAC_MIC_MONO);
    TEST_ASSERT_FALSE(unregistered.enableSynchronousMic());
  }
  TEST_ASSERT_TRUE(mic.enableSynchronousMic());
  TEST_ASSERT_TRUE(mic.begin());
  TEST_ASSERT_NULL(xTaskGetHandle("uacReceiveTask"));  // Microphone-only needs no receive task.
  // No host has configured or opened the microphone.
  TEST_ASSERT_EQUAL_UINT16(0, mic.write(pcm, sizeof(pcm)));
}

static void check_mic_descriptor(const uint8_t *descriptor, size_t length, bool synchronous, uint16_t max_packet, uint32_t rate) {
  uint8_t streaming_alt = 0;
  unsigned endpoints = 0;
  unsigned formats = 0;
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  unsigned clocks = 0;
  (void)rate;  // UAC2 exposes the rate through clock requests.
#endif
  for (size_t i = 0; i < length; i += descriptor[i]) {
    const uint8_t *desc = descriptor + i;
    TEST_ASSERT_GREATER_OR_EQUAL(2, desc[0]);
    TEST_ASSERT_LESS_OR_EQUAL(length - i, desc[0]);
    if (desc[1] == TUSB_DESC_INTERFACE && desc[0] == 9) {
      streaming_alt = desc[6] == AUDIO_SUBCLASS_STREAMING ? desc[3] : 0;
    } else if (desc[1] == TUSB_DESC_ENDPOINT && desc[0] >= 7 && (desc[3] & 3) == TUSB_XFER_ISOCHRONOUS) {
      ++endpoints;
      TEST_ASSERT_EQUAL_UINT8(1, streaming_alt);
      TEST_ASSERT_BITS_HIGH(TUSB_DIR_IN_MASK, desc[2]);
      TEST_ASSERT_NOT_EQUAL(0, desc[2] & 0x0F);
      const uint8_t sync_type = synchronous ? TUSB_ISO_EP_ATT_SYNCHRONOUS : TUSB_ISO_EP_ATT_ASYNCHRONOUS;
      TEST_ASSERT_EQUAL_HEX8(TUSB_XFER_ISOCHRONOUS | sync_type, desc[3]);
      TEST_ASSERT_EQUAL_UINT16(max_packet, desc[4] | (desc[5] << 8));
      TEST_ASSERT_EQUAL_UINT8(1, desc[6]);
    } else if (desc[1] == TUSB_DESC_CS_INTERFACE && desc[0] >= 3) {
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
      if (desc[2] == AUDIO20_CS_AC_INTERFACE_CLOCK_SOURCE && desc[0] == 8) {
        ++clocks;
        TEST_ASSERT_EQUAL_HEX8(synchronous ? 0x05 : 0x03, desc[4]);  // SOF-synced fixed vs programmable.
        TEST_ASSERT_EQUAL_HEX8(synchronous ? 0x05 : 0x07, desc[5]);  // Read-only vs writable frequency.
      } else if (streaming_alt && desc[2] == AUDIO20_CS_AS_INTERFACE_FORMAT_TYPE && desc[0] == 6) {
        ++formats;
        TEST_ASSERT_EQUAL_UINT8(2, desc[4]);  // Subslot bytes.
        TEST_ASSERT_EQUAL_UINT8(16, desc[5]);
      }
#else
      if (streaming_alt && desc[2] == AUDIO10_CS_AS_INTERFACE_FORMAT_TYPE && desc[0] == 11) {
        ++formats;
        TEST_ASSERT_EQUAL_UINT8(1, desc[4]);  // Mono.
        TEST_ASSERT_EQUAL_UINT8(2, desc[5]);
        TEST_ASSERT_EQUAL_UINT8(16, desc[6]);
        TEST_ASSERT_EQUAL_UINT8(1, desc[7]);  // One discrete frequency.
        TEST_ASSERT_EQUAL_UINT32(rate, desc[8] | (desc[9] << 8) | (desc[10] << 16));
      }
#endif
    }
  }
  TEST_ASSERT_EQUAL(1, endpoints);
  TEST_ASSERT_EQUAL(1, formats);
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  TEST_ASSERT_EQUAL(1, clocks);
#endif
}

static void test_legacy_mic_descriptor() {
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  const uint8_t descriptor[] = {TUD_AUDIO20_MICROPHONE_DESCRIPTOR(0, 0, 0x81, 0x82, 24000, 1, 2, 16)};
  TEST_ASSERT_EQUAL_UINT16(TUD_AUDIO20_MICROPHONE_DESC_LEN, sizeof(descriptor));
  check_mic_descriptor(descriptor, sizeof(descriptor), false, 8, 24000);
#else
  const uint8_t descriptor[] = {TUD_AUDIO10_MICROPHONE_DESCRIPTOR(0, 0, 0x81, 24000, 1, 2, 16, 24000)};
  TEST_ASSERT_EQUAL_UINT16(TUD_AUDIO10_MICROPHONE_DESC_LEN(1), sizeof(descriptor));
  check_mic_descriptor(descriptor, sizeof(descriptor), false, 50, 24000);
#endif
}

static void test_replacement_mic_defaults_to_async() {
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  uint8_t descriptor[TUD_AUDIO20_MICROPHONE_DESC_LEN]{};
  const uint16_t async_max_packet = TUD_AUDIO_EP_SIZE(true, CFG_TUD_AUDIO_MAX_SAMPLE_RATE, 2, 1);
#else
  uint8_t descriptor[TUD_AUDIO10_MICROPHONE_DESC_LEN(1)]{};
  const uint16_t async_max_packet = 98;
#endif
  uint8_t interface_number = 0;
  {
    USBAudioCard mic(24000, UAC_BPS_16, UAC_SPK_NONE, UAC_MIC_MONO);
    TEST_ASSERT_TRUE(mic.enableSynchronousMic());
    TEST_ASSERT_EQUAL_UINT16(sizeof(descriptor), tusb_audio_load_descriptor(descriptor, &interface_number));
    TEST_ASSERT_EQUAL_UINT8(2, interface_number);
    check_mic_descriptor(descriptor, sizeof(descriptor), true, 50, 24000);
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
    arduino_usb_audio_set_descriptor_speed(descriptor, sizeof(descriptor), TUSB_SPEED_HIGH);
    check_mic_descriptor(descriptor, sizeof(descriptor), true, 8, 24000);
    arduino_usb_audio_set_descriptor_speed(descriptor, sizeof(descriptor), TUSB_SPEED_FULL);
    check_mic_descriptor(descriptor, sizeof(descriptor), true, 50, 24000);
#endif
  }
  USBAudioCard mic(48000, UAC_BPS_16, UAC_SPK_NONE, UAC_MIC_MONO);
  TEST_ASSERT_EQUAL_UINT32(48000, mic.sampleRate());
  TEST_ASSERT_EQUAL(UAC_MIC_MONO, mic.micChannels());
  TEST_ASSERT_EQUAL_UINT16(sizeof(descriptor), tusb_audio_load_descriptor(descriptor, &interface_number));
  TEST_ASSERT_EQUAL_UINT8(4, interface_number);
#if TUD_OPT_HIGH_SPEED && ARDUINO_USB_PORT == 0
  arduino_usb_audio_set_descriptor_speed(descriptor, sizeof(descriptor), TUSB_SPEED_FULL);
#endif
  check_mic_descriptor(descriptor, sizeof(descriptor), false, async_max_packet, 48000);
}

static void check_receive_stack(TaskHandle_t task, uint32_t expected_bytes) {
  TEST_ASSERT_NOT_NULL(task);
  TaskSnapshot_t snapshot{};
  vTaskSuspendAll();
  const BaseType_t got_snapshot = vTaskGetSnapshot(task, &snapshot);
  const auto *stack_start = xTaskGetStackStart(task);
  xTaskResumeAll();
  TEST_ASSERT_EQUAL(pdTRUE, got_snapshot);
  // FreeRTOS can round the recorded high address down for stack alignment.
  const auto bytes = (snapshot.pxEndOfStack - stack_start + 1) * sizeof(StackType_t);
  TEST_ASSERT_UINT32_WITHIN(portBYTE_ALIGNMENT, expected_bytes, bytes);
}

static void test_speaker_lifecycle_and_stack_size() {
  USBAudioCard speaker(48000, UAC_BPS_16, UAC_SPK_STEREO, UAC_MIC_NONE);
  TEST_ASSERT_FALSE(speaker.enableSynchronousMic());
  TEST_ASSERT_EQUAL_UINT32(48000, speaker.sampleRate());
  TEST_ASSERT_EQUAL(UAC_SPK_STEREO, speaker.speakerChannels());
  TEST_ASSERT_EQUAL(UAC_MIC_NONE, speaker.micChannels());
  TEST_ASSERT_EQUAL(UAC_BPS_16, speaker.bitsPerSample());
  TEST_ASSERT_EQUAL_UINT8(2, speaker.bytesPerSample());

  TEST_ASSERT_TRUE(speaker.begin());
  TaskHandle_t task = xTaskGetHandle("uacReceiveTask");
  check_receive_stack(task, 8192);
  speaker.setTaskStackSize(3072);  // Cannot change a running task or its next default.
  TEST_ASSERT_TRUE(speaker.begin());
  TEST_ASSERT_EQUAL_PTR(task, xTaskGetHandle("uacReceiveTask"));
  speaker.end();
  // On multicore targets the idle task may still need to reap the deleted task.
  const uint32_t stopped_at = millis();
  while (xTaskGetHandle("uacReceiveTask") != nullptr && millis() - stopped_at < 100) {
    delay(1);
  }
  TEST_ASSERT_NULL(xTaskGetHandle("uacReceiveTask"));

  TEST_ASSERT_TRUE(speaker.begin());
  check_receive_stack(xTaskGetHandle("uacReceiveTask"), 8192);
  speaker.end();
  speaker.end();

  speaker.setTaskStackSize(4096);
  speaker.setTaskStackSize(0);
  TEST_ASSERT_TRUE(speaker.begin());
  check_receive_stack(xTaskGetHandle("uacReceiveTask"), 4096);
  speaker.end();
}

static void test_speaker_volume_and_mute() {
  USBAudioCard speaker(48000, UAC_BPS_16, UAC_SPK_STEREO, UAC_MIC_NONE);
  int16_t samples[] = {2000, -2000};
  TEST_ASSERT_FALSE(speaker.mute(UAC_CHAN_MASTER));
  TEST_ASSERT_EQUAL_INT8(0, speaker.volume(UAC_CHAN_MASTER));
  speaker.applyVolume(samples, sizeof(samples));
  TEST_ASSERT_EQUAL_INT16(2000, samples[0]);
  TEST_ASSERT_EQUAL_INT16(-2000, samples[1]);
#if CFG_TUD_AUDIO_ENABLE_INTERRUPT_EP
  // The setters update local state even when there is no host to notify.
  speaker.volume(UAC_CHAN_LEFT, -6);
  speaker.mute(UAC_CHAN_RIGHT, true);
  TEST_ASSERT_EQUAL_INT8(-6, speaker.volume(UAC_CHAN_LEFT));
  TEST_ASSERT_TRUE(speaker.mute(UAC_CHAN_RIGHT));
  speaker.applyVolume(samples, sizeof(samples));
  TEST_ASSERT_INT16_WITHIN(1, 1002, samples[0]);
  TEST_ASSERT_EQUAL_INT16(0, samples[1]);
  speaker.mute(UAC_CHAN_MASTER, true);
  speaker.applyVolume(samples, sizeof(samples));
  TEST_ASSERT_EACH_EQUAL_INT16(0, samples, 2);
  speaker.mute(UAC_CHAN_MASTER, false);
  speaker.mute(UAC_CHAN_RIGHT, false);
  speaker.volume(UAC_CHAN_LEFT, 0);
#endif
}

static void test_queue_is_silent_until_primed() {
  int16_t packet[3]{};
  TEST_ASSERT_EQUAL_UINT16(0, queue.write(pcm, sizeof(pcm)));
  queue.setStreaming(true);
  TEST_ASSERT_EQUAL_UINT16(0, queue.write(nullptr, sizeof(pcm)));
  TEST_ASSERT_EQUAL_UINT16(0, queue.write(pcm, 1));
  pcm[0] = sample_value;
  TEST_ASSERT_EQUAL_UINT16(sizeof(int16_t), queue.write(pcm, 3));
  queue.readPacket(packet, 3, 8);
  TEST_ASSERT_EACH_EQUAL_INT16(0, packet, 3);
}

static void test_short_burst_drains_after_bounded_priming() {
  constexpr uint16_t burst_samples = 241;  // 10 ms at 24 kHz, plus a partial packet.
  constexpr int16_t last_sample = -sample_value;
  std::fill_n(pcm, burst_samples, sample_value);
  pcm[burst_samples - 1] = last_sample;

  for (uint8_t intervals_per_ms : {1, 8}) {
    queue.setStreaming(true);
    const uint16_t packet_samples = 24 / intervals_per_ms;
    // Repeat without changing the stream to cover both startup and recovery.
    for (unsigned burst = 0; burst < 2; ++burst) {
      TEST_ASSERT_EQUAL_UINT16(burst_samples * sizeof(*pcm), queue.write(pcm, burst_samples * sizeof(*pcm)));
      bool started = false;
      bool drained = false;
      for (uint16_t i = 0; i < 50 * intervals_per_ms; ++i) {
        int16_t packet[24]{};
        queue.readPacket(packet, packet_samples, intervals_per_ms);
        for (uint16_t j = 0; j < packet_samples; ++j) {
          if (drained) {
            TEST_ASSERT_EQUAL_INT16(0, packet[j]);
          } else if (packet[j] == last_sample) {
            drained = true;
          } else if (packet[j] == sample_value) {
            started = true;
          }
        }
        if (i == 30 * intervals_per_ms - 1) {
          TEST_ASSERT_TRUE_MESSAGE(started, "Short burst did not start within 30 ms");
        }
      }
      TEST_ASSERT_TRUE_MESSAGE(drained, "Last PCM sample did not reach the USB packet");
    }
  }
}

static void test_reopen_keeps_first_new_pcm() {
  queue.setStreaming(true);
  std::fill_n(pcm, sizeof(pcm) / sizeof(*pcm), -sample_value);
  TEST_ASSERT_EQUAL_UINT16(sizeof(pcm), queue.write(pcm, sizeof(pcm)));
  TEST_ASSERT_EQUAL_UINT16(0, queue.write(pcm, sizeof(*pcm)));
  queue.setStreaming(false);
  TEST_ASSERT_EQUAL_UINT16(0, queue.write(pcm, sizeof(*pcm)));
  queue.setStreaming(true);
  // The new stream has room immediately, before the first completion callback.
  constexpr uint16_t samples = 600;
  std::fill_n(pcm, samples, sample_value);
  TEST_ASSERT_EQUAL_UINT16(samples * sizeof(int16_t), queue.write(pcm, samples * sizeof(int16_t)));
  int16_t packet[3]{};
  queue.readPacket(packet, 3, 8);
  TEST_ASSERT_EACH_EQUAL_INT16(sample_value, packet, 3);
}

static void test_reopen_discards_in_flight_write() {
  queue.setStreaming(true);
  constexpr uint16_t samples = 600;
  constexpr uint16_t bytes = samples * sizeof(int16_t);
  std::fill_n(pcm, samples, -sample_value);
  USBAudioCardSyncMicQueueTestAccess::check_interrupted_write(queue, pcm, bytes, [] {
    queue.setStreaming(false);
    queue.setStreaming(true);
  });
  int16_t packet[3]{};
  queue.readPacket(packet, 3, 8);
  TEST_ASSERT_EACH_EQUAL_INT16(0, packet, 3);
  std::fill_n(pcm, samples, sample_value);
  TEST_ASSERT_EQUAL_UINT16(bytes, queue.write(pcm, bytes));
  queue.readPacket(packet, 3, 8);
  TEST_ASSERT_EACH_EQUAL_INT16(sample_value, packet, 3);
}

static void test_suspend_discards_pcm_and_preserves_open_interface() {
  constexpr uint16_t samples = 600;
  constexpr uint16_t bytes = samples * sizeof(int16_t);
  int16_t packet[24]{};
  queue.setStreaming(true);
  std::fill_n(pcm, samples, -sample_value);
  TEST_ASSERT_EQUAL_UINT16(bytes, queue.write(pcm, bytes));
  queue.readPacket(packet, 24, 1);
  TEST_ASSERT_EACH_EQUAL_INT16(-sample_value, packet, 24);

  USBAudioCardSyncMicQueueTestAccess::check_interrupted_write(queue, pcm, sizeof(packet), [&] {
    queue.setSuspended(true);
    TEST_ASSERT_EQUAL_UINT16(0, queue.write(pcm, bytes));
    queue.setSuspended(false);
  });
  std::fill_n(pcm, samples, sample_value);
  TEST_ASSERT_EQUAL_UINT16(sizeof(packet), queue.write(pcm, sizeof(packet)));
  std::fill_n(packet, 24, 0);
  queue.readPacket(packet, 24, 1);
  TEST_ASSERT_EACH_EQUAL_INT16(0, packet, 24);  // Re-prime even though the interface stayed open.
  TEST_ASSERT_EQUAL_UINT16(bytes, queue.write(pcm, bytes));
  queue.readPacket(packet, 24, 1);
  TEST_ASSERT_EACH_EQUAL_INT16(sample_value, packet, 24);

  queue.setSuspended(true);
  queue.reset();
  queue.setSuspended(false);
  TEST_ASSERT_EQUAL_UINT16(0, queue.write(pcm, bytes));  // Resume must not reopen a reset interface.
  queue.setStreaming(true);
  TEST_ASSERT_EQUAL_UINT16(bytes, queue.write(pcm, bytes));
}

static void test_nominal_pcm_order_through_ring_wrap() {
  constexpr uint16_t packet_samples = 24;
  constexpr uint16_t lead_samples = 24 * 24;
  queue.setStreaming(true);
  for (uint16_t i = 0; i < lead_samples; ++i) {
    pcm[i] = i + 1;
  }
  TEST_ASSERT_EQUAL_UINT16(lead_samples * sizeof(int16_t), queue.write(pcm, lead_samples * sizeof(int16_t)));
  for (uint16_t base = 0; base < 3 * 1024; base += packet_samples) {
    int16_t packet[packet_samples]{};
    queue.readPacket(packet, packet_samples, 1);
    for (uint16_t i = 0; i < packet_samples; ++i) {
      TEST_ASSERT_EQUAL_INT16(base + i + 1, packet[i]);
      pcm[i] = base + lead_samples + i + 1;
    }
    TEST_ASSERT_EQUAL_UINT16(sizeof(packet), queue.write(pcm, sizeof(packet)));
  }
}

static void test_8khz_high_speed_drains_to_silence() {
  queue.setStreaming(true);
  constexpr uint16_t samples = 600;
  std::fill_n(pcm, samples, sample_value);
  TEST_ASSERT_EQUAL_UINT16(samples * sizeof(int16_t), queue.write(pcm, samples * sizeof(int16_t)));
  int16_t packet = 0;
  queue.readPacket(&packet, 1, 8);
  TEST_ASSERT_EQUAL_INT16(sample_value, packet);
  // One sample per microframe. A stopped producer must eventually drain.
  for (uint16_t i = 0; i < 2 * samples; ++i) {
    packet = 0;
    queue.readPacket(&packet, 1, 8);
  }
  TEST_ASSERT_EQUAL_INT16(0, packet);
}

static void test_drift_correction_spacing() {
  for (uint8_t intervals_per_ms : {1, 8}) {
    const uint16_t correction_interval = 10 * intervals_per_ms;
    for (uint16_t samples_per_ms : {8, 24}) {
      reset_queue();
      queue.setStreaming(true);
      for (size_t i = 0; i < sizeof(pcm) / sizeof(pcm[0]); ++i) {
        pcm[i] = 2 * i + 1;
      }
      TEST_ASSERT_EQUAL_UINT16(sizeof(pcm), queue.write(pcm, sizeof(pcm)));
      TEST_ASSERT_EQUAL_UINT16(0, queue.write(pcm, sizeof(int16_t)));
      const uint16_t packet_samples = samples_per_ms / intervals_per_ms;
      const uint16_t middle = packet_samples / 2;
      size_t read_pos = 0;
      for (uint16_t i = 0; i <= correction_interval; ++i) {
        int16_t packet[24]{};
        queue.readPacket(packet, packet_samples, intervals_per_ms);
        for (uint16_t j = 0; j < packet_samples; ++j) {
          int16_t expected = pcm[read_pos++];
          if ((i == 0 || i == correction_interval) && j == middle) {
            expected = (expected + pcm[read_pos++]) / 2;
          }
          TEST_ASSERT_EQUAL_INT16(expected, packet[j]);
        }
      }
    }
  }
}

static void test_low_water_correction_spacing() {
  // 8 kHz leaves enough samples below low water to observe two corrections.
  constexpr uint16_t samples = 600;
  for (uint16_t i = 0; i < samples; ++i) {
    pcm[i] = 2 * i + 1;
  }
  for (uint8_t intervals_per_ms : {1, 8}) {
    reset_queue();
    queue.setStreaming(true);
    TEST_ASSERT_EQUAL_UINT16(samples * sizeof(int16_t), queue.write(pcm, samples * sizeof(int16_t)));
    const uint16_t packet_samples = 8 / intervals_per_ms;
    const uint16_t first_correction = (samples - 128) / packet_samples + 1;
    const uint16_t second_correction = first_correction + 10 * intervals_per_ms;
    size_t read_pos = 0;
    for (uint16_t i = 0; i <= second_correction; ++i) {
      int16_t packet[8]{};
      queue.readPacket(packet, packet_samples, intervals_per_ms);
      for (uint16_t j = 0; j < packet_samples; ++j) {
        const bool stretch = (i == first_correction || i == second_correction) && j == packet_samples / 2;
        const int16_t expected = stretch && j != 0 ? (pcm[read_pos - 1] + pcm[read_pos]) / 2 : pcm[read_pos];
        TEST_ASSERT_EQUAL_INT16(expected, packet[j]);
        if (!stretch) {
          ++read_pos;
        }
      }
    }
  }
}

static void test_24khz_stream_tolerates_clock_drift() {
  constexpr uint16_t burst_samples = 240;  // 10 ms of PCM at 24 kHz.
  constexpr uint16_t burst_bytes = burst_samples * sizeof(int16_t);
  std::fill_n(pcm, burst_samples, sample_value);
  for (uint8_t intervals_per_ms : {1, 8}) {
    for (uint32_t clock_ratio : {999, 1001}) {
      reset_queue();
      queue.setStreaming(true);
      uint32_t bursts = 0;
      uint32_t next_burst = 0;
      for (uint32_t i = 0; i < 60000U * intervals_per_ms; ++i) {
        if (i == next_burst) {
          TEST_ASSERT_EQUAL_UINT16_MESSAGE(burst_bytes, queue.write(pcm, burst_bytes), "PCM queue overflow");
          next_burst = (++bursts * 10000 * intervals_per_ms) / clock_ratio;
        }
        int16_t packet[24]{};
        const uint16_t packet_samples = 24 / intervals_per_ms;
        queue.readPacket(packet, packet_samples, intervals_per_ms);
        if (i >= 100U * intervals_per_ms) {
          const bool has_pcm = std::all_of(packet, packet + packet_samples, [](int16_t sample) {
            return sample == sample_value;
          });
          TEST_ASSERT_TRUE_MESSAGE(has_pcm, "PCM queue underflow after priming");
        }
        if (i % 1024 == 0) {
          delay(1);
        }
      }
    }
  }
}

static void test_replacement_mic_rejected_after_usb_starts() {
  {
    USBAudioCard mic(24000, UAC_BPS_16, UAC_SPK_NONE, UAC_MIC_MONO);
    TEST_ASSERT_TRUE(mic.enableSynchronousMic());
    TEST_ASSERT_TRUE(mic.begin());
    TEST_ASSERT_TRUE(USB.begin());
  }

  USBAudioCard replacement(48000, UAC_BPS_16, UAC_SPK_NONE, UAC_MIC_MONO);
  TEST_ASSERT_FALSE(replacement.begin());
  TEST_ASSERT_EQUAL_UINT32(24000, replacement.sampleRate());
}

void setup() {
  Serial0.begin(115200);
  UNITY_BEGIN();
  RUN_TEST(test_factory_mac_serial_formats);
  RUN_TEST(test_sync_mic_configuration);
  RUN_TEST(test_legacy_mic_descriptor);
  RUN_TEST(test_replacement_mic_defaults_to_async);
  RUN_TEST(test_speaker_lifecycle_and_stack_size);
  RUN_TEST(test_speaker_volume_and_mute);
  RUN_TEST(test_queue_is_silent_until_primed);
  RUN_TEST(test_short_burst_drains_after_bounded_priming);
  RUN_TEST(test_reopen_keeps_first_new_pcm);
  RUN_TEST(test_reopen_discards_in_flight_write);
  RUN_TEST(test_suspend_discards_pcm_and_preserves_open_interface);
  RUN_TEST(test_nominal_pcm_order_through_ring_wrap);
  RUN_TEST(test_8khz_high_speed_drains_to_silence);
  RUN_TEST(test_drift_correction_spacing);
  RUN_TEST(test_low_water_correction_spacing);
  RUN_TEST(test_24khz_stream_tolerates_clock_drift);
  // Starting USB locks the configuration for the rest of the run.
  RUN_TEST(test_replacement_mic_rejected_after_usb_starts);
  UNITY_END();
}

void loop() {}
