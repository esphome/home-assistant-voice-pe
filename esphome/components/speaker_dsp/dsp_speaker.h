#pragma once

#ifdef USE_ESP32

#include "dsp.h"

#include "esphome/components/audio_dac/audio_dac.h"
#include "esphome/components/speaker/speaker.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"

#include <atomic>

namespace esphome {
namespace speaker_dsp {

// Audio goes to the output speaker in parts of this size. When the output speaker takes only a part, the work on
// the rest is lost.
static const size_t CHUNK_FRAMES = 256;

/// A speaker that changes the audio on its way to another speaker: an equalizer, then a gain, then a peak limiter
/// that keeps the audio below full scale and below the level where the gain of the DAC clips it. It adds no delay
/// and holds no audio.
class DspSpeaker : public Component, public speaker::Speaker {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;

  size_t play(const uint8_t *data, size_t length, TickType_t ticks_to_wait) override;
  size_t play(const uint8_t *data, size_t length) override { return this->play(data, length, 0); }

  void start() override;
  void stop() override { this->output_speaker_->stop(); }
  void finish() override { this->output_speaker_->finish(); }
  void drain() override { this->output_speaker_->drain(); }

  void set_pause_state(bool pause_state) override { this->output_speaker_->set_pause_state(pause_state); }
  bool get_pause_state() const override { return this->output_speaker_->get_pause_state(); }

  bool has_buffered_data() const override { return this->output_speaker_->has_buffered_data(); }

  void set_mute_state(bool mute_state) override;
  bool get_mute_state() override { return this->output_speaker_->get_mute_state(); }

  void set_volume(float volume) override;
  float get_volume() override { return this->output_speaker_->get_volume(); }

  void set_output_speaker(speaker::Speaker *speaker) { this->output_speaker_ = speaker; }
  /// The DAC that the limiter follows. Without it, the limiter only holds what the gain lifts above full scale.
  void set_limiter_audio_dac(audio_dac::AudioDac *audio_dac) { this->audio_dac_ = audio_dac; }
  void set_limiter_release_step(uint32_t step) { this->dsp_.set_release_step(step); }
  template<typename V> void set_limiter_enabled(V enabled) { this->limiter_enabled_ = enabled; }
  /// A gain in dB before the limiter. With it, the limiter also keeps the peaks at full scale.
  template<typename V> void set_gain(V gain) { this->gain_ = gain; }
  void add_equalizer_filter(int32_t gain, int32_t a1, int32_t a2) {
    this->dsp_.add_filter({gain, a1, a2});
    this->has_equalizer_ = true;
  }
  /// The sample rate that the equalizer filters are for.
  void set_equalizer_sample_rate(uint32_t sample_rate) { this->equalizer_sample_rate_ = sample_rate; }
  template<typename V> void set_equalizer_enabled(V enabled) { this->equalizer_enabled_ = enabled; }

 protected:
  bool has_unplayed_audio() const override { return !this->output_speaker_->is_played_out(); }

  /// Copies frames to buffer_ and processes them there.
  void process_(const uint8_t *data, size_t frames, uint8_t channels, uint8_t bytes_per_sample, bool equalize,
                int32_t ceiling, int32_t input_gain);

  speaker::Speaker *output_speaker_{nullptr};
  audio_dac::AudioDac *audio_dac_{nullptr};
  TemplatableValue<bool> limiter_enabled_{};
  TemplatableValue<bool> equalizer_enabled_{};
  TemplatableValue<float> gain_{};

  // Only play() uses these
  Dsp dsp_;
  alignas(int32_t) uint8_t buffer_[CHUNK_FRAMES * MAX_CHANNELS * sizeof(int32_t)];
  bool equalized_{false};
  uint32_t last_play_ms_{0};

  // Written by loop(), read by play() in the task of the caller
  std::atomic<int32_t> ceiling_{FULL_SCALE};
  std::atomic<bool> equalize_{false};
  std::atomic<int32_t> input_gain_{INPUT_GAIN_ONE};

  uint32_t equalizer_sample_rate_{0};
  float limiter_volume_{-2.0f};  // the DAC volume that ceiling_ is for
  float gain_decibel_{0.0f};     // the gain that input_gain_ is for
  bool has_equalizer_{false};
};

}  // namespace speaker_dsp
}  // namespace esphome

#endif
