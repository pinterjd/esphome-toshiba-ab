// Check codes on HM buses. The only thing sent is one read of the unit's memory,
// for a fault whose broadcast was missed; nothing is ever written or cleared.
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
  if (code == HM_CHECK_CODE_UNNAMED) {
    // A new unnamed fault: read its code.
    this->check_code_read_wanted_ = true;
    this->check_code_read_tries_ = 0;
  } else if (code != 0 || this->last_fault_code_text_sensor_ == nullptr) {
    // Named, or cleared with nothing left that would show the name.
    this->check_code_read_wanted_ = false;
  }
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
  if (code > 0 && code != HM_CHECK_CODE_UNNAMED && this->last_fault_code_text_sensor_ != nullptr)
    this->last_fault_code_text_sensor_->publish_state(text);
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

// From loop(). The read joins the question queue like any other, so it waits for
// whatever holds that. A try counts when it is sent; the next is due 10 s after
// it was answered or given up, so that they are no closer on the wire.
void ToshibaAbClimate::check_code_read_tick_(uint32_t now) {
  if (!this->check_code_read_wanted_ || this->check_code_read_tries_ >= CHECK_CODE_READ_TRIES)
    return;
  if (this->sensor_query_outstanding_ && this->last_sensor_query_source_ == ReadSource::CHECK_CODE) {
    this->check_code_read_ms_ = now;
    return;
  }
  if (this->check_code_read_tries_ != 0 && now - this->check_code_read_ms_ < CHECK_CODE_READ_SPACING_MS)
    return;
  if (this->data_reader.frame_format() != FrameFormat::HM || this->pending_count_ >= MAX_PENDING_SENSOR_QUERIES)
    return;
  if (this->fault_code_text_sensor_ == nullptr && this->last_fault_code_text_sensor_ == nullptr)
    return;
  this->enqueue_sensor_query_(0, ReadSource::CHECK_CODE);  // does nothing if it is waiting already
}

void __attribute__((noinline)) ToshibaAbClimate::send_check_code_query_() {
  if (!this->check_code_read_wanted_)
    return;  // named or dropped while it waited
  this->last_sensor_query_id_ = 0;
  this->last_sensor_query_source_ = ReadSource::CHECK_CODE;
  this->sensor_query_outstanding_ = true;
  this->check_code_read_tries_++;
  this->send_memory_read_(false, CHECK_CODE_MEMORY_AT, CHECK_CODE_MEMORY_BYTES);
}

// An 18 from the master while the read is out:
//   80 0C 08 <unit> <code> 00 05 30 00        80 A2|A3 00 0C
// True when it is that answer, whether or not it names a fault.
bool __attribute__((noinline)) ToshibaAbClimate::take_check_code_answer_(const DataFrame *frame) {
  if (!this->sensor_query_outstanding_ || frame->opcode1 != OPCODE_ACK || frame->source != this->master_address_ ||
      frame->dest != this->remote_address_ || frame->data[0] != this->command_mode_write_)
    return false;
  const uint8_t *d = frame->data + 1;
  const bool refused = frame->data_length == 4 && (d[0] == 0xA2 || d[0] == 0xA3) && d[1] == 0x00 &&
                       d[2] == MARKER_MEMORY;
  if (!refused && (frame->data_length != CHECK_CODE_MEMORY_BYTES + 6 || d[0] != MARKER_MEMORY || d[4] != 0x00 ||
                   d[5] != (CHECK_CODE_MEMORY_AT >> 8) || d[6] != (CHECK_CODE_MEMORY_AT & 0xFF) || d[7] != 0x00))
    return false;
  this->sensor_query_outstanding_ = false;
  this->last_sensor_query_id_ = 0xFF;
  if (this->setting_guard_active_())
    return true;
  if (refused) {
    if (d[0] == 0xA3)
      this->note_monitor_busy_(0, ReadSource::CHECK_CODE);
    else
      ESP_LOGD(TAG, "Check code memory read refused (A2)");
    return true;
  }
  const uint8_t unit = d[2], code = d[3];
  if (d[1] != 0x08 || unit != this->master_address_ || code == 0) {
    ESP_LOGD(TAG, "Check code memory %02X %02X %02X not used", d[1], unit, code);
    return true;
  }
  if (!this->check_code_read_wanted_)
    return true;  // a 49 frame named it meanwhile
  this->check_code_read_wanted_ = false;
  if (this->hm_check_code_ == HM_CHECK_CODE_UNNAMED) {
    this->set_hm_check_code_(code);
  } else {
    // Cleared before the answer: Check Code stays None.
    char text[8];
    format_check_code(code, text, sizeof(text));
    ESP_LOGI(TAG, "The cleared fault was %s", text);
    if (this->last_fault_code_text_sensor_ != nullptr)
      this->last_fault_code_text_sensor_->publish_state(text);
  }
  return true;
}

}  // namespace toshiba_ab
}  // namespace esphome
