#include "dsp.h"

#include <cstring>

// ESPHome builds for size. The loops in this file run for each audio sample.
#pragma GCC optimize("O2")
#define DSP_INLINE static inline __attribute__((always_inline))

namespace esphome {
namespace speaker_dsp {

static const int32_t GAIN_ONE = 1 << 30;
static const uint8_t COEFFICIENT_BITS = 29;
// A filter holds its samples with this many bits below the 24 bit range
static const uint8_t FRACTION_BITS = 3;
// Room for filters that boost: 18 dB above full scale
static const int32_t FILTER_LIMIT = FULL_SCALE << (FRACTION_BITS + 3);
// The band that a filter adds can be larger than its output
static const int32_t BAND_LIMIT = FILTER_LIMIT * 2;

// The high word of a 32 x 32 bit product is one instruction on the ESP32
DSP_INLINE int32_t multiply_high(int32_t a, int32_t b) { return (int32_t) (((int64_t) a * b) >> 32); }

void Dsp::add_filter(const FilterCoefficients &coefficients) {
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

// The limiter has no look-ahead, so it adds no delay: the gain drops at once on a peak and comes back slowly.
// All channels get the same gain. The channel count is a constant here, so that a frame stays in registers.
// With BOOST the input gain acts first. The 24 bit range has room above full scale, so the limiter sees the peaks
// that the sample format cannot hold.
template<typename T, uint8_t CHANNELS, bool BOOST>
DSP_INLINE int32_t limit(T *samples, size_t frames, int32_t gain, uint32_t release_step, int32_t ceiling,
                         int32_t input_gain) {
  for (size_t frame = 0; frame < frames; frame++, samples += CHANNELS) {
    int32_t values[CHANNELS];
    int32_t peak = 0;
    for (uint8_t channel = 0; channel < CHANNELS; channel++) {
      values[channel] = load(samples[channel]);
      if (BOOST) {
        values[channel] = multiply_high(values[channel] << 5, input_gain);
      }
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
    } else if (BOOST) {
      for (uint8_t channel = 0; channel < CHANNELS; channel++) {
        store(samples[channel], values[channel]);
      }
    }
  }
  return gain;
}

template<typename T, bool BOOST>
DSP_INLINE int32_t limit_frames(T *samples, size_t frames, uint8_t channels, int32_t gain, uint32_t release_step,
                                int32_t ceiling, int32_t input_gain) {
  if (channels == 1) {
    return limit<T, 1, BOOST>(samples, frames, gain, release_step, ceiling, input_gain);
  }
  if (channels == 2) {
    return limit<T, 2, BOOST>(samples, frames, gain, release_step, ceiling, input_gain);
  }
  return gain;
}

template<typename T>
void Dsp::process_(T *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling, int32_t input_gain) {
  if (equalize) {
    this->equalize_(samples, frames, channels);
  }
  if (input_gain == INPUT_GAIN_ONE) {
    this->state_.gain =
        limit_frames<T, false>(samples, frames, channels, this->state_.gain, this->release_step_, ceiling, input_gain);
    return;
  }
  // The largest positive sample of the formats is one step below full scale
  if (ceiling > FULL_SCALE - 1) {
    ceiling = FULL_SCALE - 1;
  }
  this->state_.gain =
      limit_frames<T, true>(samples, frames, channels, this->state_.gain, this->release_step_, ceiling, input_gain);
}

void Dsp::process(int16_t *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling,
                  int32_t input_gain) {
  this->process_(samples, frames, channels, equalize, ceiling, input_gain);
}

void Dsp::process(int32_t *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling,
                  int32_t input_gain) {
  this->process_(samples, frames, channels, equalize, ceiling, input_gain);
}

}  // namespace speaker_dsp
}  // namespace esphome
