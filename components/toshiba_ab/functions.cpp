// Function switches sent with opcode2 0x54 (night operation, energy saving,
// soft cooling) and the read-only energy-saving percentage. Built only with a
// `functions:` block (USE_TOSHIBA_AB_FUNCTIONS); Normal and HM only.
#include "toshiba_ab.h"

#ifdef USE_TOSHIBA_AB_FUNCTIONS
#include "esphome/core/log.h"

namespace esphome {
namespace toshiba_ab {

static const char *const TAG = "toshiba_ab.functions";

// The power command's builder (toshiba_ab.cpp).
void write_set_parameter(struct DataFrame *command, uint8_t remote_address, uint8_t master_address,
                         uint8_t command_mode_read, uint8_t opcode2, uint8_t payload[], size_t payload_size);

namespace {
// RBC-AWSU52 captures: 54 <function> <value> 00 00 00. Off is value 00.
struct FunctionInfo {
  uint8_t function;
  uint8_t on_value;
  const char *name;
};
constexpr FunctionInfo FUNCTIONS[3] = {
    {0x04, 0x20, "night operation"},
    {0x01, 0x01, "energy saving"},
    {0x10, 0x80, "soft cooling"},
};
constexpr uint8_t OPCODE2_ENERGY_SAVING_PERCENT = 0x07;  // 11/07 C2 <percent>
constexpr uint8_t ENERGY_SAVING_PERCENT_MARKER = 0xC2;

int function_index(uint8_t function) {
  for (uint8_t i = 0; i < 3; i++)
    if (FUNCTIONS[i].function == function)
      return i;
  return -1;
}
}  // namespace

void ToshibaAbClimate::functions_setup_() {
  if (this->energy_saving_percent_sensor_ != nullptr) {
    this->energy_saving_percent_pref_ =
        global_preferences->make_preference<uint8_t>(this->energy_saving_percent_sensor_->get_preference_hash());
    uint8_t percent = 0;
    if (this->energy_saving_percent_pref_.load(&percent) && percent <= 100)
      this->energy_saving_percent_sensor_->publish_state(percent);
  }
}

void ToshibaAbClimate::write_function(uint8_t index, bool on) {
  if (index >= 3)
    return;
  const FrameFormat format = this->data_reader.frame_format();
  // Switches are published only from known state; a refused command puts
  // the last known state back (nothing if there is none yet).
  auto revert = [this, index]() {
    if (this->function_known_[index])
      this->function_switch_[index]->publish_state(this->function_on_[index]);
  };
  if (format != FrameFormat::NORMAL && format != FrameFormat::HM) {
    ESP_LOGW(TAG, "Function %s needs a Normal or HM bus; command not sent", FUNCTIONS[index].name);
    revert();
    return;
  }
#ifdef USE_TOSHIBA_AB_MONITOR_SCAN
  if (this->scan_.active) {
    ESP_LOGW(TAG, "Monitor scan running, command not sent");
    revert();
    return;
  }
#endif
  if (this->setting_guard_active_() && this->setting_guard_applies_()) {
    ESP_LOGW(TAG, "Setting mode active, command not sent");
    revert();
    return;
  }
  const size_t queued = this->write_queue_.size();
  this->function_set_(index, on);
  if (this->write_queue_.size() == queued) {
    revert();
    return;
  }
  // Optimistic: the AWSU52 bus has no night operation read-back, and the
  // others are corrected by the next status or by a failed ACK.
  this->function_prev_known_[index] = this->function_known_[index];
  this->function_prev_on_[index] = this->function_on_[index];
  this->function_on_[index] = on;
  this->function_known_[index] = true;
  this->function_switch_[index]->publish_state(on);
  if (index == 0 && on)
    this->night_on_ms_ = millis();
}

// The same frame as the power command (opcode2 0x41), with opcode2 0x54 and
// the data <function> <value> 00 00 00.
void ToshibaAbClimate::function_set_(uint8_t index, bool on) {
  uint8_t payload[5] = {FUNCTIONS[index].function, on ? FUNCTIONS[index].on_value : uint8_t(0), 0x00, 0x00, 0x00};
  DataFrame command{};
  write_set_parameter(&command, this->remote_address_, this->master_address_, this->command_mode_read_, OPCODE2_SAVE,
                      payload, sizeof(payload));
  ESP_LOGD(TAG, "Setting %s %s", FUNCTIONS[index].name, on ? "on" : "off");
  this->send_command(command);
}

void ToshibaAbClimate::function_command_failed_(const DataFrame &frame) {
  // Not acknowledged: the unit never took it, so show what it last reported.
  const int index = frame.data_length >= 3 ? function_index(frame.data[2]) : -1;
  if (index < 0 || this->function_switch_[index] == nullptr)
    return;
  ESP_LOGW(TAG, "Function %s not acknowledged; switch shows the previous state", FUNCTIONS[index].name);
  this->function_known_[index] = this->function_prev_known_[index];
  this->function_on_[index] = this->function_prev_on_[index];
  if (this->function_known_[index])
    this->function_switch_[index]->publish_state(this->function_on_[index]);
}

// Any remote's function frame on the bus, acknowledged or not, and the
// energy-saving percentage. The HM reader's canonical form is
// <opcode2> <pad> <a> <b> ... and the classic form <mode> <opcode2> <a> <b>:
// opcode2 moves, the bytes after it do not.
void ToshibaAbClimate::function_frame_seen_(const DataFrame *frame) {
  if (frame->opcode1 != OPCODE_PARAMETER || frame->data_length < 4)
    return;
  const uint8_t opcode2 = frame->is_hm_wrapped() ? frame->data[0] : frame->data[1];
  if (opcode2 == OPCODE2_SAVE && frame->data_length >= 4) {
    const int index = function_index(frame->data[2]);
    if (index < 0 || this->function_switch_[index] == nullptr)
      return;
    const bool on = frame->data[3] != 0;
    // A foreign frame (the board's own is swallowed as an echo) that changes
    // a switch is the new truth: any re-send still queued or retrying with
    // the old value is dropped by function_stale_() when it comes up.
    if (frame->source != this->remote_address_ && (!this->function_known_[index] || this->function_on_[index] != on))
      ESP_LOGD(TAG, "%c%s set %s by remote 0x%02X%s", FUNCTIONS[index].name[0] & ~0x20, FUNCTIONS[index].name + 1,
               on ? "ON" : "OFF", frame->source, index == 0 && !on ? "; re-send stopped" : "");
    this->function_on_[index] = on;
    this->function_known_[index] = true;
    this->function_switch_[index]->publish_state(on);
    if (index == 0 && on)
      this->night_on_ms_ = millis();
  } else if (opcode2 == OPCODE2_ENERGY_SAVING_PERCENT && frame->data_length >= 4 &&
             frame->data[2] == ENERGY_SAVING_PERCENT_MARKER && frame->data[3] <= 100 &&
             this->energy_saving_percent_sensor_ != nullptr) {
    const uint8_t percent = frame->data[3];
    if (!this->energy_saving_percent_sensor_->has_state() ||
        this->energy_saving_percent_sensor_->state != static_cast<float>(percent)) {
      this->energy_saving_percent_pref_.save(&percent);
    }
    this->energy_saving_percent_sensor_->publish_state(percent);
  }
}

// A function-on frame that would undo a state seen since it was queued: the
// night operation re-send (or an ACK retry of it) behind another remote's OFF.
// Off frames are never dropped.
bool ToshibaAbClimate::function_stale_(const DataFrame &frame) const {
  if (frame.opcode1 != OPCODE_PARAMETER || frame.data_length < 4 || frame.data[1] != OPCODE2_SAVE || frame.data[3] == 0)
    return false;
  const int index = function_index(frame.data[2]);
  return index >= 0 && this->function_switch_[index] != nullptr && this->function_known_[index] &&
         !this->function_on_[index];
}

// Status read-back wins over what was tracked. Air-handler layout only: the
// block `55 55 <energy saving> 00 00 <soft cooling> 76 6E` after the target
// temperature. A wall head's status has no such block and is not read.
void ToshibaAbClimate::function_status_seen_(const DataFrame *frame) {
  if (!frame->is_hm_wrapped())
    return;
  // 0x1C: 55 55 at data[8]; 0x58 carries the same block two bytes later.
  const uint8_t pair = frame->opcode1 == OPCODE_STATUS ? 8 : 10;
  if (frame->opcode1 != OPCODE_STATUS && frame->opcode1 != OPCODE_EXTENDED_STATUS)
    return;
  if (frame->data_length < pair + 8 || frame->data[pair] != 0x55 || frame->data[pair + 1] != 0x55 ||
      frame->data[pair + 6] != 0x76 || frame->data[pair + 7] != 0x6E)
    return;
  auto apply = [this](uint8_t index, bool on) {
    if (this->function_switch_[index] == nullptr)
      return;
    this->function_on_[index] = on;
    this->function_known_[index] = true;
    this->function_switch_[index]->publish_state(on);
  };
  apply(1, (frame->data[pair + 2] & 0x01) != 0);
  // Soft cooling is verified in the 0x1C block only (00 -> 40 and back).
  if (frame->opcode1 == OPCODE_STATUS)
    apply(2, (frame->data[pair + 5] & 0x40) != 0);
}

void ToshibaAbClimate::functions_tick_(uint32_t now) {
  if (this->night_resend_ms_ == 0 || this->function_switch_[0] == nullptr || !this->function_on_[0] ||
      !this->function_known_[0])
    return;
  if (now - this->night_on_ms_ < this->night_resend_ms_)
    return;
#ifdef USE_TOSHIBA_AB_MONITOR_SCAN
  if (this->scan_.active)
    return;  // retried at the next tick
#endif
  if (this->setting_guard_active_() && this->setting_guard_applies_())
    return;  // retried at the next tick
  const size_t queued = this->write_queue_.size();
  ESP_LOGD(TAG, "Re-sending night operation on");
  this->function_set_(0, true);
  if (this->write_queue_.size() != queued)
    this->night_on_ms_ = now;
}

}  // namespace toshiba_ab
}  // namespace esphome
#endif
