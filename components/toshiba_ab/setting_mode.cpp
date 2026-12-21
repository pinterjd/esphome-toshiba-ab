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
static constexpr uint32_t SETTING_EXIT_REPORT_RETRY_MS = 20000;                  // no status after the exit report
static constexpr uint32_t MONITOR_BUSY_BACKOFF_MS = 60000;                       // after an A3 reply
static constexpr uint32_t RESTORE_CONFIRM_MS = 30000;                            // ACK and status power 1
static constexpr uint32_t HINT_STALE_MS = 60000;                                 // no hint update
static constexpr uint32_t HINT_OFF_GRACE_MS = 10000;        // unit stopped just before the hint arrived
static constexpr uint32_t COMMANDED_OFF_MARGIN_MS = 60000;  // command precedes the status change
static constexpr uint8_t OPCODE2_POWER = 0x41;

static const char *restore_reason_name(uint8_t reason) {
  switch (reason) {
    case 1:
      return "hint snapshot";
    case 2:
      return "inferred from uncommanded off";
    default:
      return "snapshot";
  }
}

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
  this->observe_power_(frame, from_master);
  switch (frame->opcode1) {
    case 0x95:  // master re-init after a session
    case 0x98:
      if (from_master && this->setting_guard_active_())
        this->local_exit_seen_ = true;
      return;
    case OPCODE_PING:  // 10/61 enter, 10/62 exit (broadcast to 0xFE)
      if (frame->dest != 0xFE)
        return;
      if (op2 == 0x61 && !from_master) {
        this->setting_session_seen_ = true;
        this->setting_guard_enter_("10/61 from remote");
      } else if (op2 == 0x62) {
        this->setting_session_seen_ = true;
        this->setting_guard_exit_marker_(from_master ? "10/62 from master" : "10/62 from remote");
        this->local_exit_seen_ = true;
      }
      return;
    case 0x12:  // 12 .. EF 00 61|64: session setup
      if (!from_master && tail_len >= 4 && tail[1] == 0xEF && (tail[3] == 0x61 || tail[3] == 0x64)) {
        this->setting_session_seen_ = true;
        this->setting_guard_enter_(tail[3] == 0x61 ? "12/61 from remote" : "12/64 from remote");
      }
      return;
    case OPCODE_SENSOR_QUERY:  // "waiting": 17 .. EF 00 14 F5 with a countdown in place of opcode2 0x80
      if (!from_master && op2 != 0x80 && tail_len >= 5 && tail[1] == 0xEF && tail[3] == 0x14 && tail[4] == 0xF5) {
        this->setting_session_seen_ = true;
        this->setting_guard_enter_("17 waiting from remote");
      }
      return;
    case 0x13:  // 13/80 .. EF 00 64 01: confirm
      if (!from_master && op2 == 0x80 && tail_len >= 5 && tail[1] == 0xEF && tail[3] == 0x64 && tail[4] == 0x01) {
        this->setting_session_seen_ = true;
        this->setting_guard_enter_("13/64 confirm from remote");
      }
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
#ifdef USE_TOSHIBA_AB_MONITOR_SCAN
  this->monitor_scan_abort_("setting mode");  // never resumes by itself
#endif
  const uint32_t now = millis();
  if (this->setting_guard_ == SettingGuard::IN_SESSION) {
    this->setting_guard_a3_only_ = false;  // Real session evidence.
    return;
  }
  if (this->setting_guard_ == SettingGuard::IDLE) {
    this->setting_guard_since_ms_ = now;
    this->local_exit_seen_ = false;
    ESP_LOGI(TAG, "Setting mode started (%s): monitor queries, temperature reports and commands are held", trigger);
    this->publish_setting_mode_(true);
    this->take_power_snapshot_(RestoreReason::SNAPSHOT, now);
  } else {
    ESP_LOGI(TAG, "Setting mode re-entered (%s) while %s", trigger,
             setting_guard_state_name(static_cast<uint8_t>(this->setting_guard_)));
  }
  this->setting_guard_ = SettingGuard::IN_SESSION;
  this->setting_guard_phase_ms_ = now;
  this->setting_guard_a3_only_ = false;
}

void ToshibaAbClimate::setting_guard_exit_marker_(const char *source) {
#ifdef USE_TOSHIBA_AB_MONITOR_SCAN
  this->monitor_scan_abort_("setting mode");
#endif
  const uint32_t now = millis();
  if (this->setting_guard_ == SettingGuard::IDLE) {
    // A bus that never sees the enter frames (the wall head's) learns of
    // the session only here.
    this->setting_guard_since_ms_ = now;
    this->local_exit_seen_ = false;
    ESP_LOGI(TAG, "Setting mode started (%s; no enter frames seen on this bus)", source);
    this->publish_setting_mode_(true);
    this->infer_power_snapshot_(now);
  } else if (this->setting_guard_ == SettingGuard::IN_SESSION) {
    ESP_LOGI(TAG, "Setting mode exit marker (%s); waiting for status", source);
  } else {
    ESP_LOGV(TAG, "Setting mode exit marker repeated (%s)", source);
  }
  const bool first_exit = this->setting_guard_ != SettingGuard::EXITED;
  if (first_exit)
    this->setting_guard_phase_ms_ = now;
  this->setting_guard_ = SettingGuard::EXITED;
  this->setting_guard_a3_only_ = false;
  if (first_exit) {
    // A header remote's status is the master's reply to its own 0x55 report,
    // which the session held: send one now (no-op on boards that send none).
    this->exit_report_retry_ = true;
    this->send_regular_remote_temperature_();
  }
}

void ToshibaAbClimate::setting_guard_status_seen_() {
  if (this->setting_guard_ != SettingGuard::EXITED)
    return;
  this->setting_guard_ = SettingGuard::SETTLING;
  this->setting_guard_phase_ms_ = millis();
  this->exit_report_retry_ = false;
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
      if (this->exit_report_retry_ && phase >= SETTING_EXIT_REPORT_RETRY_MS) {
        this->exit_report_retry_ = false;
        ESP_LOGD(TAG, "Setting mode: no status %us after the exit marker; sending another temperature report",
                 static_cast<unsigned>(SETTING_EXIT_REPORT_RETRY_MS / 1000));
        this->send_regular_remote_temperature_();
      }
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
  this->exit_report_retry_ = false;
  this->setting_guard_a3_only_ = false;
  this->setting_guard_cleared_ms_ = now;
  this->setting_guard_ever_cleared_ = true;
  this->publish_setting_mode_(false);
  this->finish_setting_session_(now, settled);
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
  if (this->setting_guard_ == SettingGuard::IDLE && this->setting_session_seen_ &&
      (!this->setting_guard_ever_cleared_ || now - this->setting_guard_cleared_ms_ >= SETTING_A3_ENTRY_COOLDOWN_MS)) {
    this->setting_guard_enter_("A3 busy reply to own query");
    this->setting_guard_a3_only_ = true;
  }
}

// ---------------------------------------------------------------------------
// Power restore. A session turns every indoor unit off; they come back off.
// The board turns its own unit back on (power only) after the guard clears,
// when the unit was on before the session.
// ---------------------------------------------------------------------------

// Power from the master's status, and 0x41 power commands from any remote.
void ToshibaAbClimate::observe_power_(const DataFrame *frame, bool from_master) {
  const uint32_t now = millis();
  if (from_master && (frame->opcode1 == OPCODE_STATUS || frame->opcode1 == OPCODE_EXTENDED_STATUS)) {
    const uint8_t marker = status_marker_offset(frame);
    if (frame->size() <= marker || frame->raw[marker] != 0x81 || frame->data_length <= STATUS_DATA_MODEPOWER_BYTE)
      return;
    const bool on = (frame->data[STATUS_DATA_MODEPOWER_BYTE] & STATUS_DATA_POWER_MASK) != 0;
    if (this->unit_power_known_ && this->unit_power_on_ && !on) {
      this->unit_off_seen_ = true;
      this->unit_off_ms_ = now;
    }
    this->unit_power_known_ = true;
    this->unit_power_on_ = on;
    if (on && this->restore_in_flight_) {
      // The unit is on: done, even if its ACK was missed.
      ESP_LOGI(TAG, "Power restore confirmed%s", this->restore_acked_ ? "" : " (no ACK seen)");
      this->restore_reentered_ = false;
      this->restore_in_flight_ = false;
      this->restore_pending_ = false;
      this->snapshot_valid_ = false;
    }
    return;
  }
  // Remote power command: HM 11 41 00 0x (opcode2 at data[0]); classic
  // 11 08 41 0x (opcode2 at data[1]). Power is bit 0 of data[2].
  if (frame->opcode1 != OPCODE_PARAMETER || from_master || frame->source < 0x40 || frame->source > 0x4F ||
      frame->data_length < 3)
    return;
  const uint8_t op2 = frame->is_hm_wrapped() ? frame->data[0] : frame->data[1];
  if (op2 != OPCODE2_POWER)
    return;
  if ((frame->data[2] & 0x01) == 0) {
    this->commanded_off_seen_ = true;
    this->commanded_off_ms_ = now;
  }
  // The board's own commands echo back; only another remote's cancels.
  if (frame->source != this->remote_address_)
    this->cancel_power_restore_("power command from another remote");
}

// At guard entry from enter frames or a hint: the unit's power now. Kept
// across back-to-back sessions until the guard fully clears.
void ToshibaAbClimate::take_power_snapshot_(RestoreReason reason, uint32_t now) {
  if (this->snapshot_valid_)
    return;
  bool on = this->unit_power_known_ && this->unit_power_on_;
  // A hint arrives over the network; the unit may already have stopped.
  if (!on && reason == RestoreReason::HINT && this->unit_off_seen_ && now - this->unit_off_ms_ <= HINT_OFF_GRACE_MS &&
      !(this->commanded_off_seen_ && now - this->commanded_off_ms_ <= HINT_OFF_GRACE_MS + COMMANDED_OFF_MARGIN_MS))
    on = true;
  this->snapshot_valid_ = true;
  this->snapshot_on_ = on;
  this->snapshot_reason_ = reason;
  ESP_LOGD(TAG, "Power snapshot (%s): %s", restore_reason_name(static_cast<uint8_t>(reason)), on ? "on" : "off");
}

// Wall-head bus without a hint: the session shows only at its exit. The unit
// counts as "on before" if it is off now, turned off within the window
// before the marker, and no power-off was commanded on the bus.
void ToshibaAbClimate::infer_power_snapshot_(uint32_t now) {
  if (this->snapshot_valid_)
    return;
  if (this->hint_usable_now_(now)) {
    // A working hint replaces inference: it showed no session here.
    ESP_LOGI(TAG, "Exit marker without a hinted session: power not inferred");
    this->snapshot_valid_ = true;
    this->snapshot_on_ = false;
    this->snapshot_reason_ = RestoreReason::HINT;
    return;
  }
  const bool commanded = this->commanded_off_seen_ &&
                         now - this->commanded_off_ms_ <= this->uncommanded_off_window_ms_ + COMMANDED_OFF_MARGIN_MS;
  const bool on = this->unit_power_known_ && !this->unit_power_on_ && this->unit_off_seen_ &&
                  now - this->unit_off_ms_ <= this->uncommanded_off_window_ms_ && !commanded;
  this->snapshot_valid_ = true;
  this->snapshot_on_ = on;
  this->snapshot_reason_ = RestoreReason::INFERRED;
  if (on && this->restore_power_enabled_ && this->restore_power_switch_on_) {
    ESP_LOGI(TAG,
             "Unit turned off %us before the exit marker with no power-off command on the bus: it will be "
             "turned back on. An IR remote power-off in that window is undone too.",
             static_cast<unsigned>((now - this->unit_off_ms_) / 1000));
  }
}

void ToshibaAbClimate::finish_setting_session_(uint32_t now, bool settled) {
  const bool wanted = this->snapshot_valid_ && this->snapshot_on_;
  if (!settled) {
    if (wanted || this->restore_pending_)
      this->cancel_power_restore_("guard failsafe");
    this->snapshot_valid_ = false;
    this->restore_pending_ = false;
    return;
  }
  if (!wanted || !this->restore_power_enabled_ || !this->restore_power_switch_on_) {
    this->snapshot_valid_ = false;
    this->restore_pending_ = false;
    return;
  }
  if (!this->local_exit_seen_) {
    // A hint alone never turns a unit on.
    ESP_LOGI(TAG, "Power restore not sent: no exit marker or re-init seen on this bus");
    this->snapshot_valid_ = false;
    this->restore_pending_ = false;
    return;
  }
  if (this->unit_power_known_ && this->unit_power_on_) {
    ESP_LOGD(TAG, "Power restore not needed: unit is on");
    this->snapshot_valid_ = false;
    this->restore_pending_ = false;
    return;
  }
  if (!this->restore_pending_)
    ESP_LOGI(TAG, "Power restore scheduled (%s)", restore_reason_name(static_cast<uint8_t>(this->snapshot_reason_)));
  this->restore_pending_ = true;
  this->restore_attempts_ = 0;
  this->send_power_restore_(now);
}

void ToshibaAbClimate::send_power_restore_(uint32_t now) {
  if (this->read_only_) {
    this->cancel_power_restore_("read-only");
    return;
  }
  TccState state = TccState{this->tcc_state};
  state.power = 1;
  this->restore_attempts_++;
  this->restore_in_flight_ = true;
  this->restore_acked_ = false;
  this->restore_sent_ms_ = now;
  ESP_LOGI(TAG, "Power restore sent (attempt %u)", this->restore_attempts_);
  if (this->send_new_state(&state) == 0) {
    ESP_LOGD(TAG, "Power restore: unit already reported on");
    this->restore_in_flight_ = false;
    this->restore_pending_ = false;
    this->snapshot_valid_ = false;
  }
}

// No ACK, or an A3: the unit may be in a new session. Wait for its exit
// (once; the guard's 30-minute failsafe cancels the restore).
void ToshibaAbClimate::restore_not_acknowledged_(const char *why) {
  this->restore_in_flight_ = false;
  if (this->restore_reentered_) {
    ESP_LOGW(TAG, "Power restore failed (%s); giving up", why);
    this->restore_pending_ = false;
    this->snapshot_valid_ = false;
    this->restore_reentered_ = false;
    return;
  }
  ESP_LOGI(TAG, "Power restore: %s; waiting for the next session exit", why);
  this->restore_reentered_ = true;
  this->restore_pending_ = true;
  this->setting_guard_enter_("power restore not acknowledged");
}

void ToshibaAbClimate::cancel_power_restore_(const char *reason) {
  const bool pending = this->restore_pending_ || this->restore_in_flight_ ||
                       (this->setting_guard_active_() && this->snapshot_valid_ && this->snapshot_on_);
  if (!pending)
    return;
  ESP_LOGI(TAG, "Power restore cancelled (%s)", reason);
  this->restore_pending_ = false;
  this->restore_in_flight_ = false;
  this->restore_reentered_ = false;
  this->snapshot_on_ = false;
  if (!this->setting_guard_active_())
    this->snapshot_valid_ = false;
}

void ToshibaAbClimate::restore_tick_(uint32_t now) {
  if (!this->restore_in_flight_ || now - this->restore_sent_ms_ < RESTORE_CONFIRM_MS)
    return;
  if (!this->restore_acked_) {
    this->restore_not_acknowledged_("no ACK");
  } else if (this->restore_attempts_ < 2) {
    ESP_LOGI(TAG, "Power restore: no status with power on; retrying");
    this->send_power_restore_(now);
  } else {
    ESP_LOGW(TAG, "Power restore: unit did not turn on after %u attempts; giving up", this->restore_attempts_);
    this->restore_in_flight_ = false;
    this->restore_pending_ = false;
    this->restore_reentered_ = false;
    this->snapshot_valid_ = false;
  }
}

void ToshibaAbClimate::set_restore_power_switch_state(bool on) {
  this->restore_power_switch_on_ = on;
  if (!on)
    this->cancel_power_restore_("restore switch turned off");
}

void ToshibaAbRestorePowerSwitch::write_state(bool state) {
  this->climate_->set_restore_power_switch_state(state);
  this->publish_state(state);
}

// ---------------------------------------------------------------------------
// setting_mode_hint: another board's setting_mode, mirrored over the network.
// ---------------------------------------------------------------------------

#ifdef USE_BINARY_SENSOR_FILTER
// First filter on the mirrored sensor: sees every received value, before the
// binary sensor drops repeats, so the hint's age is known.
class SettingModeHintFreshness : public binary_sensor::Filter {
 public:
  explicit SettingModeHintFreshness(ToshibaAbClimate *climate) : climate_(climate) {}
  void input(bool value) override {
    this->climate_->note_setting_mode_hint_update();
    binary_sensor::Filter::input(value);
  }
  optional<bool> new_value(bool value) override { return value; }

 protected:
  ToshibaAbClimate *climate_;
};
#endif

void ToshibaAbClimate::set_setting_mode_hint(binary_sensor::BinarySensor *hint) {
  this->setting_mode_hint_ = hint;
#ifdef USE_BINARY_SENSOR_FILTER
  hint->add_filter(new SettingModeHintFreshness(this));  // NOLINT: setup-time, lives forever
#endif
  hint->add_on_state_callback([this](bool on) { this->on_setting_mode_hint_(on); });
}

bool ToshibaAbClimate::hint_usable_now_(uint32_t now) const {
  if (this->setting_mode_hint_ == nullptr || !this->setting_mode_hint_->has_state() || !this->hint_updated_ ||
      now - this->hint_update_ms_ >= HINT_STALE_MS)
    return false;
  const auto *status = this->setting_mode_hint_status_;
  return status == nullptr || (status->has_state() && status->state);
}

void ToshibaAbClimate::on_setting_mode_hint_(bool on) {
  const uint32_t now = millis();
  if (!this->setting_guard_applies_())
    return;
  if (!this->hint_usable_now_(now)) {
    ESP_LOGV(TAG, "Setting mode hint %s ignored: not usable", on ? "on" : "off");
    return;
  }
  if (on) {
    if (this->setting_guard_ == SettingGuard::IDLE) {
      // Snapshot first: the guard entry would take a plain one.
      this->take_power_snapshot_(RestoreReason::HINT, now);
      this->setting_guard_enter_("setting mode hint");
    }
  } else if (this->setting_guard_ == SettingGuard::IN_SESSION) {
    // Exit only if this bus has not shown one; restore still needs local
    // re-init evidence (10/62 or 95/98, then status).
    this->setting_guard_exit_marker_("setting mode hint off");
  }
}

void ToshibaAbClimate::setting_mode_tick_(uint32_t now) {
  if (this->setting_mode_hint_ != nullptr) {
    const bool usable = this->hint_usable_now_(now);
    if (usable != this->hint_usable_) {
      this->hint_usable_ = usable;
      ESP_LOGI(TAG, "Setting mode hint %s", usable ? "usable" : "unusable (stale or provider offline); inferring");
    }
  }
  if (this->setting_guard_active_())
    this->setting_guard_tick_(now);
  this->restore_tick_(now);
}

}  // namespace toshiba_ab
}  // namespace esphome
