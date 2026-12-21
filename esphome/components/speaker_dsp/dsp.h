#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome {
namespace speaker_dsp {

static const uint8_t MAX_CHANNELS = 2;
static const uint8_t MAX_FILTERS = 4;

// The DSP works on samples in a 24 bit range
static const int32_t FULL_SCALE = 1 << 23;
// The gain before the limiter is in Q27, which has room for 24 dB
static const int32_t INPUT_GAIN_ONE = 1 << 27;

/// A peaking filter. Its output is the input plus a band of it:
/// w[n] = gain (x[n] - x[n-2]) - a1 w[n-1] - a2 w[n-2],  y[n] = x[n] + w[n]
/// The coefficients are in Q29.
struct FilterCoefficients {
  int32_t gain, a1, a2;
};

struct FilterState {
  int32_t x1, x2, w1, w2;
  uint32_t rest;  // the bits of w[n-1] below the last bit of w1
};

/// All that process() keeps from one call to the next. A copy of it lets the caller take a call back.
struct DspState {
  FilterState filters[MAX_FILTERS][MAX_CHANNELS];
  int32_t gain;  // of the limiter, Q30
};

/// An equalizer, a gain and a peak limiter. Integer math only: it runs in an audio task that does not use the FPU.
class Dsp {
 public:
  Dsp() { this->reset(); }

  void add_filter(const FilterCoefficients &coefficients);
  /// The part of the gain reduction that the limiter gives back in each frame, Q32.
  void set_release_step(uint32_t step) { this->release_step_ = step; }

  void reset();
  void reset_filters();
  const DspState &state() const { return this->state_; }
  void set_state(const DspState &state) { this->state_ = state; }
  /// True when a call with no filters, no ceiling and no input gain would not change the samples.
  bool is_idle() const;

  /// Processes interleaved samples of 1 or 2 channels in place. The ceiling is in the 24 bit range: no output sample
  /// goes above it.
  /// With a ceiling of FULL_SCALE and no input gain the limiter only gives its gain reduction back.
  /// The input gain (Q27, INPUT_GAIN_ONE or more) acts after the equalizer and before the limiter. The limiter then
  /// also keeps the peaks at full scale.
  void process(int16_t *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling, int32_t input_gain);
  void process(int32_t *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling, int32_t input_gain);

 protected:
  template<typename T> void equalize_(T *samples, size_t frames, uint8_t channels);
  template<typename T>
  void process_(T *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling, int32_t input_gain);

  FilterCoefficients filters_[MAX_FILTERS];
  uint8_t filter_count_{0};
  uint32_t release_step_{0};
  DspState state_;
};

}  // namespace speaker_dsp
}  // namespace esphome
