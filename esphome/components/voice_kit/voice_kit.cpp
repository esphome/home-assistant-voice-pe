#include "voice_kit.h"

#include "esphome/core/application.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/log.h"

#include <cinttypes>
#include <cmath>
#include <cstring>

namespace esphome {
namespace voice_kit {

static const char *const TAG = "voice_kit";

void VoiceKit::setup() {
  ESP_LOGCONFIG(TAG, "Setting up Voice Kit...");

  // Reset device using the reset pin
  this->reset_pin_->setup();
  this->reset_xmos_();
  // Wait for XMOS to boot...
  this->set_timeout(VERSION_READ_INTERVAL_MS, [this]() { this->read_version_(); });
}

void VoiceKit::reset_xmos_() {
  this->reset_pin_->digital_write(true);
  delay(1);
  this->reset_pin_->digital_write(false);
}

void VoiceKit::read_version_() {
  // An answer of all zeros passes the status check of dfu_get_version_(), so version 0.0.0 is a failed read
  if (!this->dfu_get_version_() || !this->version_read_()) {
    if (++this->version_read_tries_ >= VERSION_READ_TRIES) {
      if (this->reset_done_) {
        this->failure_reason_ = LOG_STR("XMOS unresponsive");
#ifdef USE_VOICE_KIT_STATE_CALLBACK
        if (this->update_attempts_ > 0) {
          this->state_callback_.call(DFU_ERROR, this->bytes_written_ * 100.0f / this->firmware_bin_length_,
                                     UPDATE_READ_VERSION_ERROR);
        }
#endif
        this->mark_failed(this->failure_reason_);
        return;
      }
      ESP_LOGW(TAG, "XMOS unresponsive; resetting it");
      this->reset_done_ = true;
      this->version_read_tries_ = 0;
      this->reset_xmos_();
    }
    this->set_timeout(VERSION_READ_INTERVAL_MS, [this]() { this->read_version_(); });
    return;
  }
  this->version_read_tries_ = 0;
  if (!this->versions_match_() && this->firmware_bin_is_valid_()) {
    ESP_LOGW(TAG, "Expected XMOS version: %u.%u.%u; found: %u.%u.%u. Updating...", this->firmware_bin_version_major_,
             this->firmware_bin_version_minor_, this->firmware_bin_version_patch_, this->firmware_version_major_,
             this->firmware_version_minor_, this->firmware_version_patch_);
    this->start_dfu_update();
  } else {
#ifdef USE_VOICE_KIT_STATE_CALLBACK
    // An update attempt failed, and the chip has the expected version after the reset
    if (this->update_attempts_ > 0) {
      this->state_callback_.call(DFU_COMPLETE, 100.0f, UPDATE_OK);
    }
#endif
    this->update_attempts_ = 0;
    this->write_pipeline_stages();
  }
}

bool VoiceKit::retry_dfu_update_() {
  if (this->update_attempts_ >= DFU_MAX_ATTEMPTS) {
    return false;
  }
  ESP_LOGW(TAG, "Update attempt %u of %u failed: %s", this->update_attempts_, DFU_MAX_ATTEMPTS,
           LOG_STR_ARG(this->failure_reason_));
  // Only a reset brings the DFU state machine of the chip to idle from each of its states.
  // The version check then starts the update again at the first block.
  this->dfu_update_status_ = UPDATE_OK;
  this->reset_xmos_();
  this->set_timeout(VERSION_READ_INTERVAL_MS, [this]() { this->read_version_(); });
  return true;
}

void VoiceKit::dump_config() {
  ESP_LOGCONFIG(TAG, "Voice Kit:");
  LOG_I2C_DEVICE(this);
  LOG_PIN("  Reset Pin: ", this->reset_pin_);
  if (this->firmware_version_major_ || this->firmware_version_minor_ || this->firmware_version_patch_) {
    ESP_LOGCONFIG(TAG, "  XMOS firmware version: %u.%u.%u", this->firmware_version_major_,
                  this->firmware_version_minor_, this->firmware_version_patch_);
  }
}

void VoiceKit::loop() {
  switch (this->dfu_update_status_) {
    case UPDATE_IN_PROGRESS:
    case UPDATE_REBOOT_PENDING:
    case UPDATE_VERIFY_NEW_VERSION:
      this->dfu_update_status_ = this->dfu_update_send_block_();
      break;

    case UPDATE_COMMUNICATION_ERROR:
    case UPDATE_TIMEOUT:
    case UPDATE_BAD_STATE:
      if (this->retry_dfu_update_()) {
        break;
      }
      [[fallthrough]];
    // No retry: the chip answered with another version, and the same image would give it again
    case UPDATE_FAILED:
#ifdef USE_VOICE_KIT_STATE_CALLBACK
      this->state_callback_.call(DFU_ERROR, this->bytes_written_ * 100.0f / this->firmware_bin_length_,
                                 this->dfu_update_status_);
#endif
      this->mark_failed(this->failure_reason_);
      break;

    default:
      break;
  }

  this->update_aec_reference_gain_();
  this->update_aec_reference_channels_();
  this->update_mic_filter_();
}

bool VoiceKit::firmware_at_least_(uint8_t major, uint8_t minor, uint8_t patch) const {
  if (this->firmware_version_major_ != major) {
    return this->firmware_version_major_ > major;
  }
  if (this->firmware_version_minor_ != minor) {
    return this->firmware_version_minor_ > minor;
  }
  return this->firmware_version_patch_ >= patch;
}

float VoiceKit::aec_reference_gain_() {
  if (!this->aec_ref_gain_tracking_) {
    return 1.0f;
  }
#ifdef USE_AUDIO_DAC
  if (this->audio_dac_ != nullptr) {
    if (this->audio_dac_->is_muted()) {
      return 0.0f;
    }
    // The AIC3204 driver's mapping (esphome/components/aic3204, write_volume_()): digital volume
    // control codes -127..48 in 0.5 dB steps, i.e. -63.5..+24 dB, truncated toward zero.
    const int8_t dvc_min_byte = -127;
    const int8_t dvc_max_byte = 48;
    int8_t code = dvc_min_byte + (this->audio_dac_->volume() * (dvc_max_byte - dvc_min_byte));
    code = clamp<int8_t>(code, dvc_min_byte, dvc_max_byte);
    return powf(10.0f, code * 0.5f / 20.0f);
  }
#endif
  return 1.0f;
}

void VoiceKit::update_aec_reference_gain_() {
#ifdef USE_AUDIO_DAC
  // Without a DAC to follow, send nothing: the XMOS keeps its default gain of 1
  if (this->audio_dac_ == nullptr) {
    return;
  }
  // Only once the XMOS is up and configured; never during a firmware update
  if (!this->xmos_configured_ || this->dfu_update_status_ != UPDATE_OK || !this->firmware_at_least_(1, 3, 104)) {
    return;
  }
  // Only on a change, and after write_pipeline_stages() (boot or update), which clears aec_ref_gain_sent_
  const float gain = this->aec_reference_gain_();
  if (gain == this->aec_ref_gain_sent_) {
    return;
  }
  const uint32_t now = millis();
  if (this->aec_ref_gain_write_failed_ && now - this->aec_ref_gain_failed_ms_ < 1000) {
    return;  // retry a failed write once a second
  }
  uint8_t cmd[3 + sizeof(float)] = {CONFIGURATION_SERVICER_RESID, CONFIGURATION_SERVICER_RESID_AEC_REF_GAIN,
                                    sizeof(float)};
  std::memcpy(&cmd[3], &gain, sizeof(float));
  if (this->write(cmd, sizeof(cmd)) != i2c::ERROR_OK) {
    ESP_LOGW(TAG, "Failed to write the AEC reference gain");
    this->aec_ref_gain_write_failed_ = true;
    this->aec_ref_gain_failed_ms_ = now;
    return;
  }
  this->aec_ref_gain_write_failed_ = false;
  ESP_LOGD(TAG, "AEC reference gain: %.3f (%.1f dB)", gain, gain > 0 ? 20.0f * log10f(gain) : -INFINITY);
  this->aec_ref_gain_sent_ = gain;
#endif
}

void VoiceKit::update_aec_reference_channels_() {
  // Without the option, send nothing: the XMOS keeps its default of two channels
  if (!this->aec_ref_mono_.has_value()) {
    return;
  }
  // Only once the XMOS is up and configured; never during a firmware update
  if (!this->xmos_configured_ || this->dfu_update_status_ != UPDATE_OK || !this->firmware_at_least_(1, 4, 2)) {
    return;
  }
  // Only on a change, and after write_pipeline_stages() (boot or update), which clears aec_ref_channels_sent_
  const uint8_t channels = this->aec_ref_mono_.value() ? 1 : 2;
  if (channels == this->aec_ref_channels_sent_) {
    return;
  }
  const uint32_t now = millis();
  if (this->aec_ref_channels_write_failed_ && now - this->aec_ref_channels_failed_ms_ < 1000) {
    return;  // retry a failed write once a second
  }
  const uint8_t cmd[] = {CONFIGURATION_SERVICER_RESID, CONFIGURATION_SERVICER_RESID_AEC_REF_CHANNELS, 1, channels};
  if (this->write(cmd, sizeof(cmd)) != i2c::ERROR_OK) {
    ESP_LOGW(TAG, "Failed to write the AEC reference channels");
    this->aec_ref_channels_write_failed_ = true;
    this->aec_ref_channels_failed_ms_ = now;
    return;
  }
  this->aec_ref_channels_write_failed_ = false;
  this->aec_ref_channels_sent_ = channels;

  // The XMOS can acknowledge the I2C write even if its firmware lacks the command.
  const uint8_t req[] = {CONFIGURATION_SERVICER_RESID,
                         CONFIGURATION_SERVICER_RESID_AEC_REF_CHANNELS | CONFIGURATION_COMMAND_READ_BIT, 2};
  uint8_t resp[2];
  if (this->write(req, sizeof(req)) != i2c::ERROR_OK || this->read(resp, sizeof(resp)) != i2c::ERROR_OK ||
      resp[0] != CTRL_DONE || resp[1] != channels) {
    ESP_LOGW(TAG, "Could not confirm AEC reference channel count: %u", channels);
    return;
  }
  ESP_LOGD(TAG, "AEC reference channels: %u", channels);
}

void VoiceKit::update_mic_filter_() {
  // The filter is off when the XMOS starts, so only "on" needs a command
  if (!this->mic_filter_ || this->mic_filter_state_ == MIC_FILTER_UNAVAILABLE ||
      this->mic_filter_state_ == MIC_FILTER_ON) {
    return;
  }
  // Never during a firmware update
  if (this->dfu_update_status_ != UPDATE_OK) {
    return;
  }
  const uint32_t now = millis();
  if (this->mic_filter_failures_ && now - this->mic_filter_failed_ms_ < 1000) {
    return;  // try again once a second
  }

  if (this->mic_filter_state_ == MIC_FILTER_UNKNOWN) {
    // XMOS firmware without the filter answers the read with an error status
    const uint8_t filter_req[] = {CONFIGURATION_SERVICER_RESID,
                                  CONFIGURATION_SERVICER_RESID_MIC_FILTER | CONFIGURATION_COMMAND_READ_BIT, 2};
    uint8_t filter_resp[2];
    auto error_code = this->write(filter_req, sizeof(filter_req));
    if (error_code == i2c::ERROR_OK) {
      error_code = this->read(filter_resp, sizeof(filter_resp));
    }
    if (error_code != i2c::ERROR_OK) {
      // A failed transfer tells us nothing about filter support.
      this->mic_filter_failures_ = 1;
      this->mic_filter_failed_ms_ = now;
      return;
    }
    this->mic_filter_failures_ = 0;
    if (filter_resp[0] != CTRL_DONE) {
      ESP_LOGI(TAG, "Microphone filter not available");
      this->mic_filter_state_ = MIC_FILTER_UNAVAILABLE;
      return;
    }
    this->mic_filter_state_ = filter_resp[1] ? MIC_FILTER_ON : MIC_FILTER_OFF;
    return;
  }

  const uint8_t filter_set[] = {CONFIGURATION_SERVICER_RESID, CONFIGURATION_SERVICER_RESID_MIC_FILTER, 1, 1};
  if (this->write(filter_set, sizeof(filter_set)) == i2c::ERROR_OK) {
    this->mic_filter_state_ = MIC_FILTER_ON;
    this->mic_filter_failures_ = 0;
    ESP_LOGD(TAG, "Microphone filter: ON");
  } else if (++this->mic_filter_failures_ < 3) {
    this->mic_filter_failed_ms_ = now;
  } else {
    ESP_LOGW(TAG, "Failed to enable the microphone filter");
    this->mic_filter_state_ = MIC_FILTER_UNAVAILABLE;
    this->mic_filter_failures_ = 0;
  }
}

void VoiceKit::set_mic_filter_hold(bool hold) {
  // A hold has an effect only while the filter is on. A command has several end events: only the first one sends
  // the release.
  if (this->mic_filter_state_ != MIC_FILTER_ON || this->dfu_update_status_ != UPDATE_OK ||
      (!hold && !this->mic_filter_held_)) {
    return;
  }
  const uint8_t hold_set[] = {CONFIGURATION_SERVICER_RESID, CONFIGURATION_SERVICER_RESID_MIC_FILTER_HOLD, 1, hold};
  if (this->write(hold_set, sizeof(hold_set)) != i2c::ERROR_OK) {
    ESP_LOGW(TAG, "Failed to write the microphone filter hold");
    return;
  }
  this->mic_filter_held_ = hold;
  ESP_LOGD(TAG, "Microphone filter hold: %s", ONOFF(hold));
}

uint8_t VoiceKit::read_vnr() {
  const uint8_t vnr_req[] = {CONFIGURATION_SERVICER_RESID,
                             CONFIGURATION_SERVICER_RESID_VNR_VALUE | CONFIGURATION_COMMAND_READ_BIT, 2};
  uint8_t vnr_resp[2];

  auto error_code = this->write(vnr_req, sizeof(vnr_req));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGE(TAG, "Request status failed");
    return 0;
  }
  error_code = this->read(vnr_resp, sizeof(vnr_resp));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGE(TAG, "Failed to read VNR");
    return 0;
  }
  return vnr_resp[1];
}

PipelineStages VoiceKit::read_pipeline_stage(MicrophoneChannels channel) {
  uint8_t channel_register = CONFIGURATION_SERVICER_RESID_CHANNEL_0_PIPELINE_STAGE | CONFIGURATION_COMMAND_READ_BIT;
  if (channel == MICROPHONE_CHANNEL_1) {
    channel_register = CONFIGURATION_SERVICER_RESID_CHANNEL_1_PIPELINE_STAGE | CONFIGURATION_COMMAND_READ_BIT;
  }

  const uint8_t stage_req[] = {CONFIGURATION_SERVICER_RESID, channel_register, 2};

  uint8_t stage_resp[2];

  auto error_code = this->write(stage_req, sizeof(stage_req));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGE(TAG, "Failed to read stage");
  }
  error_code = this->read(stage_resp, sizeof(stage_resp));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGE(TAG, "Failed to read stage");
  }

  return static_cast<PipelineStages>(stage_resp[1]);
}

void VoiceKit::write_pipeline_stages() {
  // Write channel 0 stage
  uint8_t stage_set[] = {CONFIGURATION_SERVICER_RESID, CONFIGURATION_SERVICER_RESID_CHANNEL_0_PIPELINE_STAGE, 1,
                               this->channel_0_stage_};

  auto error_code = this->write(stage_set, sizeof(stage_set));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGE(TAG, "Failed to write channel 0 stage");
  }

  // Write channel 1 stage
  stage_set[1] = CONFIGURATION_SERVICER_RESID_CHANNEL_1_PIPELINE_STAGE;
  stage_set[3] = this->channel_1_stage_;

  error_code = this->write(stage_set, sizeof(stage_set));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGE(TAG, "Failed to write channel 1 stage");
  }

  // The XMOS starts at a reference gain of 1, so send ours again
  this->xmos_configured_ = true;
  this->aec_ref_gain_sent_ = -1.0f;
  // And at two reference channels
  this->aec_ref_channels_sent_ = 0;
  // The XMOS is up, after a boot or an update: ask it for the filter, which starts off and with no hold
  this->mic_filter_state_ = MIC_FILTER_UNKNOWN;
  this->mic_filter_failures_ = 0;
  this->mic_filter_held_ = false;
}

void VoiceKit::start_dfu_update() {
  if (this->firmware_bin_ == nullptr || !this->firmware_bin_length_) {
    ESP_LOGE(TAG, "Firmware invalid");
    return;
  }

  ESP_LOGI(TAG, "Starting update from %u.%u.%u...", this->firmware_version_major_, this->firmware_version_minor_,
           this->firmware_version_patch_);
#ifdef USE_VOICE_KIT_STATE_CALLBACK
  this->state_callback_.call(DFU_START, 0, UPDATE_OK);
#endif

  this->update_attempts_++;
  if (!this->dfu_set_alternate_()) {
    ESP_LOGE(TAG, "Set alternate request failed");
    this->failure_reason_ = LOG_STR("XMOS update: set alternate command failed");
    this->dfu_update_status_ = UPDATE_COMMUNICATION_ERROR;
    return;
  }

  this->bytes_written_ = 0;
  this->last_progress_ = 0;
  this->last_ready_ = millis();
  this->update_start_time_ = millis();
  this->dfu_update_status_ = this->dfu_update_send_block_();
}

VoiceKitUpdaterStatus VoiceKit::dfu_update_send_block_() {
  i2c::ErrorCode error_code = i2c::NO_ERROR;
  uint8_t dfu_dnload_req[MAX_XFER + 6] = {240, 1, 130,  // resid, cmd_id, payload length,
                                          0, 0};        // additional payload length (set below)
                                                        // followed by payload data with null terminator
  if (this->dfu_update_status_ != UPDATE_VERIFY_NEW_VERSION && millis() > this->last_ready_ + DFU_TIMEOUT_MS) {
    ESP_LOGE(TAG, "DFU timed out (state %u, status %u)", this->dfu_state_, this->dfu_status_);
    this->failure_reason_ = LOG_STR("XMOS update: timeout");
    return UPDATE_TIMEOUT;
  }

  if (this->bytes_written_ < this->firmware_bin_length_) {
    if (!this->dfu_check_if_ready_()) {
      return UPDATE_IN_PROGRESS;
    }

    // read a maximum of MAX_XFER bytes into buffer (real read size is returned)
    auto bufsize = this->load_buf_(&dfu_dnload_req[5], MAX_XFER, this->bytes_written_);
    ESP_LOGVV(TAG, "size = %u, bytes written = %u, bufsize = %u", this->firmware_bin_length_, this->bytes_written_,
              bufsize);

    if (bufsize > 0 && bufsize <= MAX_XFER) {
      // write bytes to XMOS
      dfu_dnload_req[3] = (uint8_t) bufsize;
      error_code = this->write(dfu_dnload_req, sizeof(dfu_dnload_req) - 1);
      if (error_code != i2c::ERROR_OK) {
        ESP_LOGE(TAG, "DFU download request failed");
        this->failure_reason_ = LOG_STR("XMOS update: I2C write of a block failed");
        return UPDATE_COMMUNICATION_ERROR;
      }
      this->bytes_written_ += bufsize;
    }

    uint32_t now = millis();
    if ((now - this->last_progress_ > 1000) or (this->bytes_written_ == this->firmware_bin_length_)) {
      this->last_progress_ = now;
      float percentage = this->bytes_written_ * 100.0f / this->firmware_bin_length_;
      ESP_LOGD(TAG, "Progress: %0.1f%%", percentage);
#ifdef USE_VOICE_KIT_STATE_CALLBACK
      this->state_callback_.call(DFU_IN_PROGRESS, percentage, UPDATE_IN_PROGRESS);
#endif
    }
    return UPDATE_IN_PROGRESS;
  } else {  // writing the main payload is done; work out what to do next
    switch (this->dfu_update_status_) {
      case UPDATE_IN_PROGRESS:
        if (!this->dfu_check_if_ready_()) {
          return UPDATE_IN_PROGRESS;
        }
        memset(&dfu_dnload_req[3], 0, MAX_XFER + 2);
        // send empty download request to conclude DFU download
        error_code = this->write(dfu_dnload_req, sizeof(dfu_dnload_req) - 1);
        if (error_code != i2c::ERROR_OK) {
          ESP_LOGE(TAG, "Final DFU download request failed");
          this->failure_reason_ = LOG_STR("XMOS update: I2C write of the last block failed");
          return UPDATE_COMMUNICATION_ERROR;
        }
        return UPDATE_REBOOT_PENDING;

      case UPDATE_REBOOT_PENDING:
        if (!this->dfu_check_if_ready_()) {
          return UPDATE_REBOOT_PENDING;
        }
        ESP_LOGI(TAG, "Done in %.0f seconds -- rebooting XMOS SoC...",
                 float(millis() - this->update_start_time_) / 1000);
        if (!this->dfu_reboot_()) {
          this->failure_reason_ = LOG_STR("XMOS update: reboot command failed");
          return UPDATE_COMMUNICATION_ERROR;
        }
        this->last_progress_ = millis();
        return UPDATE_VERIFY_NEW_VERSION;

      case UPDATE_VERIFY_NEW_VERSION:
        if (millis() > this->last_progress_ + 200) {
          this->last_progress_ = millis();
          if (!this->dfu_get_version_() || !this->version_read_()) {
            return this->dfu_wait_for_new_version_(LOG_STR("XMOS update: timeout after reboot"), UPDATE_TIMEOUT);
          }
        } else {
          return UPDATE_VERIFY_NEW_VERSION;
        }
        if (!this->versions_match_()) {
          return this->dfu_wait_for_new_version_(LOG_STR("XMOS update: unexpected version after reboot"),
                                                 UPDATE_FAILED);
        }
        ESP_LOGI(TAG, "Update complete");
        this->update_attempts_ = 0;
#ifdef USE_VOICE_KIT_STATE_CALLBACK
        this->state_callback_.call(DFU_COMPLETE, 100.0f, UPDATE_OK);
#endif
        this->write_pipeline_stages();
        return UPDATE_OK;

      default:
        ESP_LOGW(TAG, "Unknown state");
        return UPDATE_BAD_STATE;
    }
  }
  return UPDATE_BAD_STATE;
}

VoiceKitUpdaterStatus VoiceKit::dfu_wait_for_new_version_(const LogString *reason,
                                                          VoiceKitUpdaterStatus failed_status) {
  // The last ready state is from just before the reboot command
  if (millis() - this->last_ready_ < DFU_REBOOT_TIMEOUT_MS) {
    return UPDATE_VERIFY_NEW_VERSION;
  }
  ESP_LOGE(TAG, "Update failed");
  this->failure_reason_ = reason;
  return failed_status;
}

uint32_t VoiceKit::load_buf_(uint8_t *buf, const uint8_t max_len, const uint32_t offset) {
  if (offset >= this->firmware_bin_length_) {
    ESP_LOGE(TAG, "Invalid offset");
    return 0;
  }

  uint32_t buf_len = this->firmware_bin_length_ - offset;
  if (buf_len > max_len) {
    buf_len = max_len;
  }

  memcpy(buf, &this->firmware_bin_[offset], buf_len);
  return buf_len;
}

bool VoiceKit::version_read_() {
  return this->firmware_version_major_ || this->firmware_version_minor_ || this->firmware_version_patch_;
}

bool VoiceKit::versions_match_() {
  return this->firmware_bin_version_major_ == this->firmware_version_major_ &&
         this->firmware_bin_version_minor_ == this->firmware_version_minor_ &&
         this->firmware_bin_version_patch_ == this->firmware_version_patch_;
}

bool VoiceKit::dfu_get_status_() {
  const uint8_t status_req[] = {DFU_CONTROLLER_SERVICER_RESID,
                                DFU_CONTROLLER_SERVICER_RESID_DFU_GETSTATUS | DFU_COMMAND_READ_BIT, 6};
  uint8_t status_resp[6];

  auto error_code = this->write(status_req, sizeof(status_req));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGE(TAG, "Request status failed");
    return false;
  }

  error_code = this->read(status_resp, sizeof(status_resp));
  if (error_code != i2c::ERROR_OK || status_resp[0] != CTRL_DONE) {
    ESP_LOGE(TAG, "Read status failed");
    return false;
  }
  this->status_last_read_ms_ = millis();
  this->dfu_status_next_req_delay_ = encode_uint24(status_resp[4], status_resp[3], status_resp[2]);
  this->dfu_state_ = status_resp[5];
  this->dfu_status_ = status_resp[1];
  ESP_LOGVV(TAG, "status_resp: %u %u - %ums", status_resp[1], status_resp[5], this->dfu_status_next_req_delay_);
  return true;
}

bool VoiceKit::dfu_get_version_() {
  const uint8_t version_req[] = {DFU_CONTROLLER_SERVICER_RESID,
                                 DFU_CONTROLLER_SERVICER_RESID_DFU_GETVERSION | DFU_COMMAND_READ_BIT, 4};
  uint8_t version_resp[4];

  auto error_code = this->write(version_req, sizeof(version_req));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGW(TAG, "Request version failed");
    return false;
  }

  error_code = this->read(version_resp, sizeof(version_resp));
  if (error_code != i2c::ERROR_OK || version_resp[0] != CTRL_DONE) {
    ESP_LOGW(TAG, "Read version failed");
    return false;
  }

  ESP_LOGI(TAG, "DFU version: %u.%u.%u", version_resp[1], version_resp[2], version_resp[3]);
  this->firmware_version_major_ = version_resp[1];
  this->firmware_version_minor_ = version_resp[2];
  this->firmware_version_patch_ = version_resp[3];

  return true;
}

bool VoiceKit::dfu_reboot_() {
  const uint8_t reboot_req[] = {DFU_CONTROLLER_SERVICER_RESID, DFU_CONTROLLER_SERVICER_RESID_DFU_REBOOT, 1, 0};

  auto error_code = this->write(reboot_req, sizeof(reboot_req));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGE(TAG, "Reboot request failed");
    return false;
  }
  return true;
}

bool VoiceKit::dfu_set_alternate_() {
  const uint8_t setalternate_req[] = {DFU_CONTROLLER_SERVICER_RESID, DFU_CONTROLLER_SERVICER_RESID_DFU_SETALTERNATE, 1,
                                      DFU_INT_ALTERNATE_UPGRADE};  // resid, cmd_id, payload length, payload data

  auto error_code = this->write(setalternate_req, sizeof(setalternate_req));
  if (error_code != i2c::ERROR_OK) {
    ESP_LOGE(TAG, "SetAlternate request failed");
    return false;
  }
  return true;
}

bool VoiceKit::dfu_check_if_ready_() {
  // millis() counts whole milliseconds. One more than the delay that the chip asked for makes sure that the full
  // delay has passed: the chip goes to its error state on an early status request.
  if (millis() - this->status_last_read_ms_ > this->dfu_status_next_req_delay_) {
    if (!this->dfu_get_status_()) {
      return false;
    }
    ESP_LOGVV(TAG, "DFU state: %u, status: %u, delay: %" PRIu32, this->dfu_state_, this->dfu_status_,
              this->dfu_status_next_req_delay_);

    if ((this->dfu_state_ == DFU_INT_DFU_IDLE) || (this->dfu_state_ == DFU_INT_DFU_DNLOAD_IDLE) ||
        (this->dfu_state_ == DFU_INT_DFU_MANIFEST_WAIT_RESET)) {
      this->last_ready_ = millis();
      return true;
    }
  }
  return false;
}

}  // namespace voice_kit
}  // namespace esphome
