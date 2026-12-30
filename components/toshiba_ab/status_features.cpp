// action_from_unit: the climate action from what the unit says it is doing.
//
// Indoor E8 0x95 is asked every 60 s through the read queue: 1 running, 0 not.
// That meaning is inferred from a few snapshots in heat and cool.
#include "toshiba_ab.h"
#include "esphome/core/log.h"

namespace esphome {
namespace toshiba_ab {

static const char *const TAG = "tcc_link.climate";

climate::ClimateAction to_climate_action(const TccState *s);

// An entry at least as slow as this question takes its answers instead of
// asking too; a faster one serves this as well, since every answer counts.
bool ToshibaAbClimate::action_asks_(ReadSource source, uint8_t number, uint32_t interval_ms) const {
  return this->action_from_unit_ && source == ReadSource::E8 && number == E8_RUNNING &&
         interval_ms >= ACTION_ASK_INTERVAL_MS;
}

climate::ClimateAction ToshibaAbClimate::current_action_() {
  const climate::ClimateAction assumed = to_climate_action(&this->tcc_state);
  if (!this->action_from_unit_ || this->data_reader.frame_format() != FrameFormat::HM ||
      assumed == climate::CLIMATE_ACTION_OFF)
    return assumed;
  // Only heat shows the defrost: the other modes keep their own action.
  if (this->defrost_ && this->tcc_state.mode == MODE_HEAT)
    return climate::CLIMATE_ACTION_DEFROSTING;
  // Dry and auto stay as they were: 0x95 hasn't been checked in them.
  if (this->tcc_state.mode != MODE_HEAT && this->tcc_state.mode != MODE_COOL)
    return assumed;
  return this->running_.value_or(false) ? assumed : climate::CLIMATE_ACTION_IDLE;
}

// Publishes only a change, and nothing before the unit's first status.
void __attribute__((noinline)) ToshibaAbClimate::update_action_() {
  if (!this->action_mode_.has_value())
    return;
  const climate::ClimateAction now_doing = this->current_action_();
  if (now_doing == this->action)
    return;
  this->action = now_doing;
  this->publish_state();
}

// From sync_from_received_state(), before it works out the action. An answer
// from the old mode, or to a question asked in it, is not used.
void ToshibaAbClimate::note_action_mode_(climate::ClimateMode new_mode) {
  if (this->action_mode_.has_value() && *this->action_mode_ != new_mode) {
    this->running_.reset();
    this->running_asked_ = false;
    this->running_next_ms_ = millis();
  }
  this->action_mode_ = new_mode;
}

// An E8 95 answer, whoever asked. running_ms_ is the last good one.
void __attribute__((noinline)) ToshibaAbClimate::running_answer_(const uint8_t *bytes, uint8_t len) {
  if (!this->action_from_unit_ || !this->running_asked_)
    return;
  if (len != 1 || bytes[0] > 1) {
    this->running_.reset();
  } else {
    this->running_ = bytes[0] == 1;
    this->running_ms_ = millis();
    if (this->running_lost_) {
      this->running_lost_ = false;
      ESP_LOGI(TAG, "E8 95 answers are back");
    }
  }
  this->update_action_();
}

// From loop().
void __attribute__((noinline)) ToshibaAbClimate::action_tick_(uint32_t now) {
  if (!this->action_from_unit_ || this->data_reader.frame_format() != FrameFormat::HM)
    return;
  // now may be a little older than running_ms_: signed.
  if (!this->running_lost_ && static_cast<int32_t>(now - this->running_ms_) >= static_cast<int32_t>(ACTION_STALE_MS)) {
    this->running_lost_ = true;
    this->running_.reset();
    ESP_LOGW(TAG, "No good answer to E8 95 for 3 minutes: heat and cool show idle");
    this->update_action_();
  }
  // While one is still queued or out, wait for it.
  if (static_cast<int32_t>(now - this->running_next_ms_) >= 0 && !this->query_waiting_(E8_RUNNING, ReadSource::E8)) {
    this->running_next_ms_ = now + ACTION_ASK_INTERVAL_MS;
    this->enqueue_sensor_query_(E8_RUNNING, ReadSource::E8);
  }
}

}  // namespace toshiba_ab
}  // namespace esphome
