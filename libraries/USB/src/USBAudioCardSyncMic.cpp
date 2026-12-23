// SPDX-License-Identifier: Apache-2.0

#if defined(UAC_USE_SYNCHRONOUS_MIC)

#include "USBAudioCardSyncMic.h"
#include "freertos/task.h"
#include <algorithm>
#include <cstring>

// Serialize stream changes with publication and the short USB packet copy.
// The producer's potentially much larger PCM copy stays outside the lock.
// Keep the initialized lock separate so the zeroed PCM buffer can live in BSS.
portMUX_TYPE USBAudioCardSyncMicQueue::_lock = portMUX_INITIALIZER_UNLOCKED;

void USBAudioCardSyncMicQueue::setStreaming(bool streaming) {
  portENTER_CRITICAL_SAFE(&_lock);
  _reset_session(streaming);
  portEXIT_CRITICAL_SAFE(&_lock);
}

void USBAudioCardSyncMicQueue::setSuspended(bool suspended) {
  portENTER_CRITICAL_SAFE(&_lock);
  if (_suspended != suspended) {
    _suspended = suspended;
    _reset_session(_session & 1);
  }
  portEXIT_CRITICAL_SAFE(&_lock);
}

void USBAudioCardSyncMicQueue::reset() {
  portENTER_CRITICAL_SAFE(&_lock);
  _suspended = false;
  _reset_session(false);
  portEXIT_CRITICAL_SAFE(&_lock);
}

void USBAudioCardSyncMicQueue::_reset_session(bool streaming) {
  _read_pos = _write_pos;
  _playing = false;
  _priming_intervals = 0;
  _correction_cooldown = 0;
  // Bit 0 records the open alternate setting, independently of suspend.
  _session = ((_session + 2) & ~uint32_t(1)) | streaming;
}

uint16_t USBAudioCardSyncMicQueue::write(const void *data, uint16_t len) {
  return _publish_write(_copy_for_write(data, len));
}

USBAudioCardSyncMicQueue::PendingWrite USBAudioCardSyncMicQueue::_copy_for_write(const void *data, uint16_t len) {
  if (data == nullptr || len < sizeof(int16_t)) {
    return {};
  }

  portENTER_CRITICAL(&_lock);
  if (_suspended || !(_session & 1)) {
    portEXIT_CRITICAL(&_lock);
    return {};
  }
  const uint32_t session = _session;
  const uint32_t write_pos = _write_pos;
  const uint32_t read_pos = _read_pos;
  portEXIT_CRITICAL(&_lock);

  const uint32_t used = write_pos - read_pos;
  const uint32_t samples = std::min<uint32_t>(len / sizeof(int16_t), _queue_size - used);
  const uint32_t offset = write_pos & _queue_mask;
  const uint32_t first = std::min(samples, _queue_size - offset);
  const auto *pcm = static_cast<const uint8_t *>(data);
  memcpy(_pcm + offset, pcm, first * sizeof(int16_t));
  if (samples > first) {
    memcpy(_pcm, pcm + first * sizeof(int16_t), (samples - first) * sizeof(int16_t));
  }
  return {session, write_pos, samples};
}

uint16_t USBAudioCardSyncMicQueue::_publish_write(const PendingWrite &pending) {
  if (pending.samples == 0) {
    return 0;
  }
  portENTER_CRITICAL(&_lock);
  const bool same_stream = _session == pending.session;
  if (same_stream) {
    _write_pos = pending.write_pos + pending.samples;
  }
  portEXIT_CRITICAL(&_lock);
  return same_stream ? pending.samples * sizeof(int16_t) : 0;
}

void USBAudioCardSyncMicQueue::readPacket(int16_t *packet, uint16_t samples, uint8_t intervals_per_ms) {
  portENTER_CRITICAL_SAFE(&_lock);
  const uint32_t available = _write_pos - _read_pos;
  if (_correction_cooldown != 0) {
    --_correction_cooldown;
  }
  if (_suspended || !(_session & 1) || available == 0) {
    _playing = false;
    _priming_intervals = 0;
  } else if (_playing || available >= _start_water || ++_priming_intervals >= _priming_timeout_ms * intervals_per_ms) {
    // Prime for steady input, but release a short burst even if no more PCM arrives.
    _priming_intervals = 0;
    const uint16_t copy_samples = std::min<uint32_t>(available, samples);
    _playing = copy_samples == samples;
    int8_t correction = 0;
    if (_playing && _correction_cooldown == 0) {
      if (available > _high_water && available > samples) {
        correction = 1;
      } else if (available < _low_water) {
        correction = -1;
      }
      if (correction != 0) {
        _correction_cooldown = _correction_period_ms * intervals_per_ms;
      }
    }
    // The caller supplies silence for any part of the packet we don't fill.
    _read_pos = _copy_packet(packet, copy_samples, _read_pos, correction);
  }
  portEXIT_CRITICAL_SAFE(&_lock);
}

int16_t USBAudioCardSyncMicQueue::_sample_at(uint32_t pos) const {
  return _pcm[pos & _queue_mask];
}

uint32_t USBAudioCardSyncMicQueue::_copy_packet(int16_t *packet, uint16_t samples, uint32_t read_pos, int8_t correction) const {
  // Keep the packet size fixed and interpolate at its midpoint. A one-sample
  // packet repeats the current sample when stretching and averages it when skipping.
  const uint16_t middle = samples / 2;
  for (uint16_t i = 0; i < samples; ++i) {
    const int16_t sample = _sample_at(read_pos);
    if (i == middle && correction > 0) {
      packet[i] = (int32_t(sample) + _sample_at(read_pos + 1)) / 2;
      read_pos += 2;
    } else if (i == middle && correction < 0) {
      packet[i] = i == 0 ? sample : (int32_t(_sample_at(read_pos - 1)) + sample) / 2;
    } else {
      packet[i] = sample;
      ++read_pos;
    }
  }
  return read_pos;
}

#endif  // UAC_USE_SYNCHRONOUS_MIC
