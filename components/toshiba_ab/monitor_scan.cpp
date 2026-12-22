// Monitor-code scan: asks the unit for every monitor code once (Normal/HM)
// and logs one parseable line per code. It uses the board's ordinary monitor
// query (send_sensor_query). The only other frames sent while it runs are the
// board's regular 0x55 temperature report and 15/0C query
// (send_contact_frame_), without which a head raises E03. Replies do
// not echo the code, so a reply is credited to the code in flight only while
// a query is outstanding; a late one is dropped.
#include "toshiba_ab.h"
#include "esphome/core/log.h"

#ifdef USE_TOSHIBA_AB_MONITOR_SCAN

#include <cinttypes>
#include <cstdio>

namespace esphome {
namespace toshiba_ab {

static const char *const TAG = "tcc_link.climate";
static const char *const SCAN_TAG = "tcc_link.scan";

#ifdef TOSHIBA_AB_SCAN_TEST_CLOCK
uint32_t g_scan_clock_ms = 0;
std::string *g_scan_log_capture = nullptr;
#define SCAN_CAPTURE(...) \
  do { \
    if (g_scan_log_capture != nullptr) { \
      char capture_[200]; \
      snprintf(capture_, sizeof(capture_), __VA_ARGS__); \
      g_scan_log_capture->append(capture_).append("\n"); \
    } \
  } while (0)
#else
#define SCAN_CAPTURE(...) ((void) 0)
#endif
#define SCAN_LOGI(...) \
  do { \
    ESP_LOGI(SCAN_TAG, __VA_ARGS__); \
    SCAN_CAPTURE(__VA_ARGS__); \
  } while (0)
#define SCAN_LOGW(...) \
  do { \
    ESP_LOGW(SCAN_TAG, __VA_ARGS__); \
    SCAN_CAPTURE(__VA_ARGS__); \
  } while (0)

enum class ScanResult : uint8_t { OK, A2, A3, OTHER };

// A scan reply decoded without publishing anything. `payload` is the 0x1A
// payload as the monitor sees it: the classic payload, or the HM payload with
// the reader's inserted pad byte removed (EF 00 80 00 <st> <hi> <lo>).
struct ScanReply {
  ScanResult result;
  uint16_t raw;
};

static ScanReply decode_scan_reply(const DataFrame *frame, bool wrapped, uint8_t write_mode) {
  const uint8_t *d = frame->data;
  const uint8_t len = frame->data_length;
  uint8_t status = 0;
  const uint8_t *value = nullptr;
  uint8_t value_len = 0;
  if (wrapped) {
    // Canonical HM: EF pad 00 80 00 <st> [hi lo ...]
    if (len >= 6 && d[0] == 0xEF && d[1] == 0x00 && d[2] == 0x00 && d[3] == write_mode && d[4] == 0x00) {
      status = d[5];
      value = d + 6;
      value_len = len - 6;
    }
  } else if (len >= 5 && d[0] == write_mode && d[1] == 0xEF && d[2] == write_mode && d[3] == 0x00) {
    // Classic: 80 EF 80 00 <st> [hi lo ...]
    status = d[4];
    value = d + 5;
    value_len = len - 5;
  }
  if (status == 0xA2)
    return {ScanResult::A2, 0};
  if (status == 0xA3)
    return {ScanResult::A3, 0};
  if (status == 0x2C && value_len == 2)
    return {ScanResult::OK, static_cast<uint16_t>((static_cast<uint16_t>(value[0]) << 8) | value[1])};
  return {ScanResult::OTHER, 0};
}

// Kept out of line so only the rare "other" reply pays for the hex buffer.
__attribute__((noinline)) static void log_scan_other(uint8_t code, uint32_t ms, const DataFrame *frame, bool wrapped,
                                                     bool retried) {
  static constexpr uint8_t MAX_BYTES = 16;
  char hex[MAX_BYTES * 3 + 1];
  size_t n = 0;
  for (uint8_t i = 0; i < frame->data_length && i < MAX_BYTES + 1; i++) {
    if (wrapped && i == 1)
      continue;  // the reader's pad byte, not on the wire
    if (n / 3 >= MAX_BYTES)
      break;
    n += snprintf(hex + n, sizeof(hex) - n, n == 0 ? "%02X" : ":%02X", frame->data[i]);
  }
  hex[n] = '\0';
  if (retried)
    SCAN_LOGI("SCAN code=0x%02X result=other ms=%" PRIu32 " retried=1 frame=%s", code, ms, hex);
  else
    SCAN_LOGI("SCAN code=0x%02X result=other ms=%" PRIu32 " frame=%s", code, ms, hex);
}

// Why a scan cannot start now, or nullptr.
const char *ToshibaAbClimate::monitor_scan_refusal_() const {
  const FrameFormat format = this->data_reader.frame_format();
  if (this->scan_.active)
    return "a scan is already running";
  if (this->read_only_)
    return "read-only mode is on";
  if (format != FrameFormat::NORMAL && format != FrameFormat::HM)
    return "needs a Normal or HM bus";
  if (this->setting_guard_active_())
    return "setting mode is active";
  if (this->restore_in_flight_ || this->restore_pending_)
    return "a power restore is pending";
  if (!this->write_queue_.empty() || !this->raw_write_queue_.empty() || this->last_unconfirmed_command_.has_value())
    return "a command is still being sent";
  if (this->is_initial_frame_send_block_active_(millis()) || !this->remote_address_available_)
    return "the board has not got a remote address yet";
  if (!this->announce_ack_received_ && (millis() - this->boot_millis_) < INITIAL_FRAME_SEND_BLOCK_MILLIS * 2)
    return "the board is not registered yet";
  return nullptr;
}

void ToshibaAbClimate::start_monitor_scan() {
  const char *why = this->monitor_scan_refusal_();
  if (why != nullptr) {
    SCAN_LOGW("SCAN refused: %s", why);
    if (!this->scan_.active) {
      this->scan_.end = 3;
      this->scan_.abort_reason = why;
      this->scan_.dirty = true;
    }
    return;
  }
  const uint32_t now = scan_millis();
  MonitorScan &s = this->scan_;
  s.ta_age_ms = this->intake_air_age_ms_();  // before s.active: the real age
  s.active = true;
  s.awaiting = false;
  s.retried = false;
  s.end = 0;
  s.abort_reason = nullptr;
  s.code = s.first;
  s.answered = s.a2 = s.a3 = s.timeouts = s.other = 0;
  s.started_ms = now;
  s.next_ms = now + s.spacing_ms;
  s.dirty = true;
  // Regular polling is paused until the scan ends: drop what it had queued
  // and forget a query that was outstanding (its reply is dropped as late).
  this->pending_head_ = 0;
  this->pending_count_ = 0;
  this->sensor_query_outstanding_ = false;
  this->last_sensor_query_id_ = 0xFF;
  SCAN_LOGI("SCAN start first=0x%02X last=0x%02X reply_timeout=%" PRIu32 "ms spacing=%" PRIu32 "ms", s.first, s.last,
            s.reply_timeout_ms, s.spacing_ms);
}

void ToshibaAbClimate::stop_monitor_scan() {
  if (!this->scan_.active) {
    ESP_LOGI(SCAN_TAG, "No scan is running");
    return;
  }
  this->monitor_scan_abort_("stopped");
}

void ToshibaAbClimate::monitor_scan_abort_(const char *reason) {
  MonitorScan &s = this->scan_;
  if (!s.active)
    return;
  const uint32_t now = scan_millis();
  s.active = false;
  this->intake_air_good_ms_ = millis() - s.ta_age_ms;
  s.awaiting = false;
  s.end = 2;
  s.abort_reason = reason;
  s.dirty = true;
  this->sensor_query_outstanding_ = false;
  this->last_sensor_query_id_ = 0xFF;
  SCAN_LOGW("SCAN aborted reason=\"%s\" code=0x%02X answered=%u a2=%u a3=%u timeout=%u other=%u elapsed=%" PRIu32 "s",
            reason, s.code, s.answered, s.a2, s.a3, s.timeouts, s.other, (now - s.started_ms) / 1000);
}

// A code is finished (its line logged): move to the next or end the scan.
void ToshibaAbClimate::monitor_scan_finish_code_(uint32_t now) {
  MonitorScan &s = this->scan_;
  s.awaiting = false;
  s.retried = false;
  this->sensor_query_outstanding_ = false;
  this->last_sensor_query_id_ = 0xFF;
  if (s.code == s.last) {
    s.active = false;
    this->intake_air_good_ms_ = millis() - s.ta_age_ms;
    s.end = 1;
    s.dirty = true;
    SCAN_LOGI("SCAN done answered=%u a2=%u a3=%u timeout=%u other=%u elapsed=%" PRIu32 "s", s.answered, s.a2, s.a3,
              s.timeouts, s.other, (now - s.started_ms) / 1000);
    return;
  }
  s.code++;
  s.next_ms = now + s.spacing_ms;
}

// A 0x1A reply while a scan runs. Returns true: the scan consumes every 0x1A,
// so nothing reaches the regular monitor (no publish, no A2 back-off, no A3
// pause).
__attribute__((noinline)) bool ToshibaAbClimate::monitor_scan_reply_(const DataFrame *frame) {
  MonitorScan &s = this->scan_;
  if (frame == nullptr || frame->source != this->master_address_ || frame->dest != this->remote_address_) {
    ESP_LOGV(SCAN_TAG, "0x1A not for this board ignored during scan");
    return true;
  }
  if (this->is_hm_dn_reply_(frame)) {
    ESP_LOGV(SCAN_TAG, "0x1A DN read reply ignored during scan");
    return true;
  }
  if (!s.awaiting) {
    ESP_LOGV(SCAN_TAG, "Late or unsolicited 0x1A reply dropped (next query is code 0x%02X)", s.code);
    return true;
  }
  const uint32_t now = scan_millis();
  const uint32_t ms = now - s.query_ms;
  const bool wrapped = frame->is_hm_wrapped();
  const ScanReply reply = decode_scan_reply(frame, wrapped, this->command_mode_write_);
  switch (reply.result) {
    case ScanResult::A3:
      if (!s.retried) {
        // Busy: wait and ask this code once more.
        s.retried = true;
        s.awaiting = false;
        s.next_ms = now + MONITOR_SCAN_A3_RETRY_MS;
        this->sensor_query_outstanding_ = false;
        this->last_sensor_query_id_ = 0xFF;
        ESP_LOGD(SCAN_TAG, "Code 0x%02X busy (A3); retrying in %us", s.code,
                 static_cast<unsigned>(MONITOR_SCAN_A3_RETRY_MS / 1000));
        return true;
      }
      s.a3++;
      SCAN_LOGI("SCAN code=0x%02X result=a3 ms=%" PRIu32 " retried=1", s.code, ms);
      break;
    case ScanResult::A2:
      s.a2++;
      if (s.retried)
        SCAN_LOGI("SCAN code=0x%02X result=a2 ms=%" PRIu32 " retried=1", s.code, ms);
      else
        SCAN_LOGI("SCAN code=0x%02X result=a2 ms=%" PRIu32, s.code, ms);
      break;
    case ScanResult::OK:
      s.answered++;
      if (s.retried)
        SCAN_LOGI("SCAN code=0x%02X result=ok raw=0x%04X ms=%" PRIu32 " retried=1", s.code, reply.raw, ms);
      else
        SCAN_LOGI("SCAN code=0x%02X result=ok raw=0x%04X ms=%" PRIu32, s.code, reply.raw, ms);
      break;
    default:
      s.other++;
      log_scan_other(s.code, ms, frame, wrapped, s.retried);
      break;
  }
  this->monitor_scan_finish_code_(now);
  return true;
}

void ToshibaAbClimate::monitor_scan_publish_progress_(const char *text) {
  if (this->scan_progress_ != nullptr)
    this->scan_progress_->publish_state(text);
}

// From loop(), every iteration. Aborts, times the reply out, sends the next
// query when it is due and the bus is free, and publishes the progress text
// (never from the receive path).
__attribute__((noinline)) void ToshibaAbClimate::monitor_scan_tick_(uint32_t now, bool bus_can_send) {
  MonitorScan &s = this->scan_;
  char text[48];
  if (!s.active) {
    if (s.dirty) {
      s.dirty = false;
      if (s.end == 1)
        snprintf(text, sizeof(text), "done: %u answered", s.answered);
      else if (s.end == 3)
        snprintf(text, sizeof(text), "refused: %s", s.abort_reason);
      else
        snprintf(text, sizeof(text), "aborted: %s", s.abort_reason != nullptr ? s.abort_reason : "unknown");
      this->monitor_scan_publish_progress_(text);
    }
    return;
  }
  if (this->setting_guard_active_()) {
    this->monitor_scan_abort_("setting mode");
    return;
  }
  if (this->read_only_) {
    this->monitor_scan_abort_("read-only mode");
    return;
  }
  const FrameFormat format = this->data_reader.frame_format();
  if (format != FrameFormat::NORMAL && format != FrameFormat::HM) {
    this->monitor_scan_abort_("frame format changed");
    return;
  }
  if (s.awaiting) {
    if (now - s.query_ms >= s.reply_timeout_ms) {
      s.timeouts++;
      if (s.retried)
        SCAN_LOGI("SCAN code=0x%02X result=timeout ms=%" PRIu32 " retried=1", s.code, now - s.query_ms);
      else
        SCAN_LOGI("SCAN code=0x%02X result=timeout ms=%" PRIu32, s.code, now - s.query_ms);
      this->monitor_scan_finish_code_(now);
    }
  } else if (s.code == MONITOR_CODE_CLEAR_CHECK_CODE && static_cast<int32_t>(now - s.next_ms) >= 0) {
    // Selecting 0xFF clears the outdoor unit's check code: it is a command,
    // so it is never sent, even when last_code asks for it.
    SCAN_LOGI("SCAN code=0xFF result=skipped");
    this->monitor_scan_finish_code_(now);
  } else if (bus_can_send && static_cast<int32_t>(now - s.next_ms) >= 0 && this->write_queue_.empty() &&
             this->raw_write_queue_.empty() && !this->last_unconfirmed_command_.has_value()) {
    this->scan_tx_ok_ = true;
    this->send_sensor_query(s.code);
    this->scan_tx_ok_ = false;
    s.awaiting = true;
    s.query_ms = now;
    s.dirty = false;
    snprintf(text, sizeof(text), "0x%02X/0x%02X", s.code, s.last);
    this->monitor_scan_publish_progress_(text);
  } else if (s.dirty) {
    s.dirty = false;
    snprintf(text, sizeof(text), "0x%02X/0x%02X", s.first, s.last);
    this->monitor_scan_publish_progress_(text);
  }
}

}  // namespace toshiba_ab
}  // namespace esphome

#endif  // USE_TOSHIBA_AB_MONITOR_SCAN
