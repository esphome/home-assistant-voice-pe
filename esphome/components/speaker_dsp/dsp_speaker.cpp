#include "dsp_speaker.h"

#ifdef USE_ESP32

#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace esphome {
namespace speaker_dsp {

static const char *const TAG = "speaker_dsp";

// The limiter keeps the peaks this far below the level where the DAC clips
static const float LIMITER_MARGIN = 0.98f;
// In place of the DAC volume while the limiter is off
static const float LIMITER_OFF = -1.0f;
// Audio that comes after a pause of this length is a new sound: it does not get the limiter gain and the filter
// history of the sound before it
static const uint32_t NEW_SOUND_MS = 500;
// The input gain of the DSP has room for this gain
static const float MAX_GAIN_DECIBEL = 24.0f;

void DspSpeaker::setup() {
  this->output_speaker_->add_audio_output_callback([this](uint32_t new_frames, int64_t write_timestamp) {
    this->audio_output_callback_.call(new_frames, write_timestamp);
  });
}

void DspSpeaker::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Speaker DSP:\n"
                "  Limiter: %s\n"
                "  Equalizer: %s\n"
                "  Gain: %s",
                YESNO(this->audio_dac_ != nullptr), YESNO(this->has_equalizer_), YESNO(this->gain_.has_value()));
}

void DspSpeaker::loop() {
  // The users of this speaker read its state. The output speaker has the real state.
  if (this->output_speaker_->is_running()) {
    this->state_ = this->output_speaker_->is_played_out() ? speaker::STATE_IDLE : speaker::STATE_RUNNING;
  } else if (this->output_speaker_->is_stopped()) {
    this->state_ = speaker::STATE_STOPPED;
  } else if (this->is_running()) {
    this->state_ = speaker::STATE_STOPPING;
  } else if (this->state_ == speaker::STATE_STOPPED) {
    this->state_ = speaker::STATE_STARTING;
  }

  if (this->audio_dac_ != nullptr) {
    const bool enabled = !this->limiter_enabled_.has_value() || this->limiter_enabled_.value();
    const float volume = enabled ? this->audio_dac_->volume() : LIMITER_OFF;
    if (volume != this->limiter_volume_) {
      this->limiter_volume_ = volume;
      float ceiling = FULL_SCALE;
      if (enabled) {
        // The AIC3204 driver's mapping (esphome/components/aic3204, write_volume_()): digital volume control codes
        // -127..48 in 0.5 dB steps, truncated toward zero. Above 0 dB the DAC clips a full scale signal.
        const int8_t dvc_min_byte = -127;
        const int8_t dvc_max_byte = 48;
        int8_t code = dvc_min_byte + (volume * (dvc_max_byte - dvc_min_byte));
        code = clamp<int8_t>(code, dvc_min_byte, dvc_max_byte);
        ceiling = LIMITER_MARGIN * FULL_SCALE / powf(10.0f, code * 0.5f / 20.0f);
      }
      this->ceiling_ = ceiling < FULL_SCALE ? (int32_t) ceiling : FULL_SCALE;
    }
  }

  if (this->has_equalizer_) {
    this->equalize_ = !this->equalizer_enabled_.has_value() || this->equalizer_enabled_.value();
  }

  if (this->gain_.has_value()) {
    const float decibel = clamp(this->gain_.value(), 0.0f, MAX_GAIN_DECIBEL);
    if (decibel != this->gain_decibel_) {
      this->gain_decibel_ = decibel;
      this->input_gain_ = (int32_t) lroundf(INPUT_GAIN_ONE * powf(10.0f, decibel / 20.0f));
    }
  }
}

void DspSpeaker::start() {
  this->output_speaker_->set_audio_stream_info(this->audio_stream_info_);
  this->output_speaker_->start();
}

void DspSpeaker::set_mute_state(bool mute_state) {
  this->mute_state_ = mute_state;
  this->output_speaker_->set_mute_state(mute_state);
}

void DspSpeaker::set_volume(float volume) {
  this->volume_ = volume;
  this->output_speaker_->set_volume(volume);
}

size_t DspSpeaker::play(const uint8_t *data, size_t length, TickType_t ticks_to_wait) {
  if (this->output_speaker_->is_stopped()) {
    // The output speaker starts itself in play(), with the stream info that it has then
    this->output_speaker_->set_audio_stream_info(this->audio_stream_info_);
  }

  const uint8_t channels = this->audio_stream_info_.get_channels();
  const uint8_t bytes_per_sample = this->audio_stream_info_.get_bits_per_sample() / 8;
  const bool equalize = this->equalize_ && this->audio_stream_info_.get_sample_rate() == this->equalizer_sample_rate_;
  const int32_t ceiling = this->ceiling_;
  const int32_t input_gain = this->input_gain_;

  const uint32_t now = millis();
  if (now - this->last_play_ms_ >= NEW_SOUND_MS) {
    this->dsp_.reset();
  }
  this->last_play_ms_ = now;

  if (equalize != this->equalized_) {
    this->equalized_ = equalize;
    this->dsp_.reset_filters();
  }

  const bool supported = channels >= 1 && channels <= MAX_CHANNELS && (bytes_per_sample == 2 || bytes_per_sample == 4);
  if (!supported || (!equalize && ceiling >= FULL_SCALE && input_gain == INPUT_GAIN_ONE && this->dsp_.is_idle())) {
    return this->output_speaker_->play(data, length, ticks_to_wait);
  }

  const size_t frame_bytes = channels * bytes_per_sample;
  size_t done = 0;
  while (length - done >= frame_bytes) {
    const size_t frames = std::min((length - done) / frame_bytes, CHUNK_FRAMES);
    const DspState before = this->dsp_.state();
    this->process_(data + done, frames, channels, bytes_per_sample, equalize, ceiling, input_gain);
    const size_t written =
        this->output_speaker_->play(this->buffer_, frames * frame_bytes, ticks_to_wait) / frame_bytes;
    if (written < frames) {
      // The filters and the limiter must see each frame one time: go back, then do only the frames that were taken
      this->dsp_.set_state(before);
      if (written > 0) {
        this->process_(data + done, written, channels, bytes_per_sample, equalize, ceiling, input_gain);
      }
      done += written * frame_bytes;
      break;
    }
    done += frames * frame_bytes;
    ticks_to_wait = 0;
  }
  return done;
}

void DspSpeaker::process_(const uint8_t *data, size_t frames, uint8_t channels, uint8_t bytes_per_sample, bool equalize,
                          int32_t ceiling, int32_t input_gain) {
  memcpy(this->buffer_, data, frames * channels * bytes_per_sample);
  if (bytes_per_sample == 2) {
    this->dsp_.process(reinterpret_cast<int16_t *>(this->buffer_), frames, channels, equalize, ceiling, input_gain);
  } else {
    this->dsp_.process(reinterpret_cast<int32_t *>(this->buffer_), frames, channels, equalize, ceiling, input_gain);
  }
}

}  // namespace speaker_dsp
}  // namespace esphome

#endif
