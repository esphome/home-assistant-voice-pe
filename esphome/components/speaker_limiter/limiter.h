#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome {
namespace speaker_limiter {

static const uint8_t MAX_CHANNELS = 2;

// The limiter works on samples in a 24 bit range
static const int32_t FULL_SCALE = 1 << 23;

/// A peak limiter. Integer math only: it runs in an audio task that does not use the FPU.
class Limiter {
 public:
  Limiter() { this->reset(); }

  /// The part of the gain reduction that comes back in each frame, Q32.
  void set_release_step(uint32_t step) { this->release_step_ = step; }

  void reset();
  /// The gain (Q30) is all that process() keeps from one call to the next. A copy of it lets the caller take a call
  /// back.
  int32_t gain() const { return this->gain_; }
  void set_gain(int32_t gain) { this->gain_ = gain; }
  /// True when a call without a ceiling would not change the samples.
  bool is_idle() const;

  /// Processes interleaved samples of 1 or 2 channels in place. The ceiling is in the 24 bit range: no output sample
  /// goes above it.
  /// With a ceiling of FULL_SCALE it only gives its gain reduction back.
  void process(int16_t *samples, size_t frames, uint8_t channels, int32_t ceiling);
  void process(int32_t *samples, size_t frames, uint8_t channels, int32_t ceiling);

 protected:
  template<typename T> void process_(T *samples, size_t frames, uint8_t channels, int32_t ceiling);

  uint32_t release_step_{0};
  int32_t gain_;
};

}  // namespace speaker_limiter
}  // namespace esphome
