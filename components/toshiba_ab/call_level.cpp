// Call level: asks the indoor unit how hard it is calling for heat or cooling
// (0-15, 0 = not calling), Normal/HM only. The question is a read
// (15 .. E8 00 01 00 94), sent in the transmit framing. The answer does not say which question it belongs to,
// so it is taken only while this one is outstanding.
#include "toshiba_ab.h"
#include "esphome/core/log.h"

#ifdef USE_TOSHIBA_AB_CALL_LEVEL

#include <cmath>

namespace esphome {
namespace toshiba_ab {

static const char *const TAG = "tcc_link.climate";

static constexpr uint32_t CALL_LEVEL_REPLY_TIMEOUT_MS = 5000;
static constexpr uint8_t CALL_LEVEL_MAX_SILENT = 3;
// Blocked (read-only, unregistered, ...) for more than this many intervals: unknown.
static constexpr uint32_t CALL_LEVEL_STALE_INTERVALS = 3;
static constexpr uint8_t CALL_LEVEL_MAX = 15;

bool ToshibaAbClimate::call_level_blocked_() const {
  const FrameFormat format = this->data_reader.frame_format();
  // frame_format: auto counts as neither until the bus has been identified.
  if (!this->frame_format_confirmed_ || (format != FrameFormat::NORMAL && format != FrameFormat::HM))
    return true;
#ifdef USE_TOSHIBA_AB_MONITOR_SCAN
  if (this->scan_.active)
    return true;
#endif
  return this->read_only_ || this->awaiting_registration_() || !this->remote_address_available_ ||
         this->setting_guard_active_();
}

void ToshibaAbClimate::call_level_unknown_() {
  if (!std::isnan(this->call_level_sensor_->state))
    this->call_level_sensor_->publish_state(NAN);
}

// Every second: the answer timeout, and how long asking has been blocked.
void ToshibaAbClimate::call_level_tick_(uint32_t now) {
  if (this->call_level_sensor_ == nullptr)
    return;
  if (this->call_level_blocked_()) {
    this->call_level_outstanding_ = false;  // not counted as unanswered
    if (!this->call_level_is_blocked_) {
      this->call_level_is_blocked_ = true;
      this->call_level_blocked_ms_ = now;
    } else if (now - this->call_level_blocked_ms_ > CALL_LEVEL_STALE_INTERVALS * this->call_level_interval_ms_) {
      this->call_level_unknown_();
    }
    return;
  }
  this->call_level_is_blocked_ = false;
  if (this->call_level_outstanding_ && now - this->call_level_asked_ms_ >= CALL_LEVEL_REPLY_TIMEOUT_MS) {
    this->call_level_outstanding_ = false;
    if (this->call_level_silent_ < CALL_LEVEL_MAX_SILENT)
      this->call_level_silent_++;
    ESP_LOGV(TAG, "Call level: no answer");
    if (this->call_level_silent_ == CALL_LEVEL_MAX_SILENT)
      this->call_level_unknown_();
  }
}

// Called while the bus is free. True if the question is now the only queued
// frame: the caller sends it in the same pass, so no command can end up behind it.
bool ToshibaAbClimate::call_level_send_(uint32_t now) {
  if (this->call_level_sensor_ == nullptr || this->call_level_blocked_())
    return false;
  const uint32_t interval = this->call_level_refused_ >= MONITOR_BACKOFF_MISSES ? MONITOR_BACKOFF_INTERVAL_MS
                                                                                : this->call_level_interval_ms_;
  if (this->call_level_started_ && now - this->call_level_asked_ms_ < interval)
    return false;
  this->call_level_started_ = true;
  this->call_level_asked_ms_ = now;
  // A command is waiting or awaits its ACK: skip this round.
  if (!this->write_queue_.empty() || !this->raw_write_queue_.empty() || this->last_unconfirmed_command_.has_value() ||
      this->restore_in_flight_)
    return false;
  this->send_read_block(0xE8, 0x0001, 0x0094);
  this->call_level_outstanding_ = !this->write_queue_.empty();
  return this->call_level_outstanding_;
}

// An 18 frame from the master.
void ToshibaAbClimate::call_level_reply_(const DataFrame *frame) {
  if (!this->call_level_outstanding_ || this->call_level_blocked_() || frame->dest != this->remote_address_ ||
      millis() - this->call_level_asked_ms_ >= CALL_LEVEL_REPLY_TIMEOUT_MS ||
      frame->data_length < 4 || frame->data[0] != this->command_mode_write_)
    return;
  const uint8_t *data = frame->data;
  if (frame->data_length == 6 && data[1] == 0xE8 && data[2] == 0x00 && data[3] == 0x01 && data[4] == 0x00) {
    if (data[5] > CALL_LEVEL_MAX) {
      // Ignored: the question stays outstanding and times out.
      if (!this->call_level_warned_) {
        this->call_level_warned_ = true;
        ESP_LOGW(TAG, "Call level %u is above %u; ignored", data[5], CALL_LEVEL_MAX);
      }
      return;
    }
    this->call_level_refused_ = 0;
    this->call_level_sensor_->publish_state(data[5]);
  } else if (frame->data_length == 4 && data[2] == 0x00 && data[3] == 0xE8 && data[1] == 0xA3) {
    ESP_LOGV(TAG, "Call level: unit busy");
  } else if (frame->data_length == 4 && data[2] == 0x00 && data[3] == 0xE8 && data[1] == 0xA2) {
    if (this->call_level_refused_ < MONITOR_BACKOFF_MISSES &&
        ++this->call_level_refused_ == MONITOR_BACKOFF_MISSES) {
      ESP_LOGI(TAG, "Call level not available (%u times); asking every %u min", MONITOR_BACKOFF_MISSES,
               static_cast<unsigned>(MONITOR_BACKOFF_INTERVAL_MS / 60000));
      this->call_level_unknown_();
    }
  } else {
    return;
  }
  this->call_level_outstanding_ = false;
  this->call_level_silent_ = 0;
}

}  // namespace toshiba_ab
}  // namespace esphome

#endif  // USE_TOSHIBA_AB_CALL_LEVEL
