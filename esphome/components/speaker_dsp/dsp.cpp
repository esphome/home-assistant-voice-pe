#include "dsp.h"

#include <cstring>

// ESPHome builds for size. The loops in this file run for each audio sample.
#pragma GCC optimize("O2")
#define DSP_INLINE static inline __attribute__((always_inline))

namespace esphome {
namespace speaker_dsp {

static const uint8_t COEFFICIENT_BITS = 29;
// A filter holds its samples with this many bits below the 24 bit range
static const uint8_t FRACTION_BITS = 3;
// Room for filters that boost: 18 dB above full scale
static const int32_t FILTER_LIMIT = FULL_SCALE << (FRACTION_BITS + 3);
// The band that a filter adds can be larger than its output
static const int32_t BAND_LIMIT = FILTER_LIMIT * 2;

void Dsp::add_filter(const FilterCoefficients &coefficients) {
  if (this->filter_count_ < MAX_FILTERS) {
    this->filters_[this->filter_count_++] = coefficients;
  }
}

void Dsp::reset() { memset(this->state_.filters, 0, sizeof(this->state_.filters)); }

// A filter at a low frequency makes an error in w much larger at its output. So the bits of w below the last bit of
// the state are not lost: they go into the sum of the next sample.
DSP_INLINE int32_t filter(const FilterCoefficients &c, FilterState &s, int32_t x) {
  const int64_t sum = (int64_t) c.gain * (x - s.x2) - (int64_t) c.a1 * s.w1 - (int64_t) c.a2 * s.w2 + s.rest;
  const int32_t high = (int32_t) (sum >> 32);
  int32_t w;
  if (high >= BAND_LIMIT >> (32 - COEFFICIENT_BITS)) {
    w = BAND_LIMIT;
    s.rest = 0;
  } else if (high < -(BAND_LIMIT >> (32 - COEFFICIENT_BITS))) {
    w = -BAND_LIMIT;
    s.rest = 0;
  } else {
    w = (int32_t) (sum >> COEFFICIENT_BITS);
    s.rest = (uint32_t) sum & ((1U << COEFFICIENT_BITS) - 1);
  }
  int32_t y = x + w;
  if (y > FILTER_LIMIT) {
    y = FILTER_LIMIT;
  } else if (y < -FILTER_LIMIT) {
    y = -FILTER_LIMIT;
  }
  s.x2 = s.x1;
  s.x1 = x;
  s.w2 = s.w1;
  s.w1 = w;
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
DSP_INLINE void equalize_channel(const FilterCoefficients *filters, FilterState (*states)[MAX_CHANNELS],
                                 uint8_t channel, T *sample, size_t frames, uint8_t channels) {
  FilterCoefficients c[COUNT];
  FilterState s[COUNT];
  for (uint8_t index = 0; index < COUNT; index++) {
    c[index] = filters[index];
    s[index] = states[index][channel];
  }
  for (size_t frame = 0; frame < frames; frame++, sample += channels) {
    int32_t value = load(*sample) << FRACTION_BITS;
    for (uint8_t index = 0; index < COUNT; index++) {
      value = filter(c[index], s[index], value);
    }
    value = (value + (1 << (FRACTION_BITS - 1))) >> FRACTION_BITS;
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

void Dsp::process(int16_t *samples, size_t frames, uint8_t channels) { this->equalize_(samples, frames, channels); }

void Dsp::process(int32_t *samples, size_t frames, uint8_t channels) { this->equalize_(samples, frames, channels); }

}  // namespace speaker_dsp
}  // namespace esphome
