#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome {
namespace speaker_dsp {

static const uint8_t MAX_CHANNELS = 2;

// The DSP works on samples in a 24 bit range
static const int32_t FULL_SCALE = 1 << 23;

/// All that process() keeps from one call to the next. A copy of it lets the caller take a call back.
struct DspState {
  int32_t gain;  // of the limiter, Q30
};

/// A peak limiter. Integer math only: it runs in an audio task that does not use the FPU.
class Dsp {
 public:
  Dsp() { this->reset(); }

  /// The part of the gain reduction that the limiter gives back in each frame, Q32.
  void set_release_step(uint32_t step) { this->release_step_ = step; }

  void reset();
  const DspState &state() const { return this->state_; }
  void set_state(const DspState &state) { this->state_ = state; }
  /// True when a call without a ceiling would not change the samples.
  bool is_idle() const;

  /// Processes interleaved samples of 1 or 2 channels in place. The ceiling is in the 24 bit range: no output sample
  /// goes above it.
  /// With a ceiling of FULL_SCALE the limiter only gives its gain reduction back.
  void process(int16_t *samples, size_t frames, uint8_t channels, int32_t ceiling);
  void process(int32_t *samples, size_t frames, uint8_t channels, int32_t ceiling);

 protected:
  template<typename T> void process_(T *samples, size_t frames, uint8_t channels, int32_t ceiling);

  uint32_t release_step_{0};
  DspState state_;
};

}  // namespace speaker_dsp
}  // namespace esphome
