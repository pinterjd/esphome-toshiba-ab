// Detection of a wired remote's field-setting session (RBC-AWSU52 "field
// menu") on u-series VRF buses, and the guard that keeps the board quiet
// while one runs. Normal/HM only; detection only: the board never sends a
// setting-mode, DN-read or DN-write frame itself.
#include "toshiba_ab.h"
#include "esphome/core/log.h"

namespace esphome {
namespace toshiba_ab {

static const char *const TAG = "tcc_link.climate";

static constexpr uint32_t SETTING_SESSION_TIMEOUT_MS = 30UL * 60UL * 1000UL;     // in session, no exit marker
static constexpr uint32_t SETTING_A3_SESSION_TIMEOUT_MS = 5UL * 60UL * 1000UL;   // entered on A3 alone
static constexpr uint32_t SETTING_EXIT_STATUS_TIMEOUT_MS = 3UL * 60UL * 1000UL;  // exit marker, no status
static constexpr uint32_t SETTING_A3_ENTRY_COOLDOWN_MS = 10UL * 60UL * 1000UL;   // after a session cleared
static constexpr uint32_t MONITOR_BUSY_BACKOFF_MS = 60000;                       // after an A3 reply

static const char *setting_guard_state_name(uint8_t state) {
  switch (state) {
    case 1:
      return "in session";
    case 2:
      return "exit marker seen";
    case 3:
      return "settling";
    default:
      return "idle";
  }
}

bool ToshibaAbClimate::setting_guard_applies_() const {
  const FrameFormat format = this->data_reader.frame_format();
  return format == FrameFormat::NORMAL || format == FrameFormat::HM;
}

bool ToshibaAbClimate::monitor_busy_active_(uint32_t now) const {
  return this->monitor_busy_ && now - this->monitor_busy_since_ms_ < MONITOR_BUSY_BACKOFF_MS;
}

void ToshibaAbClimate::publish_setting_mode_(bool active) {
  if (this->setting_mode_binary_sensor_ != nullptr)
    this->setting_mode_binary_sensor_->publish_state(active);
}

// Session evidence from a frame (any source, before normal dispatch). The
// tail after opcode2 starts at data[2] in both framings: HM-converted frames
// carry opcode2 at data[0] and a pad at data[1], classic frames a mode byte
// at data[0] and opcode2 at data[1].
void __attribute__((noinline)) ToshibaAbClimate::observe_setting_session_(const DataFrame *frame) {
  if (!this->setting_guard_applies_() || frame->data_length < 2)
    return;
  const bool from_master = frame->source == this->master_address_;
  const uint8_t op2 = frame->is_hm_wrapped() ? frame->data[0] : frame->data[1];
  const uint8_t *tail = frame->data + 2;
  const uint8_t tail_len = frame->data_length - 2;
  switch (frame->opcode1) {
    case OPCODE_PING:  // 10/61 enter, 10/62 exit (broadcast to 0xFE)
      if (frame->dest != 0xFE)
        return;
      if (op2 == 0x61 && !from_master) {
        this->setting_guard_enter_("10/61 from remote");
      } else if (op2 == 0x62) {
        this->setting_guard_exit_marker_(from_master ? "10/62 from master" : "10/62 from remote");
      }
      return;
    case 0x12:  // 12 .. EF 00 61|64: session setup
      if (!from_master && tail_len >= 4 && tail[1] == 0xEF && (tail[3] == 0x61 || tail[3] == 0x64))
        this->setting_guard_enter_(tail[3] == 0x61 ? "12/61 from remote" : "12/64 from remote");
      return;
    case OPCODE_SENSOR_QUERY:  // "waiting": 17 .. EF 00 14 F5 with a countdown in place of opcode2 0x80
      if (!from_master && op2 != 0x80 && tail_len >= 5 && tail[1] == 0xEF && tail[3] == 0x14 && tail[4] == 0xF5)
        this->setting_guard_enter_("17 waiting from remote");
      return;
    case 0x13:  // 13/80 .. EF 00 64 01: confirm
      if (!from_master && op2 == 0x80 && tail_len >= 5 && tail[1] == 0xEF && tail[3] == 0x64 && tail[4] == 0x01)
        this->setting_guard_enter_("13/64 confirm from remote");
      return;
    case OPCODE_STATUS:
    case OPCODE_EXTENDED_STATUS:
      if (from_master && frame->size() > status_marker_offset(frame) && frame->raw[status_marker_offset(frame)] == 0x81)
        this->setting_guard_status_seen_();
      return;
    default:
      return;
  }
}

void ToshibaAbClimate::setting_guard_enter_(const char *trigger) {
  const uint32_t now = millis();
  if (this->setting_guard_ == SettingGuard::IN_SESSION) {
    this->setting_guard_a3_only_ = false;  // Real session evidence.
    return;
  }
  if (this->setting_guard_ == SettingGuard::IDLE) {
    this->setting_guard_since_ms_ = now;
    ESP_LOGI(TAG, "Setting mode started (%s): monitor queries, temperature reports and commands are held", trigger);
    this->publish_setting_mode_(true);
  } else {
    ESP_LOGI(TAG, "Setting mode re-entered (%s) while %s", trigger,
             setting_guard_state_name(static_cast<uint8_t>(this->setting_guard_)));
  }
  this->setting_guard_ = SettingGuard::IN_SESSION;
  this->setting_guard_phase_ms_ = now;
  this->setting_guard_a3_only_ = false;
}

void ToshibaAbClimate::setting_guard_exit_marker_(const char *source) {
  const uint32_t now = millis();
  if (this->setting_guard_ == SettingGuard::IDLE) {
    // A bus that never sees the enter frames (the wall head's) learns of
    // the session only here.
    this->setting_guard_since_ms_ = now;
    ESP_LOGI(TAG, "Setting mode started (%s; no enter frames seen on this bus)", source);
    this->publish_setting_mode_(true);
  } else if (this->setting_guard_ == SettingGuard::IN_SESSION) {
    ESP_LOGI(TAG, "Setting mode exit marker (%s); waiting for status", source);
  } else {
    ESP_LOGV(TAG, "Setting mode exit marker repeated (%s)", source);
  }
  if (this->setting_guard_ != SettingGuard::EXITED)
    this->setting_guard_phase_ms_ = now;
  this->setting_guard_ = SettingGuard::EXITED;
  this->setting_guard_a3_only_ = false;
}

void ToshibaAbClimate::setting_guard_status_seen_() {
  if (this->setting_guard_ != SettingGuard::EXITED)
    return;
  this->setting_guard_ = SettingGuard::SETTLING;
  this->setting_guard_phase_ms_ = millis();
  ESP_LOGI(TAG, "Setting mode: status after exit; settling for %us", this->setting_mode_settle_ms_ / 1000);
}

void ToshibaAbClimate::setting_guard_tick_(uint32_t now) {
  const uint32_t phase = now - this->setting_guard_phase_ms_;
  switch (this->setting_guard_) {
    case SettingGuard::IN_SESSION: {
      const uint32_t limit = this->setting_guard_a3_only_ ? SETTING_A3_SESSION_TIMEOUT_MS : SETTING_SESSION_TIMEOUT_MS;
      if (now - this->setting_guard_since_ms_ >= limit) {
        ESP_LOGW(TAG, "Setting mode: no exit marker after %u min; resuming", static_cast<unsigned>(limit / 60000));
        this->setting_guard_clear_(now, false);
      }
      break;
    }
    case SettingGuard::EXITED:
      if (phase >= SETTING_EXIT_STATUS_TIMEOUT_MS) {
        ESP_LOGW(TAG, "Setting mode: no status %u min after the exit marker; resuming",
                 static_cast<unsigned>(SETTING_EXIT_STATUS_TIMEOUT_MS / 60000));
        this->setting_guard_clear_(now, false);
      }
      break;
    case SettingGuard::SETTLING:
      if (phase >= this->setting_mode_settle_ms_)
        this->setting_guard_clear_(now, true);
      break;
    default:
      break;
  }
}

void ToshibaAbClimate::setting_guard_clear_(uint32_t now, bool settled) {
  if (settled)
    ESP_LOGI(TAG, "Setting mode cleared after %us",
             static_cast<unsigned>((now - this->setting_guard_since_ms_) / 1000));
  this->setting_guard_ = SettingGuard::IDLE;
  this->setting_guard_a3_only_ = false;
  this->setting_guard_cleared_ms_ = now;
  this->setting_guard_ever_cleared_ = true;
  this->publish_setting_mode_(false);
}

// An A3 reply to the board's own query: the unit is busy. Nothing is
// published or counted; all monitor polling pauses for 60 s. With no
// session cleared in the last 10 minutes it also starts the guard, which
// then needs an exit marker or times out after 5 minutes.
void ToshibaAbClimate::note_monitor_busy_(uint8_t id) {
  const uint32_t now = millis();
  this->monitor_busy_ = true;
  this->monitor_busy_since_ms_ = now;
  ESP_LOGD(TAG, "0x1A: sensor id=0x%02X busy (A3); monitor polling paused for %us", id,
           static_cast<unsigned>(MONITOR_BUSY_BACKOFF_MS / 1000));
  if (this->setting_guard_ == SettingGuard::IDLE &&
      (!this->setting_guard_ever_cleared_ || now - this->setting_guard_cleared_ms_ >= SETTING_A3_ENTRY_COOLDOWN_MS)) {
    this->setting_guard_enter_("A3 busy reply to own query");
    this->setting_guard_a3_only_ = true;
  }
}

}  // namespace toshiba_ab
}  // namespace esphome
