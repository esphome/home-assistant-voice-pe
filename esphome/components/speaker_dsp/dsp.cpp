#include "dsp.h"

#include <cstring>

// ESPHome builds for size. The loops in this file run for each audio sample.
#pragma GCC optimize("O2")
#define DSP_INLINE static inline __attribute__((always_inline))

namespace esphome {
namespace speaker_dsp {

static const int32_t GAIN_ONE = 1 << 30;
// Room for filters that boost
static const int32_t FILTER_LIMIT = FULL_SCALE << 3;

// The inner loops use only the high word of a 32 x 32 bit product, which is one instruction on the ESP32.
// A Q29 coefficient times a sample that is shifted left by 3: the product of both.
DSP_INLINE int32_t multiply_high(int32_t a, int32_t b) { return (int32_t) (((int64_t) a * b) >> 32); }

void Dsp::add_filter(const BiquadCoefficients &coefficients) {
  if (this->filter_count_ < MAX_FILTERS) {
    this->filters_[this->filter_count_++] = coefficients;
  }
}

void Dsp::reset() {
  this->reset_filters();
  this->state_.gain = GAIN_ONE;
}

void Dsp::reset_filters() { memset(this->state_.filters, 0, sizeof(this->state_.filters)); }

bool Dsp::is_idle() const { return this->state_.gain == GAIN_ONE; }

// The state of a filter holds its samples shifted left by 3, ready for multiply_high().
DSP_INLINE int32_t filter(const BiquadCoefficients &c, BiquadState &s, int32_t x) {
  x <<= 3;
  int32_t y = multiply_high(c.b0, x) + multiply_high(c.b1, s.x1) + multiply_high(c.b2, s.x2) -
              multiply_high(c.a1, s.y1) - multiply_high(c.a2, s.y2);
  if (y > FILTER_LIMIT) {
    y = FILTER_LIMIT;
  } else if (y < -FILTER_LIMIT) {
    y = -FILTER_LIMIT;
  }
  s.x2 = s.x1;
  s.x1 = x;
  s.y2 = s.y1;
  s.y1 = y << 3;
  return y;
}

DSP_INLINE int32_t load(int16_t sample) { return (int32_t) sample << 8; }
DSP_INLINE int32_t load(int32_t sample) { return sample >> 8; }
DSP_INLINE void store(int16_t &sample, int32_t value) {
  value = (value + 128) >> 8;
  sample = value > INT16_MAX ? INT16_MAX : (int16_t) value;
}
DSP_INLINE void store(int32_t &sample, int32_t value) { sample = (int32_t) ((uint32_t) value << 8); }

// All filters of one channel. The filter count is a constant here, so that the coefficients and the state of the
// filters stay in registers.
template<typename T, uint8_t COUNT>
DSP_INLINE void equalize_channel(const BiquadCoefficients *filters, BiquadState (*states)[MAX_CHANNELS],
                                 uint8_t channel, T *sample, size_t frames, uint8_t channels) {
  BiquadCoefficients c[COUNT];
  BiquadState s[COUNT];
  for (uint8_t index = 0; index < COUNT; index++) {
    c[index] = filters[index];
    s[index] = states[index][channel];
  }
  for (size_t frame = 0; frame < frames; frame++, sample += channels) {
    int32_t value = load(*sample);
    for (uint8_t index = 0; index < COUNT; index++) {
      value = filter(c[index], s[index], value);
    }
    // The sample formats have no room above full scale
    if (value > FULL_SCALE - 1) {
      value = FULL_SCALE - 1;
    } else if (value < -FULL_SCALE) {
      value = -FULL_SCALE;
    }
    store(*sample, value);
  }
  for (uint8_t index = 0; index < COUNT; index++) {
    states[index][channel] = s[index];
  }
}

template<typename T> void Dsp::equalize_(T *samples, size_t frames, uint8_t channels) {
  for (uint8_t channel = 0; channel < channels; channel++) {
    T *sample = samples + channel;
    switch (this->filter_count_) {
      case 1:
        equalize_channel<T, 1>(this->filters_, this->state_.filters, channel, sample, frames, channels);
        break;
      case 2:
        equalize_channel<T, 2>(this->filters_, this->state_.filters, channel, sample, frames, channels);
        break;
      case 3:
        equalize_channel<T, 3>(this->filters_, this->state_.filters, channel, sample, frames, channels);
        break;
      case 4:
        equalize_channel<T, 4>(this->filters_, this->state_.filters, channel, sample, frames, channels);
        break;
    }
  }
}

// The limiter has no look-ahead, so it adds no delay: the gain drops at once on a peak and comes back slowly.
// All channels get the same gain. The channel count is a constant here, so that a frame stays in registers.
template<typename T, uint8_t CHANNELS>
DSP_INLINE int32_t limit(T *samples, size_t frames, int32_t gain, uint32_t release_step, int32_t ceiling) {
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

template<typename T> void Dsp::process_(T *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling) {
  if (equalize) {
    this->equalize_(samples, frames, channels);
  }
  if (channels == 1) {
    this->state_.gain = limit<T, 1>(samples, frames, this->state_.gain, this->release_step_, ceiling);
  } else if (channels == 2) {
    this->state_.gain = limit<T, 2>(samples, frames, this->state_.gain, this->release_step_, ceiling);
  }
}

void Dsp::process(int16_t *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling) {
  this->process_(samples, frames, channels, equalize, ceiling);
}

void Dsp::process(int32_t *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling) {
  this->process_(samples, frames, channels, equalize, ceiling);
}

}  // namespace speaker_dsp
}  // namespace esphome
