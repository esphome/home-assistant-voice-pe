#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome {
namespace speaker_dsp {

static const uint8_t MAX_CHANNELS = 2;
static const uint8_t MAX_FILTERS = 4;

// The DSP works on samples in a 24 bit range, so that the filters keep 8 bits below a 16 bit sample.
// A filter rounds its output down to this range. For a filter far below 1 kHz, this adds a DC offset of about one
// step of a 16 bit sample.
static const int32_t FULL_SCALE = 1 << 23;

/// Coefficients of a second order filter in Q29, normalized to a0 = 1:
/// y[n] = b0 x[n] + b1 x[n-1] + b2 x[n-2] - a1 y[n-1] - a2 y[n-2]
struct BiquadCoefficients {
  int32_t b0, b1, b2, a1, a2;
};

struct BiquadState {
  int32_t x1, x2, y1, y2;
};

/// All that process() keeps from one call to the next. A copy of it lets the caller take a call back.
struct DspState {
  BiquadState filters[MAX_FILTERS][MAX_CHANNELS];
  int32_t gain;  // of the limiter, Q30
};

/// An equalizer and a peak limiter. Integer math only: it runs in an audio task that does not use the FPU.
class Dsp {
 public:
  Dsp() { this->reset(); }

  void add_filter(const BiquadCoefficients &coefficients);
  /// The part of the gain reduction that the limiter gives back in each frame, Q32.
  void set_release_step(uint32_t step) { this->release_step_ = step; }

  void reset();
  void reset_filters();
  const DspState &state() const { return this->state_; }
  void set_state(const DspState &state) { this->state_ = state; }
  /// True when a call with no filters and no ceiling would not change the samples.
  bool is_idle() const;

  /// Processes interleaved samples of 1 or 2 channels in place. The ceiling is in the 24 bit range: no output sample
  /// goes above it.
  /// With a ceiling of FULL_SCALE the limiter only gives its gain reduction back.
  void process(int16_t *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling);
  void process(int32_t *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling);

 protected:
  template<typename T> void equalize_(T *samples, size_t frames, uint8_t channels);
  template<typename T> void process_(T *samples, size_t frames, uint8_t channels, bool equalize, int32_t ceiling);

  BiquadCoefficients filters_[MAX_FILTERS];
  uint8_t filter_count_{0};
  uint32_t release_step_{0};
  DspState state_;
};

}  // namespace speaker_dsp
}  // namespace esphome
