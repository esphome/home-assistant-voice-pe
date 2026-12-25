#include "dsp_speaker.h"

#ifdef USE_ESP32

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cstring>

namespace esphome {
namespace speaker_dsp {

static const char *const TAG = "speaker_dsp";

// After this pause the new sound should not inherit the previous filter history.
static const uint32_t NEW_SOUND_MS = 500;

void DspSpeaker::setup() {
  this->output_speaker_->add_audio_output_callback([this](uint32_t new_frames, int64_t write_timestamp) {
    this->audio_output_callback_.call(new_frames, write_timestamp);
  });
}

void DspSpeaker::dump_config() {
  ESP_LOGCONFIG(TAG, "Speaker DSP:\n  Equalizer sample rate: %u Hz", (unsigned) this->equalizer_sample_rate_);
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

  this->equalize_ = !this->equalizer_enabled_.has_value() || this->equalizer_enabled_.value();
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

  const uint32_t now = millis();
  if (now - this->last_play_ms_ >= NEW_SOUND_MS || equalize != this->equalized_) {
    this->dsp_.reset();
  }
  this->last_play_ms_ = now;
  this->equalized_ = equalize;

  const bool supported = channels >= 1 && channels <= MAX_CHANNELS && (bytes_per_sample == 2 || bytes_per_sample == 4);
  if (!supported || !equalize) {
    return this->output_speaker_->play(data, length, ticks_to_wait);
  }

  const size_t frame_bytes = channels * bytes_per_sample;
  size_t done = 0;
  while (length - done >= frame_bytes) {
    const size_t frames = std::min((length - done) / frame_bytes, CHUNK_FRAMES);
    const DspState before = this->dsp_.state();
    this->process_(data + done, frames, channels, bytes_per_sample);
    const size_t written =
        this->output_speaker_->play(this->buffer_, frames * frame_bytes, ticks_to_wait) / frame_bytes;
    if (written < frames) {
      // Only the frames accepted by the output speaker should update the filter history.
      this->dsp_.set_state(before);
      if (written > 0) {
        this->process_(data + done, written, channels, bytes_per_sample);
      }
      done += written * frame_bytes;
      break;
    }
    done += frames * frame_bytes;
    ticks_to_wait = 0;
  }
  return done;
}

void DspSpeaker::process_(const uint8_t *data, size_t frames, uint8_t channels, uint8_t bytes_per_sample) {
  memcpy(this->buffer_, data, frames * channels * bytes_per_sample);
  if (bytes_per_sample == 2) {
    this->dsp_.process(reinterpret_cast<int16_t *>(this->buffer_), frames, channels);
  } else {
    this->dsp_.process(reinterpret_cast<int32_t *>(this->buffer_), frames, channels);
  }
}

}  // namespace speaker_dsp
}  // namespace esphome

#endif
