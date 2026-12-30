#include "limiter.h"

// ESPHome builds for size. The loops in this file run for each audio sample.
#pragma GCC optimize("O2")
#define LIMITER_INLINE static inline __attribute__((always_inline))

namespace esphome {
namespace speaker_limiter {

static const int32_t GAIN_ONE = 1 << 30;

// The high word of a 32 x 32 bit product is one instruction on the ESP32
LIMITER_INLINE int32_t multiply_high(int32_t a, int32_t b) { return (int32_t) (((int64_t) a * b) >> 32); }

void Limiter::reset() { this->gain_ = GAIN_ONE; }

bool Limiter::is_idle() const { return this->gain_ == GAIN_ONE; }

LIMITER_INLINE int32_t load(int16_t sample) { return (int32_t) sample << 8; }
LIMITER_INLINE int32_t load(int32_t sample) { return sample >> 8; }
LIMITER_INLINE void store(int16_t &sample, int32_t value) {
  value = (value + 128) >> 8;
  sample = value > INT16_MAX ? INT16_MAX : (int16_t) value;
}
LIMITER_INLINE void store(int32_t &sample, int32_t value) { sample = (int32_t) ((uint32_t) value << 8); }

// The limiter has no look-ahead, so it adds no delay: the gain drops at once on a peak and comes back slowly.
// All channels get the same gain. The channel count is a constant here, so that a frame stays in registers.
template<typename T, uint8_t CHANNELS>
LIMITER_INLINE int32_t limit(T *samples, size_t frames, int32_t gain, uint32_t release_step, int32_t ceiling) {
  for (size_t frame = 0; frame < frames; frame++, samples += CHANNELS) {
    int32_t values[CHANNELS];
    int32_t peak = 0;
    for (uint8_t channel = 0; channel < CHANNELS; channel++) {
      values[channel] = load(samples[channel]);
      const int32_t magnitude = values[channel] < 0 ? -values[channel] : values[channel];
      if (magnitude > peak) {
        peak = magnitude;
      }
    }
    if (gain < GAIN_ONE) {
      const uint32_t step = ((uint64_t) (uint32_t) (GAIN_ONE - gain) * release_step) >> 32;
      gain += step > 0 ? step : 1;
    }
    if (peak > ceiling && multiply_high(peak << 2, gain) > ceiling) {
      gain = (int32_t) (((uint64_t) ceiling << 30) / (uint32_t) peak);
    }
    if (gain < GAIN_ONE) {
      for (uint8_t channel = 0; channel < CHANNELS; channel++) {
        store(samples[channel], multiply_high(values[channel] << 2, gain));
      }
    }
  }
  return gain;
}

template<typename T> void Limiter::process_(T *samples, size_t frames, uint8_t channels, int32_t ceiling) {
  if (channels == 1) {
    this->gain_ = limit<T, 1>(samples, frames, this->gain_, this->release_step_, ceiling);
  } else if (channels == 2) {
    this->gain_ = limit<T, 2>(samples, frames, this->gain_, this->release_step_, ceiling);
  }
}

void Limiter::process(int16_t *samples, size_t frames, uint8_t channels, int32_t ceiling) {
  this->process_(samples, frames, channels, ceiling);
}

void Limiter::process(int32_t *samples, size_t frames, uint8_t channels, int32_t ceiling) {
  this->process_(samples, frames, channels, ceiling);
}

}  // namespace speaker_limiter
}  // namespace esphome
