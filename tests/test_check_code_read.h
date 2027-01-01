// A fault marked in the 58 status whose 49 broadcast was missed: for
// last_fault_code, its code is read from the unit's memory at 0530. fault_code
// stays "Unknown": the memory may be stale. Included by test_estia_telemetry.cpp
// after test_bus_sim.h and test_log_reads.h. The board is the bedroom head's:
// unit 0x03, board 0x40.
#pragma once

namespace bus_sim {

// Captured: the head's classic 58 with the fault marker set and cleared, and
// its 49 broadcasts of E03 and of the clear.
static const char *const HEAD_FAULT_58 =
    "03 FE 58 1C 80 81 35 44 01 00 67 77 E9 FF 50 00 00 00 00 00 76 6E 00 00 00 FF 00 00 00 00 00 00 79";
static const char *const HEAD_CLEAR_58 =
    "03 FE 58 1C 80 81 35 44 00 00 67 77 E9 00 50 00 00 00 00 00 76 6E 00 00 00 00 00 00 00 00 00 00 78";
static const char *const HEAD_E03 = "A0 00 1C 0D 00 08 03 00 FE 00 49 08 03 43 E9 00 00 C1 CB";
static const char *const HEAD_E03_CLEAR = "A0 00 1C 0D 00 08 03 00 FE 00 49 08 03 00 E9 00 00 F2 B1";
// The read of 3 bytes at 0530.
static const char *const CHECK_CODE_READ = "40 03 15 07 08 0C 82 00 05 30 00";

static bool check_code_read(const std::vector<uint8_t> &w) {
  const auto want = hex_bytes(CHECK_CODE_READ);
  return w.size() == want.size() + 1 && std::equal(want.begin(), want.end(), w.begin());
}

struct FaultBoard {
  Board board;
  text_sensor::TextSensor code, last;
  binary_sensor::BinarySensor active;
  std::vector<std::string> codes, named;
  std::vector<uint32_t> reads;  // when each was sent
  // The nth read's answer: empty for none. 08 03 43 was read from this head.
  std::function<std::vector<uint8_t>(unsigned)> memory = [](unsigned) { return value({0x08, 0x03, 0x43}); };
  uint32_t delay{ANSWER_DELAY_MS};

  static std::vector<uint8_t> value(const std::vector<uint8_t> &bytes) {
    std::vector<uint8_t> d{0x80, 0x0C};
    d.insert(d.end(), bytes.begin(), bytes.end());
    d.insert(d.end(), {0x00, 0x05, 0x30, 0x00});
    return hm_from_unit(0x03, 0x40, 0x18, d);
  }
  static std::vector<uint8_t> refusal(uint8_t how) { return hm_from_unit(0x03, 0x40, 0x18, {0x80, how, 0x00, 0x0C}); }

  explicit FaultBoard(bool current = true, bool history = true, FrameFormat format = FrameFormat::HM)
      : board(0x03, 0x40, format) {
    if (current) {
      board.set_fault_code_text_sensor(&code);
      board.set_fault_active_binary_sensor(&active);
    }
    if (history) board.set_last_fault_code_text_sensor(&last);
    code.add_on_state_callback([this](const std::string &s) { codes.push_back(s); });
    last.add_on_state_callback([this](const std::string &s) { named.push_back(s); });
    board.on_other = [this](const std::vector<uint8_t> &w) {
      if (!check_code_read(w)) return;
      reads.push_back(g_sim_ms - board.start_ms);
      const auto answer = memory(reads.size());
      if (!answer.empty()) board.transmit(answer, delay);
    };
  }
  void hear(const char *wire, uint32_t at) {
    board.at(at, [this, wire]() { board.transmit(hex_bytes(wire)); });
  }
  // Nothing but reads of 0530 touched the unit's memory, and nothing was written.
  void only_reads() const {
    for (const auto &s : board.sent) {
      assert(s.wire[2] != 0x11);
      assert(!memory_read_of(s.wire) || check_code_read(s.wire));
    }
  }
  bool spaced() const {
    for (size_t i = 1; i < reads.size(); ++i)
      if (reads[i] - reads[i - 1] < 10000) return false;
    return true;
  }
};

using Codes = std::vector<std::string>;

// The memory holds an older E03 whatever this fault is: fault_code must not
// show it.
static void missed_broadcast_checks() {
  FaultBoard f;
  LogLines lines;
  f.hear(HEAD_FAULT_58, 1000);
  f.hear(HEAD_FAULT_58, 20000);  // still marked: no second read
  f.board.run(60000);
  assert(f.reads.size() == 1 && f.reads[0] < 4000);
  assert((f.codes == Codes{"Unknown"}) && (f.named == Codes{"E03"}) && f.active.state);
  assert(lines.count("Check code probably E03, from the unit's memory") == 1);
  assert(f.board.sensor_query_timeouts_ == 0 && f.board.collisions == 0);
  // Another fault after it cleared: read again and published again.
  f.hear(HEAD_CLEAR_58, 61000);
  f.hear(HEAD_FAULT_58, 70000);
  f.board.run(30000);
  assert(f.reads.size() == 2 && (f.named == Codes{"E03", "E03"}));
  assert((f.codes == Codes{"Unknown", "None", "Unknown"}) && f.active.state);
  f.only_reads();
}

static void cleared_before_answer_checks() {
  {
    FaultBoard f;
    f.delay = 1500;
    f.hear(HEAD_FAULT_58, 1000);
    f.board.on_byte = [&, sent = false](uint8_t) mutable {
      if (sent || f.reads.empty()) return;
      sent = true;
      f.board.transmit(hex_bytes(HEAD_E03_CLEAR));
    };
    f.board.run(60000);
    assert(f.reads.size() == 1 && (f.codes == Codes{"Unknown", "None"}) && !f.active.state);
    assert((f.named == Codes{"E03"}));
  }
  {
    // Cleared while the read still waits in the queue: still read.
    FaultBoard f;
    f.board.monitor_busy_ = true;  // holds the queue for a minute
    f.board.monitor_busy_since_ms_ = g_sim_ms;
    f.hear(HEAD_FAULT_58, 1000);
    f.hear(HEAD_CLEAR_58, 5000);
    f.board.run(90000);
    assert(f.reads.size() == 1 && f.code.state == "None" && (f.named == Codes{"E03"}));
  }
}

static void refusal_checks() {
  {
    FaultBoard f;
    f.memory = [](unsigned) { return FaultBoard::refusal(0xA2); };
    f.hear(HEAD_FAULT_58, 1000);
    f.board.run(120000);
    assert(f.reads.size() == 3 && f.spaced() && (f.codes == Codes{"Unknown"}) && f.named.empty());
    assert(f.board.sensor_query_timeouts_ == 0);
    f.only_reads();
  }
  {
    FaultBoard f;
    f.memory = [](unsigned n) { return n == 1 ? FaultBoard::refusal(0xA2) : FaultBoard::value({0x08, 0x03, 0x43}); };
    f.hear(HEAD_FAULT_58, 1000);
    f.board.run(60000);
    assert(f.reads.size() == 2 && f.spaced() && (f.codes == Codes{"Unknown"}) && (f.named == Codes{"E03"}));
  }
  {
    // A3: busy, so the queue's own 60 s pause comes first.
    FaultBoard f;
    f.memory = [](unsigned n) { return n == 1 ? FaultBoard::refusal(0xA3) : FaultBoard::value({0x08, 0x03, 0x43}); };
    f.hear(HEAD_FAULT_58, 1000);
    f.board.run(90000);
    assert(f.reads.size() == 2 && f.reads[1] - f.reads[0] >= 60000 && f.last.state == "E03");
  }
}

static void no_answer_checks() {
  FaultBoard f;
  f.memory = [](unsigned) { return std::vector<uint8_t>{}; };
  f.hear(HEAD_FAULT_58, 1000);
  f.board.run(120000);
  assert(f.reads.size() == 3 && f.spaced() && f.board.sensor_query_timeouts_ == 3);
  assert((f.codes == Codes{"Unknown"}) && f.named.empty());
  // A new fault gets three tries of its own.
  f.hear(HEAD_CLEAR_58, 121000);
  f.hear(HEAD_FAULT_58, 130000);
  f.board.run(60000);
  assert(f.reads.size() == 6 && f.spaced());
  f.only_reads();
}

static void rejected_answer_checks() {
  // Another unit's address, a wrong first byte, code 00.
  for (const auto &bytes : {std::vector<uint8_t>{0x08, 0x00, 0x43}, std::vector<uint8_t>{0x00, 0x03, 0x43},
                            std::vector<uint8_t>{0x08, 0x03, 0x00}}) {
    FaultBoard f;
    f.memory = [bytes](unsigned) { return FaultBoard::value(bytes); };
    f.hear(HEAD_FAULT_58, 1000);
    f.board.run(60000);
    assert(f.reads.size() == 3 && f.spaced() && (f.codes == Codes{"Unknown"}) && f.named.empty());
    assert(f.board.sensor_query_timeouts_ == 0);
  }
}

static void broadcast_wins_checks() {
  const char *const E04 = "A0 00 1C 0D 00 08 03 00 FE 00 49 08 03 44 E9 00 00";
  const auto e04 = [&](FaultBoard &f) {
    auto wire = hex_bytes(E04);
    uint16_t x = 0xFFFF;
    for (const uint8_t b : wire) {
      x ^= b;
      for (int i = 0; i < 8; ++i) x = (x & 1) ? (x >> 1) ^ 0x8408 : x >> 1;
    }
    wire.insert(wire.end(), {uint8_t(x >> 8), uint8_t(x & 0xFF)});
    f.board.transmit(wire);
  };
  {
    // While the read is out: its answer (E03) is not used.
    FaultBoard f;
    f.delay = 1500;
    f.hear(HEAD_FAULT_58, 1000);
    f.board.on_byte = [&, sent = false](uint8_t) mutable {
      if (sent || f.reads.empty()) return;
      sent = true;
      e04(f);
    };
    f.board.run(60000);
    assert(f.reads.size() == 1 && (f.codes == Codes{"Unknown", "E04"}) && (f.named == Codes{"E04"}));
  }
  {
    // After the memory answer, naming another code: both show the broadcast's.
    FaultBoard f;
    f.hear(HEAD_FAULT_58, 1000);
    f.board.at(10000, [&]() { e04(f); });
    f.board.run(60000);
    assert(f.reads.size() == 1 && (f.codes == Codes{"Unknown", "E04"}) && (f.named == Codes{"E03", "E04"}));
    assert(f.code.state == "E04" && f.last.state == "E04" && f.active.state);
  }
  {
    // Heard in time: nothing to read. A repeat of it is not a new fault.
    FaultBoard f;
    f.hear(HEAD_E03, 1000);
    f.hear(HEAD_FAULT_58, 2000);
    f.hear(HEAD_E03, 7000);
    f.hear(HEAD_E03_CLEAR, 20000);
    f.hear(HEAD_E03, 30000);
    f.board.run(60000);
    assert(f.reads.empty() && (f.named == Codes{"E03", "E03"}));
  }
}

// Captured 2027-01-01 from 02:20:04, shortly after the board started: the fault
// marker, the clear broadcast 3.1 s later, then the next status. The 49 frame
// that began the fault was never heard. The memory answer was not captured
// then: 08 03 43 is what the head held later that morning.
static void captured_sequence_checks() {
  const char *const MARKED =
      "03 FE 58 1C 80 81 31 84 01 00 65 72 E9 FF 40 00 00 00 00 00 76 6E 00 00 00 FF 00 00 00 00 00 00 AA";
  const char *const STATUS =
      "A0 00 1C 18 00 08 03 00 FE 00 81 31 84 00 00 65 00 40 00 00 00 00 00 76 6E 00 00 00 9D AC";
  FaultBoard f;
  f.hear(MARKED, 4500);
  f.hear(HEAD_E03_CLEAR, 7600);
  f.hear(STATUS, 7800);
  f.board.run(60000);
  assert(f.reads.size() == 1 && f.reads[0] < 7600);
  assert((f.codes == Codes{"Unknown", "None"}) && (f.named == Codes{"E03"}) && !f.active.state);
  f.only_reads();
}

static void no_read_checks() {
  {
    FaultBoard f(true, false);  // fault_code alone only listens
    f.hear(HEAD_FAULT_58, 1000);
    f.board.run(30000);
    assert((f.codes == Codes{"Unknown"}) && f.active.state && f.reads.empty());
  }
  {
    FaultBoard f(false, false);  // nothing would show the name
    binary_sensor::BinarySensor active;
    f.board.set_fault_active_binary_sensor(&active);
    f.hear(HEAD_FAULT_58, 1000);
    f.board.run(30000);
    assert(active.state && f.reads.empty());
  }
  {
    FaultBoard f;
    f.board.read_only_ = true;
    f.hear(HEAD_FAULT_58, 1000);
    f.board.run(30000);
    assert(f.code.state == "Unknown" && f.reads.empty() && f.board.sent.empty());
  }
  {
    FaultBoard f(true, true, FrameFormat::NORMAL);
    f.hear(HEAD_FAULT_58, 1000);
    f.board.run(30000);
    assert(f.codes.empty() && f.reads.empty());
  }
}

static void check_code_read_checks() {
  missed_broadcast_checks();
  cleared_before_answer_checks();
  refusal_checks();
  no_answer_checks();
  rejected_answer_checks();
  broadcast_wins_checks();
  captured_sequence_checks();
  no_read_checks();
  std::cout << "Check code memory read checks passed\n";
}

}  // namespace bus_sim
