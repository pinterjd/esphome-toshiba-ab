// Full auto-detection (frame_format: auto with no parity). The board listens in
// 8N1 and sends nothing for the 40 s start-up block. A complete frame with a
// good checksum, together with whether the UART flagged an error on that frame,
// gives the parity; the indoor unit's own ping then gives the format and the
// address. See set_full_detect().
#include "toshiba_ab.h"
#include "esphome/core/log.h"

#include <cinttypes>
#include <cstring>

#ifdef USE_ESP8266
#include <Arduino.h>
#include <esp8266_peri.h>
#endif

namespace esphome {
namespace toshiba_ab {

static const char *const TAG = "tcc_link.detect";

// Silence that ends a candidate frame. A byte at 2400 baud takes about 4.6 ms.
static constexpr uint32_t DETECT_GAP_MS = 30;
// Errors but no good frame for this long: try 8E1.
static constexpr uint32_t DETECT_TRY_EVEN_AFTER_MS = 15000;
static constexpr uint8_t DETECT_TRY_EVEN_ERRORS = 5;
// The logged answers came within 5.7 s of the announce.
static constexpr uint32_t DETECT_ANNOUNCE_ANSWER_MS = 8000;

static const char *format_name(FrameFormat format) {
  switch (format) {
    case FrameFormat::TU2C: return "tu2c";
    case FrameFormat::A0: return "a0";
    case FrameFormat::HM: return "hm";
    case FrameFormat::ESTIA: return "estia";
    default: return "normal";
  }
}

// Sets both directions. ESP8266 is the only platform full detection runs on.
void ToshibaAbClimate::apply_bus_parity_(bool even) {
  this->bus_parity_even_ = even;
  this->hw_uart_parity_ = even ? 1 : 0;
#ifdef USE_ESP8266
  // Parity, data and stop bits only: begin() would undo the GPIO13 pin swap.
  if (this->hw_uart_rx_enabled_) USC0(0) = (USC0(0) & ~0x3F) | (even ? SERIAL_8E1 : SERIAL_8N1);
#endif
#ifdef USE_TOSHIBA_AB_INTERRUPTIBLE_TX
  if (this->interruptible_tx_pin_ != nullptr) {
    this->interruptible_tx_config_ = even ? EspSoftwareSerial::SWSERIAL_8E1 : EspSoftwareSerial::SWSERIAL_8N1;
    if (this->interruptible_tx_ != nullptr) {
      this->interruptible_tx_->begin(2400, this->interruptible_tx_config_, -1,
                                     this->interruptible_tx_pin_->get_pin(), this->interruptible_tx_pin_->is_inverted());
      this->interruptible_tx_->enableIntTx(true);
      this->interruptible_tx_pin_->setup();
      this->interruptible_tx_pin_->digital_write(true);
    }
    return;
  }
#endif
  if (this->parent_ == nullptr) return;
  this->parent_->set_parity(even ? uart::UART_CONFIG_PARITY_EVEN : uart::UART_CONFIG_PARITY_NONE);
#ifdef USE_ESP8266
  this->parent_->load_settings(false);
#endif
}

void ToshibaAbClimate::detect_set_parity_(bool even, const char *why) {
  if (even == this->bus_parity_even_) return;
  this->apply_bus_parity_(even);
  this->detect_parity_ms_ = millis() - this->boot_millis_;
  ESP_LOGI(TAG, "Parity %s at %.1f s from boot (%s)", even ? "8E1" : "8N1", this->detect_parity_ms_ / 1000.0f, why);
}

// The end of a candidate frame: the next byte starts a new one, with a clean flag.
void ToshibaAbClimate::detect_boundary_() {
  DetectState &d = this->detect_;
  if (d.error && d.good == 0 && d.errors < UINT8_MAX) d.errors++;
  d.len = 0;
  d.skip = false;
  this->check_rx_error_(false);
  d.error = false;
}

// From loop() while nothing is waiting to be read.
void ToshibaAbClimate::detect_idle_(uint32_t now) {
  DetectState &d = this->detect_;
  if ((d.len > 0 || d.skip || d.error) && now - d.last_byte_ms >= DETECT_GAP_MS) this->detect_boundary_();
  if (this->detect_block_over_ || this->bus_parity_even_ || d.tried_even || d.good != 0 ||
      d.errors < DETECT_TRY_EVEN_ERRORS || now - this->boot_millis_ < DETECT_TRY_EVEN_AFTER_MS)
    return;
  d.tried_even = true;
  this->detect_set_parity_(true, "errors and no good frame: trying it");
  this->detect_boundary_();
}

// The 40 s block is over. A parity taken from a good frame stays; a trial does
// not. Detection goes on for as long as nothing is settled.
void ToshibaAbClimate::detect_block_end_() {
  this->detect_block_over_ = true;
  if (this->frame_format_confirmed_) return;
  if (this->detect_.family == DetectFamily::NONE) this->detect_set_parity_(this->configured_parity_even_, "nothing heard");
  this->data_reader.reset(false);
  if (this->detect_.family != DetectFamily::HM) this->set_louvre_options_(false);
  ESP_LOGW(TAG, "Bus format not settled after 40 s: sending %s as without detection; still listening",
           this->bus_parity_even_ ? "8E1" : "8N1");
}

bool ToshibaAbClimate::detect_byte_(uint8_t byte, bool more_waiting) {
  DetectState &d = this->detect_;
  d.last_byte_ms = millis();
  this->check_rx_error_(false);
  const uint8_t previous = d.previous;
  d.previous = byte;
  if (d.skip) {
    // A wrapper prefix is strong enough to start on without silence before it.
    if (!((previous == 0xA0 && byte == 0x00) || (previous == 0xF0 && byte == 0xF0))) return false;
    d.skip = false;
    d.buf[0] = previous;
    d.len = 1;
  }
  d.buf[d.len++] = byte;

  uint16_t total = 0;
  if (d.buf[0] == 0xA0) {
    if (d.len >= 2 && d.buf[1] != 0x00) d.skip = true;
    else if (d.len >= 4) total = d.buf[3] + 6;
    else return false;
  } else if (d.buf[0] == 0xF0) {
    if (d.len >= 2 && d.buf[1] != 0xF0) d.skip = true;
    else if (d.len >= 3) total = d.buf[2];
    else return false;
  } else {
    if (d.len < 4) return false;
    total = d.buf[3] + 5;
  }
  if (!d.skip && (total < 6 || total > sizeof(d.buf))) d.skip = true;
  if (d.skip) {
    d.len = 0;
    return false;
  }
  if (d.len < total) return false;

  bool good;
  DetectFamily kind;
  if (d.buf[0] == 0xA0) {
    kind = DetectFamily::HM;
    good = total >= 12 && total <= DATA_FRAME_MAX_SIZE &&
           crc16_mcrf4xx(d.buf, total - 2) == ((d.buf[total - 2] << 8) | d.buf[total - 1]);
  } else if (d.buf[0] == 0xF0) {
    kind = DetectFamily::WRAPPED;
    uint8_t sum = 0;
    for (uint16_t i = 2; i + 2 < total; i++) sum += d.buf[i];
    good = total >= 8 && d.buf[total - 1] == 0xA0 && sum == d.buf[total - 2];
  } else {
    kind = DetectFamily::CLASSIC;
    uint8_t x = 0;
    for (uint16_t i = 0; i < total; i++) x ^= d.buf[i];
    good = x == 0;
  }
  if (!good) {
    d.len = 0;
    d.skip = true;  // wait for silence; the flag stays for the error count
    return false;
  }

  this->check_rx_error_(false);
  const bool flagged = d.error;
  const bool settled = this->detect_frame_(kind, total, flagged, more_waiting);
  d.error = false;  // counted as a good frame, not as an error
  this->detect_boundary_();
  return settled;
}

// A complete frame with a good checksum. True when it settled the format.
bool __attribute__((noinline)) ToshibaAbClimate::detect_frame_(DetectFamily kind, uint16_t total, bool flagged,
                                                               bool more_waiting) {
  DetectState &d = this->detect_;
  const uint8_t *wire = d.buf;
  const uint8_t source = kind == DetectFamily::HM ? wire[6] : kind == DetectFamily::WRAPPED ? wire[3] : wire[0];
  // An HM unit answers a classic announce (xx F0 15 02) with a classic ping.
  // Noted for any sender, our own echo too, and whatever the error flag says.
  if (kind == DetectFamily::CLASSIC && wire[1] == 0xF0 && wire[2] == 0x15 && wire[3] == 0x02) {
    d.announced = true;
    d.announce_ms = millis();
  }
  // Our own frames, echoed back, say nothing about the bus.
  if (this->detect_sent_ && source == this->remote_address_) return false;

  // While receiving 8N1 the flag has to agree with the framing. Bytes already
  // waiting may have set it, so then it can't be put down to this frame.
  if (!this->bus_parity_even_) {
    const bool want = kind != DetectFamily::WRAPPED;
    if (flagged != want || more_waiting) {
      ESP_LOGD(TAG, "Good %s frame from 0x%02X skipped: RX error flag %s%s", kind == DetectFamily::HM ? "A0 00"
               : kind == DetectFamily::WRAPPED ? "F0 F0" : "classic", source, flagged ? "set" : "clear",
               more_waiting ? ", more bytes waiting" : "");
      return false;
    }
  }
  if (d.good < UINT8_MAX) d.good++;

  if (kind == DetectFamily::WRAPPED) {
    if (d.family == DetectFamily::HM) return false;
    d.family = kind;
    this->detect_set_parity_(false, "F0 F0 frame");
    static const uint8_t TU2C_PING[] = {0x90, 0xFF, 0xFF, 0x00, 0x3A};
    static const uint8_t ESTIA_PING[] = {0x70, 0x60, 0x00, 0x00, 0x3A};
    if (total < 10) return false;
    if (std::memcmp(wire + 3, TU2C_PING, sizeof(TU2C_PING)) == 0)
      return this->detect_settle_(FrameFormat::TU2C, TOSHIBA_TU2C_MASTER_DEFAULT, "TU2C ping");
    if (std::memcmp(wire + 3, ESTIA_PING, sizeof(ESTIA_PING)) == 0)
      return this->detect_settle_(FrameFormat::ESTIA, TOSHIBA_ESTIA_MASTER_DEFAULT, "first-generation Estia ping");
    return false;
  }

  if (kind == DetectFamily::HM) {
    d.family = kind;
    d.classic_pings = 0;
    this->hm_frame_seen_ = true;
    this->detect_set_parity_(true, "A0 00 frame");
    this->set_louvre_options_(true);
    DataFrame frame{};
    std::memcpy(frame.raw, wire, total);
    this->detect_confirming_ = true;
    bool settled = this->auto_detect_hm_frame_(frame, total);
    if (!settled && is_a0_status_(wire, total, this->master_address_)) {
      this->confirm_frame_format_(FrameFormat::A0, "A0 status from master");
      settled = true;
    }
    this->detect_confirming_ = false;
    if (settled) this->detect_settled_();
    return settled;
  }

  // Classic. HM buses carry classic frames too, so an A0 00 frame outranks it.
  if (d.family == DetectFamily::HM || d.family == DetectFamily::WRAPPED) return false;
  d.family = kind;
  this->detect_set_parity_(true, "classic frame");
  // Only the unit's own ping names the format: xx FE 10 02 80 8A.
  const bool unit_ping = total == 7 && wire[1] == 0xFE && wire[2] == OPCODE_PING && wire[3] == 0x02 &&
                         wire[4] == 0x80 && wire[5] == OPCODE2_READ_ALIVE &&
                         (this->master_address_auto_ ? source < TOSHIBA_REMOTE_DEFAULT
                                                     : source == this->master_address_);
  if (!unit_ping) return false;
  // Such an answer neither counts nor clears the count.
  if (d.announced && millis() - d.announce_ms < DETECT_ANNOUNCE_ANSWER_MS) {
    ESP_LOGD(TAG, "Classic ping from 0x%02X not counted: it follows a classic announce", source);
    return false;
  }
  if (d.classic_pings == 0 || d.classic_source != source) {
    d.classic_source = source;
    d.classic_pings = 1;
    return false;
  }
  return this->detect_settle_(FrameFormat::NORMAL, source, "unit ping twice");
}

// TU2C, Estia and classic. HM and A0 go through auto_detect_hm_frame_().
bool ToshibaAbClimate::detect_settle_(FrameFormat format, uint8_t unit, const char *reason) {
  if (this->master_address_auto_) {
    this->master_address_ = unit;
    if (format == FrameFormat::TU2C) this->tu2c_master_address_ = unit;
    this->master_address_confirmed_ = true;
  }
  this->detect_confirming_ = true;
  this->confirm_frame_format_(format, reason);
  this->detect_confirming_ = false;
  this->detect_settled_();
  return true;
}

// After confirm_frame_format_(): what a fixed frame_format gets in setup().
void __attribute__((noinline)) ToshibaAbClimate::detect_settled_() {
  const FrameFormat format = this->data_reader.frame_format();
  this->detect_format_ms_ = millis() - this->boot_millis_;
  if (this->remote_address_auto_ && this->occupied_remote_addresses_.none()) {
    this->remote_address_ = format == FrameFormat::TU2C    ? TOSHIBA_TU2C_REMOTE_DEFAULT
                            : format == FrameFormat::ESTIA ? TOSHIBA_ESTIA_REMOTE_DEFAULT
                                                           : TOSHIBA_REMOTE_DEFAULT;
    this->estia_source_address_ = this->remote_address_;
    this->publish_local_remote_address_();
  }
  ESP_LOGI(TAG, "Settled at %.1f s from boot: %s, %s, indoor unit 0x%02X, remote 0x%02X",
           this->detect_format_ms_ / 1000.0f, format_name(format), this->bus_parity_even_ ? "8E1" : "8N1",
           this->master_address_, this->remote_address_);
  this->record_discovered_address_(this->master_address_, false);
  this->set_louvre_options_(format == FrameFormat::HM);
  if (this->detect_block_over_) {
    // Settled late: nothing queued for the unsettled bus may go out on this one.
    this->drop_queued_frames_();
    if (format != FrameFormat::NORMAL) this->announce_ack_received_ = false;
    this->restart_announce_rounds_();
  }
  this->apply_format_setup_();
}

// The configured louvre names: HM's seven or classic TCC-Link's five.
void ToshibaAbClimate::set_louvre_options_(bool hm) {
  if (!this->full_detect_ || this->wall_mounted_louvre_select_ == nullptr || hm == this->wall_mounted_louvre_hm_) return;
  this->wall_mounted_louvre_hm_ = hm;
  if (hm)
    this->wall_mounted_louvre_select_->traits.set_options(
        {"Swing", "Top", "Upper", "Middle", "Lower", "Bottom", "Hold"});
  else
    this->wall_mounted_louvre_select_->traits.set_options({"Swing", "Top", "Middle", "Bottom", "Lowest"});
}

// frame_format: auto: what to tell the user once the bus turns out not to be HM.
void ToshibaAbClimate::check_hm_only_options_() {
  if (this->data_reader.frame_format() == FrameFormat::HM || this->hm_only_warned_) return;
  const FrameFormat format = this->data_reader.frame_format();
  const bool checks = format != FrameFormat::ESTIA &&
                      (this->fault_code_text_sensor_ != nullptr || this->fault_active_binary_sensor_ != nullptr ||
                       this->last_fault_code_text_sensor_ != nullptr);
  bool used = checks || this->defrosting_binary_sensor_ != nullptr || this->action_from_unit_ ||
              this->hm_transmit_framing_ || (this->fan_levels_ == 5 && format != FrameFormat::TU2C);
#ifdef USE_TOSHIBA_AB_FILTER_RESET
  used = true;
#endif
  if (!used) return;
  this->hm_only_warned_ = true;
  ESP_LOGW(TAG, "This bus is %s, not HM: the options that need HM stay inactive", format_name(format));
}

void ToshibaAbClimate::force_bus(FrameFormat format, bool even_parity) {
  this->apply_bus_parity_(even_parity);
  this->drop_queued_frames_();
  this->data_reader.set_frame_format(format);
  this->frame_format_confirmed_ = true;
  this->hm_auto_detected_ = false;
  this->apply_default_master_address_for_frame_format_();
  this->set_louvre_options_(format == FrameFormat::HM);
  this->announce_ack_received_ = false;
  this->restart_announce_rounds_();
  this->apply_format_setup_();
  ESP_LOGW(TAG, "Bus forced to %s, %s", format_name(format), even_parity ? "8E1" : "8N1");
}

}  // namespace toshiba_ab
}  // namespace esphome
