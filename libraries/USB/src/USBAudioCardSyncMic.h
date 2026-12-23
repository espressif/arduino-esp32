// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "freertos/FreeRTOS.h"
#include <cstdint>

// PCM queue shared by one producer task and the USB completion callback.
class USBAudioCardSyncMicQueue {
public:
  void setStreaming(bool streaming);
  void setSuspended(bool suspended);
  void reset();
  uint16_t write(const void *data, uint16_t len);

  // Only the USB consumer calls this. The caller supplies a zeroed packet.
  void readPacket(int16_t *packet, uint16_t samples, uint8_t intervals_per_ms);

private:
  // Let validation interleave a stream transition between copying and publishing PCM.
  friend struct USBAudioCardSyncMicQueueTestAccess;

  struct PendingWrite {
    uint32_t session;
    uint32_t write_pos;
    uint32_t samples;
  };

  PendingWrite _copy_for_write(const void *data, uint16_t len);
  uint16_t _publish_write(const PendingWrite &pending);
  void _reset_session(bool streaming);
  int16_t _sample_at(uint32_t pos) const;
  uint32_t _copy_packet(int16_t *packet, uint16_t samples, uint32_t read_pos, int8_t correction) const;

  static constexpr uint32_t _queue_size = 1024;
  static constexpr uint32_t _queue_mask = _queue_size - 1;
  static constexpr uint32_t _low_water = _queue_size / 8;
  static constexpr uint32_t _start_water = _queue_size / 2;
  static constexpr uint32_t _high_water = 3 * _queue_size / 4;
  static constexpr uint16_t _priming_timeout_ms = 25;
  static constexpr uint16_t _correction_period_ms = 10;

  static portMUX_TYPE _lock;
  int16_t _pcm[_queue_size]{};
  uint32_t _write_pos = 0;
  uint32_t _read_pos = 0;
  uint32_t _session = 0;
  uint16_t _priming_intervals = 0;
  uint16_t _correction_cooldown = 0;
  bool _playing = false;
  bool _suspended = false;
};
