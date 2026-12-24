// Check codes on HM buses, listen only: nothing here transmits.
//
// The indoor unit broadcasts `49 08 <unit> <code> E9 00 00` (in a 1C, or in a
// 58 that answers the wired remote's request) when a fault starts, and again
// with code 00 when it clears. Every normal 58 status also carries a marker
// after its E9: FF while a fault is present, 00 otherwise.
//
// On u-series heads E03 means the unit stopped hearing the header remote. Its
// timer runs on the 0x55 temperature report alone (four faults came 176-179 s
// after the last one); 15/0C and monitor queries don't count as contact.
#include "toshiba_ab.h"
#include "esphome/core/log.h"

#include <cstdio>

namespace esphome {
namespace toshiba_ab {

static const char *const TAG = "tcc_link.climate";

// Top three bits: letter. Low five: number. E04 = 0x44 is confirmed by a wired
// remote's display; E, F, H, L and P match the first-generation Estia table;
// C and J are inferred. Anything else is shown raw.
static void format_check_code(uint8_t code, char *out, size_t size) {
  static constexpr char LETTERS[8] = {0, 'C', 'E', 'F', 'H', 'J', 'L', 'P'};
  const char letter = LETTERS[code >> 5];
  const unsigned number = code & 0x1F;
  if (letter != 0 && number != 0)
    snprintf(out, size, "%c%02u", letter, number);
  else
    snprintf(out, size, "0x%02X", static_cast<unsigned>(code));
}

__attribute__((noinline)) void ToshibaAbClimate::set_hm_check_code_(int16_t code) {
  if (code == this->hm_check_code_)
    return;
  const int16_t previous = this->hm_check_code_;
  this->hm_check_code_ = code;
  char text[8] = "None";
  if (code == HM_CHECK_CODE_UNNAMED)
    snprintf(text, sizeof(text), "Unknown");
  else if (code != 0)
    format_check_code(static_cast<uint8_t>(code), text, sizeof(text));
  if (code != 0)
    ESP_LOGW(TAG, "Check code: %s", text);
  else if (previous > 0)
    ESP_LOGI(TAG, "Check code cleared");
  if (this->fault_code_text_sensor_ != nullptr)
    this->fault_code_text_sensor_->publish_state(text);
  if (this->fault_active_binary_sensor_ != nullptr)
    this->fault_active_binary_sensor_->publish_state(code != 0);
}

// A 1C or 58 from the master. True when it is a 49 frame (not a status).
__attribute__((noinline)) bool ToshibaAbClimate::observe_hm_check_code_(const DataFrame *frame) {
  // Converted HM: <mode> 49 08 <unit> <code> E9 00 00.
  const uint8_t *d = frame->data;
  if (!frame->is_hm_wrapped() || frame->data_length < 6 || d[1] != 0x49 || d[2] != 0x08 || d[5] != 0xE9)
    return false;
  if (this->data_reader.frame_format() == FrameFormat::HM && d[3] == this->master_address_)
    this->set_hm_check_code_(d[4]);
  else
    ESP_LOGV(TAG, "Check code frame for unit 0x%02X ignored", d[3]);
  return true;
}

// The marker of a normal 58 status. It covers a boot during a fault and a
// clear frame that was missed.
__attribute__((noinline)) void ToshibaAbClimate::observe_hm_check_marker_(const DataFrame *frame) {
  if (this->data_reader.frame_format() != FrameFormat::HM || this->setting_guard_active_())
    return;
  // 80 81 .. has E9 at data[8], in classic and converted HM frames alike.
  if (frame->data_length < 10 || frame->data[8] != 0xE9)
    return;
  if (frame->data[9] == 0x00)
    this->set_hm_check_code_(0);
  else if (frame->data[9] == 0xFF && this->hm_check_code_ <= 0)
    this->set_hm_check_code_(HM_CHECK_CODE_UNNAMED);
}

}  // namespace toshiba_ab
}  // namespace esphome
