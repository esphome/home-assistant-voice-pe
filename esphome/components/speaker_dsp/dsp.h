#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome {
namespace speaker_dsp {

static const uint8_t MAX_CHANNELS = 2;
static const uint8_t MAX_FILTERS = 4;

// The DSP works on samples in a 24 bit range
static const int32_t FULL_SCALE = 1 << 23;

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
};

/// The equalizer uses integer math because the audio task does not use the FPU.
class Dsp {
 public:
  Dsp() { this->reset(); }

  void add_filter(const FilterCoefficients &coefficients);

  void reset();
  const DspState &state() const { return this->state_; }
  void set_state(const DspState &state) { this->state_ = state; }

  /// Processes interleaved samples of 1 or 2 channels in place.
  void process(int16_t *samples, size_t frames, uint8_t channels);
  void process(int32_t *samples, size_t frames, uint8_t channels);

 protected:
  template<typename T> void equalize_(T *samples, size_t frames, uint8_t channels);

  FilterCoefficients filters_[MAX_FILTERS];
  uint8_t filter_count_{0};
  DspState state_;
};

}  // namespace speaker_dsp
}  // namespace esphome
