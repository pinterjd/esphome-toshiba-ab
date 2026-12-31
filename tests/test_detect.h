// Full auto-detection (detect.cpp): every captured frame with and without the
// UART's error flag, then whole boards from boot on the simulated bus.
// Included by test_estia_telemetry.cpp after test_bus_sim.h and test_scheduler.h.
#pragma once

static std::vector<uint8_t> bytes_of(const std::string &hex);
static std::vector<uint8_t> with_crc16(const std::string &hex);

namespace detect_test {

static const char *const CORPUS[] = {
#include "detect_frames.inc"
};

// ---- one frame at a time ----

struct Listener : TestEstia {
  bool flag{false};
  Listener() {
    set_frame_format_auto();
    set_full_detect(true);
    boot_millis_ = millis();
  }
  bool take_rx_error_() override {
    const bool was = flag;
    flag = false;
    return was;
  }
  void feed(const std::vector<uint8_t> &frame, bool error) {
    detect_boundary_();
    flag = error;
    for (const uint8_t byte : frame) detect_byte_(byte, false);
  }
  FrameFormat format() const { return data_reader.frame_format(); }
};

static void corpus_checks() {
  size_t settled[5] = {};
  for (const char *text : CORPUS) {
    const auto w = bytes_of(text);
    const bool a0 = w[0] == 0xA0, wrapped = w[0] == 0xF0;
    for (const bool error : {false, true}) {
      Listener unit;
      unit.feed(w, error);
      // The flag must agree with the framing: set for A0 00 and classic.
      if (error == wrapped) {
        assert(unit.detect_.family == ToshibaAbClimate::DetectFamily::NONE);
        assert(!unit.frame_format_confirmed_ && !unit.bus_parity_even_);
        continue;
      }
      assert(unit.bus_parity_even_ == !wrapped);
      std::optional<FrameFormat> want;
      uint8_t master = 0;
      if (a0) {
        assert(unit.detect_.family == ToshibaAbClimate::DetectFamily::HM && unit.hm_frame_seen_);
        const bool hm_layout = w.size() >= 12 && w[3] >= 7 && w[4] == 0 && w[9] == 0;
        const bool named_ping = hm_layout && w.size() == 13 && w[2] == 0x10 && w[5] == 0x08 && w[7] == 0x00 &&
                                w[8] == 0xFE && w[10] == 0x8A && w[6] != 0x00;
        if (hm_layout && (w[6] == 0x00 || named_ping)) {
          want = FrameFormat::HM;
          master = w[6];
        } else if (w.size() >= 13 && (w[2] == 0x58 || w[2] == 0x1C) && w[5] == 0x08 && w[6] == 0x00 && w[9] == 0x03 &&
                   w[10] == 0xC6) {
          want = FrameFormat::A0;
        }
      } else if (wrapped) {
        if (w.size() >= 10 && w[3] == 0x90 && w[4] == 0xFF && w[5] == 0xFF && w[6] == 0x00 && w[7] == 0x3A)
          want = FrameFormat::TU2C, master = 0x90;
        else if (w.size() >= 10 && w[3] == 0x70 && w[4] == 0x60 && w[5] == 0x00 && w[6] == 0x00 && w[7] == 0x3A)
          want = FrameFormat::ESTIA, master = 0x70;
      } else {
        // One classic ping names nothing; the unit's own, twice, does.
        assert(!unit.frame_format_confirmed_);
        unit.feed(w, error);
        if (w.size() == 7 && w[0] < 0x40 && w[1] == 0xFE && w[2] == 0x10 && w[3] == 0x02 && w[4] == 0x80 &&
            w[5] == 0x8A)
          want = FrameFormat::NORMAL, master = w[0];
      }
      assert(unit.frame_format_confirmed_ == want.has_value());
      if (!want) continue;
      assert(unit.format() == *want);
      assert(unit.master_address_ == master);
      ++settled[static_cast<int>(*want == FrameFormat::NORMAL ? 0 : *want == FrameFormat::HM ? 1
                                 : *want == FrameFormat::A0 ? 2 : *want == FrameFormat::TU2C ? 3 : 4)];
    }
  }
  // The captures hold classic, HM, A0 and TU2C deciding frames.
  assert(settled[0] >= 1 && settled[1] >= 5 && settled[2] >= 1 && settled[3] >= 1);
}

// No first-generation Estia ping in the captures passes its checksum (the one in
// docs/estia_first_gen_protocol.md does not add up), so this one is made up from
// the pattern.
static const char *const ESTIA_PING = "F0 F0 0A 70 60 00 00 3A 14 A0";
static const char *const TU2C_PING = "F0 F0 0A 90 FF FF 00 3A D2 A0";

static void rule_checks() {
  {
    Listener unit;
    unit.feed(bytes_of(ESTIA_PING), false);
    assert(unit.format() == FrameFormat::ESTIA && unit.master_address_ == 0x70 && unit.remote_address_ == 0x60);
  }
  {
    Listener unit;
    unit.feed(bytes_of(TU2C_PING), false);
    assert(unit.format() == FrameFormat::TU2C && unit.master_address_ == 0x90 && unit.remote_address_ == 0x50);
    assert(!unit.bus_parity_even_ && unit.uses_five_fan_levels_());
  }
  const auto ping = bytes_of("00 FE 10 02 80 8A E6");
  const auto hm_remote = with_crc16("A0 00 10 07 00 00 40 00 FE 00 8A");
  {
    // An A0 00 frame between the two: this is an HM bus.
    Listener unit;
    unit.feed(ping, true);
    assert(unit.bus_parity_even_ && !unit.frame_format_confirmed_);
    unit.feed(hm_remote, false);  // in 8E1 now: no flag
    unit.feed(ping, false);
    unit.feed(ping, false);
    assert(!unit.frame_format_confirmed_);
  }
  {
    // A remote's ping never names the bus, however often.
    Listener unit;
    for (int i = 0; i < 4; ++i) unit.feed(bytes_of("40 FE 10 02 80 8A A6"), true);
    assert(!unit.frame_format_confirmed_);
  }
  {
    // Two different units' pings are not "twice".
    Listener unit;
    unit.feed(ping, true);
    unit.feed(bytes_of("01 FE 10 02 80 8A E7"), false);
    assert(!unit.frame_format_confirmed_);
    unit.feed(bytes_of("01 FE 10 02 80 8A E7"), false);
    assert(unit.format() == FrameFormat::NORMAL && unit.master_address_ == 0x01);
  }
  {
    // A fixed master: is not overridden, and only its ping counts.
    Listener unit;
    unit.set_master_address(0x01);
    unit.feed(ping, true);
    unit.feed(ping, false);
    assert(!unit.frame_format_confirmed_ && unit.master_address_ == 0x01);
  }
  {
    // Bytes already waiting: the flag may be theirs, so the frame is left.
    Listener unit;
    unit.detect_boundary_();
    unit.flag = true;
    const auto frame = with_crc16("A0 00 10 07 00 08 00 00 FE 00 8A");
    for (const uint8_t byte : frame) unit.detect_byte_(byte, true);
    assert(unit.detect_.family == ToshibaAbClimate::DetectFamily::NONE);
  }
}

// ---- whole boards from boot ----

static std::vector<uint8_t> hm(const char *without_crc) { return with_crc16(without_crc); }
static std::vector<uint8_t> hm_reply(uint8_t unit, uint8_t remote) {
  std::vector<uint8_t> f{0xA0, 0x00, 0x18, 0x27, 0x00, 0x08, unit, 0x00, remote, 0x00, 0x0D, 0x08, 0x03};
  f.insert(f.end(), 30, 0xFE);
  return hm_wrap(f);
}

struct SentAt {
  uint32_t at;
  bool even, hub_even;
  std::vector<uint8_t> wire;
};

// A board with nothing about the bus configured, started through setup().
struct DetectBoard : bus_sim::Board {
  bool error_{false};
  bool sender_even{true};
  bool drop_frames{false};
  std::vector<SentAt> writes;
  text_sensor::TextSensor check_code;
  std::vector<std::string> codes;
  binary_sensor::BinarySensor fault, defrost;

  DetectBoard() : bus_sim::Board(0x00, 0x40, FrameFormat::NORMAL) {
    set_frame_format_auto();
    master_address_auto_ = remote_address_auto_ = true;
    master_address_ = 0x00;
    master_address_confirmed_ = false;
    can_read_packet = false;
    report_last_external_ = NAN;
    set_full_detect(true);
    set_autonomous(true);
    set_fault_code_text_sensor(&check_code);
    set_fault_active_binary_sensor(&fault);
    set_defrosting_binary_sensor(&defrost);
    set_action_from_unit(true);
    set_fan_levels(5);
    check_code.add_on_state_callback([this](const std::string &s) { codes.push_back(s); });
    pings = false;
    on_byte = [this](uint8_t byte) {
      if (sender_even != this->bus_parity_even_ && __builtin_popcount(byte) % 2 == 0) error_ = true;
    };
    auto written = uart.on_write;
    uart.on_write = [this, written](const std::vector<uint8_t> &w) {
      writes.push_back({elapsed(), this->bus_parity_even_,
                        this->uart.get_parity() == uart::UART_CONFIG_PARITY_EVEN, w});
      written(w);
    };
  }
  bool take_rx_error_() override {
    const bool was = error_;
    error_ = false;
    return was;
  }
  void start() {
    scheduled = true;
    setup();
  }
  // `frame` every `period` ms from `first` to `until`.
  void every(const std::vector<uint8_t> &frame, uint32_t first, uint32_t period, uint32_t until) {
    for (uint32_t t = first; t < until; t += period)
      at(t, [this, frame]() {
        if (!drop_frames) transmit(frame);
      });
  }
  FrameFormat format() const { return data_reader.frame_format(); }
  // Nothing before the 40 s block ends; then only the expected parity.
  void check_writes(bool even) const {
    assert(!writes.empty());
    assert(writes.front().at >= 40000);
    for (const auto &w : writes) assert(w.even == even && w.hub_even == even);
  }
};

// The air handler's board: unit at 0x00, the AWSU52 at 0x40, both in 8E1.
static void air_handler_checks() {
  bus_sim::SchedulerScope scope;
  DetectBoard board;
  board.on_other = [&board](const std::vector<uint8_t> &w) {
    if (w.size() > 6 && w[0] == 0xA0 && w[2] == 0x15) board.transmit(hm_reply(0x00, w[6]), 100);
  };
  board.every(hm("A0 00 10 07 00 00 40 00 FE 00 8A"), 1000, 7000, 150000);
  board.every(hm("A0 00 10 07 00 08 00 00 FE 00 8A"), 3000, 5000, 150000);
  board.start();
  assert(board.codes == std::vector<std::string>{"Unknown"});
  board.run(2000);
  assert(board.bus_parity_even_ && !board.frame_format_confirmed_);  // the remote's frame only
  board.run(3000);
  assert(board.bus_is_hm_8e1() && board.master_address_ == 0x00 && board.master_address_confirmed_);
  assert(board.writes.empty());
  board.run(95000);
  board.check_writes(true);
  assert(board.remote_address_ != 0x40);  // the AWSU52 has it
  assert(board.announce_ack_received_);
  // Unknown until the unit's status says otherwise, then None.
  assert(board.codes == std::vector<std::string>{"Unknown"});
  board.transmit(hm("A0 00 58 21 00 08 00 00 FE 00 81 35 44 00 00 6A 75 E9 00 55 55 40 00 00 00 76 6E 55 00 00 FF 00 "
                    "00 01 00 00 00"));
  board.run(2000);
  assert(board.codes == (std::vector<std::string>{"Unknown", "None"}) && !board.fault.state);
  assert(!board.hm_only_warned_);
}

// The bedroom head's board: unit at 0x03, this board its only remote.
static void bedroom_checks() {
  bus_sim::SchedulerScope scope;
  DetectBoard board;
  ToshibaAbWallMountedLouvreSelect louvre(&board);
  louvre.traits.set_options({"Swing", "Top", "Upper", "Middle", "Lower", "Bottom", "Hold"});
  board.set_wall_mounted_louvre_select(&louvre);
  board.set_wall_mounted_louvre_hm(true);
  board.set_hm_transmit_framing(true);
  board.on_other = [&board](const std::vector<uint8_t> &w) {
    if (w.size() > 6 && w[0] == 0xA0 && w[2] == 0x15) board.transmit(hm_reply(0x03, w[6]), 100);
  };
  board.every(hm("A0 00 10 07 00 08 03 00 FE 00 8A"), 2000, 5000, 150000);
  board.start();
  board.run(8000);
  assert(board.bus_is_hm_8e1() && board.master_address_ == 0x03 && board.remote_address_ == 0x40);
  board.run(31900);
  assert(board.writes.empty());
  board.run(60000);
  board.check_writes(true);
  assert(board.writes.front().wire == hm("A0 00 15 07 00 00 40 00 F0 00 0D"));
  assert(board.announce_ack_received_);
  // The temperature report goes in HM too.
  bool report = false;
  for (const auto &w : board.writes) report |= w.wire.size() > 12 && w.wire[0] == 0xA0 && w.wire[2] == 0x55;
  assert(report);
  assert(louvre.traits.get_options().size() == 7 && board.uses_hm_louver_() && board.uses_five_fan_levels_());
}

static void classic_checks() {
  bus_sim::SchedulerScope scope;
  DetectBoard board;
  ToshibaAbWallMountedLouvreSelect louvre(&board);
  louvre.traits.set_options({"Swing", "Top", "Upper", "Middle", "Lower", "Bottom", "Hold"});
  board.set_wall_mounted_louvre_select(&louvre);
  board.set_wall_mounted_louvre_hm(true);
  board.set_hm_transmit_framing(true);  // no HM, so sends stay classic
  board.every(bytes_of("00 FE 10 02 80 8A E6"), 1000, 5000, 120000);
  board.start();
  board.run(4000);
  assert(!board.frame_format_confirmed_);
  board.run(4000);
  assert(board.format() == FrameFormat::NORMAL && board.frame_format_confirmed_ && board.master_address_ == 0x00);
  board.run(80000);
  board.check_writes(true);
  for (const auto &w : board.writes) assert(w.wire[0] == 0x40);
  assert(board.hm_only_warned_ && board.codes == std::vector<std::string>{"Unknown"});
  assert(!board.uses_five_fan_levels_() && !board.uses_hm_louver_() && louvre.traits.get_options().size() == 5);
}

static void eight_n_one_checks() {
  for (const bool estia : {false, true}) {
    bus_sim::SchedulerScope scope;
    DetectBoard board;
    board.sender_even = false;
    board.every(bytes_of(estia ? ESTIA_PING : TU2C_PING), 1000, 5000, 100000);
    board.start();
    board.run(3000);
    assert(board.format() == (estia ? FrameFormat::ESTIA : FrameFormat::TU2C) && !board.bus_parity_even_);
    assert(board.master_address_ == (estia ? 0x70 : 0x90));
    assert(board.remote_address_ == (estia ? 0x60 : 0x50));
    board.run(60000);
    board.check_writes(false);
    assert(board.hm_only_warned_);
    // TU2C registration starts as it does with frame_format: tu2c.
    if (!estia) {
      assert(board.tu2c_registration_started_ && board.codes == std::vector<std::string>{"Unknown"});
    } else {
      assert(board.codes == (std::vector<std::string>{"Unknown", "None"}));
    }
  }
}

// An R32 heat pump: HM from its ping, A0 from its status, still 8E1.
static void a0_checks() {
  const auto status = bytes_of("A0 00 1C 0F 00 08 00 00 FE 03 C6 C3 80 10 84 48 66 00 00 53 FB");
  for (const bool status_first : {false, true}) {
    bus_sim::SchedulerScope scope;
    DetectBoard board;
    board.every(bytes_of("A0 00 10 07 00 08 00 00 FE 00 8A 75 05"), status_first ? 6000 : 1000, 5000, 60000);
    board.every(status, status_first ? 1000 : 6000, 31000, 60000);
    board.start();
    board.run(10000);
    assert(board.format() == FrameFormat::A0 && board.bus_parity_even_);
    assert(board.hm_only_warned_ && board.codes.back() == "Unknown");
    board.run(50000);
    board.check_writes(true);
    for (const auto &w : board.writes) assert(w.wire[0] == 0xA0 && w.wire[1] == 0x00);
  }
}

// A silent bus: at 40 s what a board without detection does, 8N1 and classic.
// A unit heard later still settles it, and only then does the board use 8E1.
static void late_unit_checks() {
  bus_sim::SchedulerScope scope;
  DetectBoard board;
  board.every(hm("A0 00 10 07 00 08 03 00 FE 00 8A"), 61000, 5000, 120000);
  board.start();
  board.run(60000);
  assert(!board.frame_format_confirmed_ && !board.bus_parity_even_);
  assert(!board.writes.empty() && board.writes.front().at >= 40000);
  for (const auto &w : board.writes) assert(!w.even && !w.hub_even && w.wire[0] == 0x40);
  const size_t before = board.writes.size();
  board.run(15000);
  assert(board.bus_is_hm_8e1() && board.master_address_ == 0x03);
  // The ping takes 60 ms to arrive; after it all is 8E1, the HM announce first
  // (classic announces follow it, as on any HM bus).
  size_t i = before;
  while (i < board.writes.size() && board.writes[i].at < 61200) ++i;
  assert(i < board.writes.size() && board.writes[i].wire[0] == 0xA0);
  for (; i < board.writes.size(); ++i) assert(board.writes[i].even && board.writes[i].hub_even);
}

// Errors but not one good frame: 8E1 is tried after 15 s.
static void trial_checks() {
  for (const bool frames_follow : {true, false}) {
    bus_sim::SchedulerScope scope;
    DetectBoard board;
    auto bad = hm("A0 00 10 07 00 08 00 00 FE 00 8A");
    bad.back() ^= 1;
    board.every(bad, 1000, 2000, 30000);
    if (frames_follow) board.every(hm("A0 00 10 07 00 08 00 00 FE 00 8A"), 20000, 5000, 60000);
    board.start();
    board.run(14000);
    assert(!board.bus_parity_even_);
    board.run(3000);
    assert(board.bus_parity_even_ && board.detect_.tried_even);
    board.run(28000);
    if (frames_follow) {
      assert(board.bus_is_hm_8e1());
      board.check_writes(true);
    } else {
      // Nothing came of it: back to what is configured.
      assert(!board.bus_parity_even_ && !board.frame_format_confirmed_);
    }
  }
}

// For a YAML lambda that sets the bus when detection has not.
static void force_checks() {
  bus_sim::SchedulerScope scope;
  DetectBoard board;
  board.start();
  board.run(60000);
  assert(!board.bus_is_hm_8e1() && !board.frame_format_settled());
  const size_t before = board.writes.size();
  board.force_bus(FrameFormat::HM, true);
  board.set_master_address(0x03);
  assert(board.bus_is_hm_8e1());
  board.run(10000);
  assert(board.writes.size() > before);
  assert(board.writes[before].wire[0] == 0xA0);
  for (size_t i = before; i < board.writes.size(); ++i) assert(board.writes[i].even && board.writes[i].hub_even);
}

// Without full detection (auto with parity: EVEN) nothing here runs.
static void off_checks() {
  Listener unit;
  unit.set_full_detect(false);
  assert(!unit.detecting_());
}

static void checks() {
  corpus_checks();
  rule_checks();
  off_checks();
  air_handler_checks();
  bedroom_checks();
  classic_checks();
  eight_n_one_checks();
  a0_checks();
  late_unit_checks();
  trial_checks();
  force_checks();
}

}  // namespace detect_test
