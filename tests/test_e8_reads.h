// E8 reads through the monitor queue. Included by test_estia_telemetry.cpp
// after test_hm_transmit.h (SendUnit, classic_reply).
#pragma once

namespace e8_test {

constexpr ReadSource MONITOR = ReadSource::MONITOR, E8 = ReadSource::E8, OUTDOOR = ReadSource::OUTDOOR_E8;

// The air handler (0x00) and the board (0x41), each frame in both framings.
struct Wire {
  const char *classic, *hm;
};
const Wire ASK_94 = {"41 00 15 06 08 E8 00 01 00 94 27", "A0 00 15 0B 00 00 41 08 00 00 E8 00 01 00 94 0A 80"};
const Wire ASK_OUT_47 = {"41 00 17 09 08 80 EF 00 E8 00 00 00 47 97",
                         "A0 00 17 0F 00 00 41 08 00 00 80 00 EF 00 E8 00 00 00 47 C8 39"};
const Wire ASK_OUT_19 = {"41 00 17 09 08 80 EF 00 E8 00 00 00 19 C9",
                         "A0 00 17 0F 00 00 41 08 00 00 80 00 EF 00 E8 00 00 00 19 73 C2"};
const Wire IN_0F = {"00 41 18 06 80 E8 00 01 00 0F 39", "A0 00 18 0B 00 08 00 00 41 00 E8 00 01 00 0F A9 73"};
const Wire IN_0200 = {"00 41 18 07 80 E8 00 01 00 02 00 35",
                      "A0 00 18 0C 00 08 00 00 41 00 E8 00 01 00 02 00 E9 8E"};
const Wire IN_A2 = {"00 41 18 04 80 A2 00 E8 97", "A0 00 18 09 00 08 00 00 41 00 A2 00 E8 FD 04"};
const Wire IN_A3 = {"00 41 18 04 80 A3 00 E8 96", "A0 00 18 09 00 08 00 00 41 00 A3 00 E8 A7 D8"};
const Wire OUT_43 = {"00 41 1A 09 80 EF 80 00 E8 00 00 00 43 16",
                     "A0 00 1A 0F 00 08 00 00 41 00 EF 00 80 00 E8 00 00 00 43 7F B2"};
const Wire OUT_465 = {"00 41 1A 0C 80 EF 80 00 E8 00 00 00 00 00 04 65 31",
                      "A0 00 1A 12 00 08 00 00 41 00 EF 00 80 00 E8 00 00 00 00 00 04 65 24 0D"};
const Wire OUT_F1 = {"00 41 1A 0E 80 EF 80 00 E8 00 00 00 00 F1 00 00 00 00 A3",
                     "A0 00 1A 14 00 08 00 00 41 00 EF 00 80 00 E8 00 00 00 00 F1 00 00 00 00 BE C8"};
const Wire OUT_A2 = {"00 41 1A 07 80 EF 80 00 A2 00 E8 F9", "A0 00 1A 0D 00 08 00 00 41 00 EF 00 80 00 A2 00 E8 A1 B9"};
const Wire MON_CC = {"00 41 1A 07 80 EF 80 00 2C 00 CC 53", "A0 00 1A 0D 00 08 00 00 41 00 EF 00 80 00 2C 00 CC DA 68"};
const char *const COMMAND_41 = "41:00:11:0B:08:4C:09:2A:6A:00:55:55:00:00:00:54";

struct Board : SendUnit {
  struct Entry {
    sensor::Sensor sensor;
    std::vector<float> published;
  };
  std::vector<std::unique_ptr<Entry>> entries;

  explicit Board(FrameFormat format = FrameFormat::HM, uint8_t master = 0x00, uint8_t remote = 0x41)
      : SendUnit(format) {
    set_master_address(master);
    set_remote_address(remote);
    set_monitor_temperature_unit(uint8_t(MonitorUnit::FAHRENHEIT));
    last_sensor_query_ms_ = millis() - MONITOR_QUERY_SPACING_MS;
  }
  std::vector<float> &add(ReadSource source, uint8_t id, float scale = 1.0f, MonitorScale mode = MonitorScale::AUTO,
                          uint8_t first = 0, uint8_t count = 0) {
    entries.push_back(std::make_unique<Entry>());
    Entry *e = entries.back().get();
    e->sensor.add_on_state_callback([e](float v) { e->published.push_back(v); });
    add_polled_sensor(id, scale, 0, &e->sensor, uint8_t(mode), source, first, count);
    return e->published;
  }
  void elapse(uint32_t ms) {
    last_sensor_query_ms_ -= ms;
    monitor_busy_since_ms_ -= ms;
    intake_air_backoff_.last_poll_ms -= ms;
    for (auto &ps : polled_sensors_) ps.backoff.last_poll_ms -= ms;
  }
  // The 1 s timer's timeout.
  void time_out() {
    assert(sensor_query_outstanding_);
    elapse(sensor_query_timeout_ms_ + 1);
    sensor_query_outstanding_ = false;
    last_sensor_query_id_ = 0xFF;
  }
  bool waits_for(uint8_t id, ReadSource source) const {
    return sensor_query_outstanding_ && last_sensor_query_id_ == id && last_sensor_query_source_ == source;
  }
  size_t sent() const { return uart.writes.size(); }
  // Queues a question, and sends it 2 s after the one before.
  std::vector<uint8_t> ask(uint8_t id, ReadSource source) {
    assert(enqueue_sensor_query_(id, source));
    elapse(MONITOR_QUERY_SPACING_MS);
    const size_t before = sent();
    transmit();
    assert(sent() == before + 1 && waits_for(id, source));
    return uart.writes.back();
  }
  // Through this unit's own reader, as loop() does.
  // Byte by byte as loop(): the detection may take a whole frame, and until the
  // format is known the reader sees an HM frame one byte short.
  void hear(const char *wire) {
    bool complete = false;
    for (const uint8_t byte : hex_bytes(wire)) {
      if (watch_auto_frame_format_byte_(byte)) {
        complete = true;
      } else if (data_reader.put(byte)) {
        complete = true;
        const DataFrame f = data_reader.frame;
        assert(receive_data_frame(&f));
      } else {
        continue;
      }
      data_reader.reset(false);
    }
    assert(complete);
    data_reader.reset(false);
  }
  void hear(const DataFrame &f) { assert(receive_data_frame(&f)); }
  void hear(const Wire &wire, bool hm) { hear(hm ? wire.hm : wire.classic); }
};

using Values = std::vector<float>;

// Every frame of the tables, byte for byte.
static void frame_checks() {
  struct Question {
    ReadSource source;
    uint8_t id;
    Wire wire;
  };
  for (const auto &q : {Question{E8, 0x94, ASK_94}, Question{OUTDOOR, 0x47, ASK_OUT_47}, Question{OUTDOOR, 0x19, ASK_OUT_19}}) {
    for (const auto format : {FrameFormat::NORMAL, FrameFormat::HM}) {
      Board board(format);
      board.add(q.source, q.id);
      assert(board.ask(q.id, q.source) == hex_bytes(q.wire.classic));
    }
    Board board;
    board.set_hm_transmit_framing(true);
    board.add(q.source, q.id);
    const auto wire = board.ask(q.id, q.source);
    assert(wire == hex_bytes(q.wire.hm));
    // Its own echo is recognized, and leaves the question waiting.
    const auto echo = hm_wire_frame(wire);
    assert(board.is_own_tx_echo_(&echo));
    board.hear(echo);
    assert(board.waits_for(q.id, q.source));
  }
  // The other board on the wall head's bus.
  {
    Board board(FrameFormat::HM, 0x03, 0x40);
    auto &level = board.add(E8, 0x94);
    assert(board.ask(0x94, E8) == hex_bytes("40 03 15 06 08 E8 00 01 00 94 25"));
    board.hear("03 40 18 06 80 E8 00 01 00 00 34");
    board.ask(0x94, E8);
    board.hear("A0 00 18 0B 00 08 03 00 40 00 E8 00 01 00 00 18 56");
    assert((level == Values{0, 0}));
  }
  struct Answer {
    ReadSource source;
    Wire wire;
    Values whole;
  };
  const Answer answers[] = {{E8, IN_0F, {15}},      {E8, IN_0200, {512}},      {E8, IN_A2, {}},
                            {E8, IN_A3, {}},        {OUTDOOR, OUT_43, {67}},   {OUTDOOR, OUT_465, {1125}},
                            {OUTDOOR, OUT_F1, {}},  {OUTDOOR, OUT_A2, {}},     {MONITOR, MON_CC, {204}}};
  for (const auto &a : answers) {
    // Either framing, whichever the question used.
    for (const bool hm_question : {false, true}) {
      for (const bool hm_answer : {false, true}) {
        Board board;
        board.set_hm_transmit_framing(hm_question);
        auto &values = board.add(a.source, 0x68);
        board.ask(0x68, a.source);
        board.hear(a.wire, hm_answer);
        assert(values == a.whole && !board.sensor_query_outstanding_ && board.last_sensor_query_id_ == 0xFF);
      }
    }
    // On a classic bus.
    Board board(FrameFormat::NORMAL);
    auto &values = board.add(a.source, 0x68);
    board.ask(0x68, a.source);
    const auto f = hm_wire_frame(hex_bytes(a.wire.classic));
    board.hear(f);
    assert(values == a.whole && !board.sensor_query_outstanding_);
  }
}

// One number, three meanings.
static void same_number_checks() {
  Board board;
  auto &monitor = board.add(MONITOR, 0x68), &indoor = board.add(E8, 0x68), &outdoor = board.add(OUTDOOR, 0x68);
  for (const auto source : {MONITOR, E8, OUTDOOR}) assert(board.enqueue_sensor_query_(0x68, source));
  for (const auto source : {MONITOR, E8, OUTDOOR}) assert(!board.enqueue_sensor_query_(0x68, source));  // waiting
  assert(board.pending_count_ == 3);
  const Wire *answers[] = {&MON_CC, &IN_0F, &OUT_43};
  for (const auto source : {MONITOR, E8, OUTDOOR}) {
    board.elapse(MONITOR_QUERY_SPACING_MS);
    board.transmit();
    assert(board.waits_for(0x68, source) && !board.enqueue_sensor_query_(0x68, source));
    board.hear(*answers[size_t(source)], true);
    const size_t n = size_t(source) + 1;
    assert(monitor.size() == 1 && indoor.size() == (n >= 2) && outdoor.size() == (n >= 3));
  }
  assert(monitor == Values{204} && indoor == Values{15} && outdoor == Values{67});
  // A classic reply that names its code reaches the monitor entry only.
  board.set_frame_format(FrameFormat::NORMAL);
  board.set_master_address(0x00);
  board.ask(0x68, E8);
  board.hear(classic_reply("00 41 1A 09 80 EF 00 2C 08 00 68 00 CC"));
  assert(monitor.size() == 2 && indoor.size() == 1 && outdoor.size() == 1 && board.waits_for(0x68, E8));
}

// The TU2C and A0 decoders find entries by number too: monitor codes only.
static void other_format_checks() {
  Board tu(FrameFormat::TU2C);
  auto &monitor = tu.add(MONITOR, 0x6A), &indoor = tu.add(E8, 0x6A), &outdoor = tu.add(OUTDOOR, 0x6A);
  for (const uint8_t id : {0x6A, 0x02}) tu.publish_polled_sensor_value_(id, 0x0022, true);
  assert(monitor.size() == 1 && indoor.empty() && outdoor.empty());
  Board a0(FrameFormat::A0);
  auto &e8 = a0.add(E8, 0x60);  // first, so a match by number would stop here
  auto &code = a0.add(MONITOR, 0x60);
  a0.last_sensor_query_id_ = 0x60;
  a0.sensor_query_outstanding_ = true;
  auto reply = frame(0x1A, 0x00EF, 15);
  reply.raw[3] = a0.estia_master_address_ >> 8;
  reply.raw[4] = a0.estia_master_address_;
  reply.raw[5] = a0.estia_source_address_ >> 8;
  reply.raw[6] = a0.estia_source_address_;
  reply.raw[9] = 0x80;
  reply.raw[12] = 0x2C;
  reply.raw[14] = 0x22;
  const auto crc = reply.calculate_estia_crc();
  reply.raw[15] = crc >> 8;
  reply.raw[16] = crc;
  a0.hear(reply);
  assert(e8.empty() && code == Values{34});
}

// E8 02 is not TA.
static void intake_air_checks() {
  for (const auto source : {E8, OUTDOOR}) {
    Board board;
    sensor::Sensor ta;
    board.set_intake_air_temperature_sensor(&ta);
    board.always_report_temperature_ = true;
    board.report_last_external_ = 21.0f;  // the report has something to carry
    auto &e8 = board.add(source, 0x02);
    const auto report = [&]() {
      board.send_regular_remote_temperature_();
      board.flush();
      return board.uart.writes.back();
    };
    const auto before = report();
    board.ask(0x02, source);
    board.hear(source == E8 ? IN_0F : OUT_43, true);
    assert(e8.size() == 1 && !ta.has_state() && std::isnan(board.intake_air_temperature_));
    for (int i = 0; i < 3; ++i) {
      board.ask(0x02, source);
      board.hear(source == E8 ? IN_A2 : OUT_A2, true);
    }
    assert(board.intake_air_backoff_.misses == 0 && board.monitor_backoff_(0x02, source)->misses == 3);
    assert(report() == before && board.enqueue_sensor_query_(0x02));
  }
}

// Each kind of question hears each other kind of answer first, then its own.
static void cross_checks() {
  const Wire *right[] = {&MON_CC, &IN_0F, &OUT_43};
  const float value[] = {204, 15, 67};
  const char *DN = "A0 00 1A 11 00 08 00 00 41 00 EF 00 80 00 14 00 27 00 02 00 02";
  for (const auto format : {FrameFormat::NORMAL, FrameFormat::HM}) {
    for (const auto source : {MONITOR, E8, OUTDOOR}) {
      const auto listen = [&](Board &board, const Wire &wire, bool hm) {
        if (format == FrameFormat::NORMAL) {
          board.hear(hm_wire_frame(hex_bytes(wire.classic)));
        } else {
          board.hear(wire, hm);
        }
      };
      for (const bool hm : {false, true}) {
        Board board(format);
        std::vector<float> *published[3];
        for (const auto s : {MONITOR, E8, OUTDOOR}) published[size_t(s)] = &board.add(s, 0x68);
        board.ask(0x68, source);
        std::vector<const Wire *> wrong;
        if (source != MONITOR) wrong.push_back(&MON_CC);
        if (source != E8) wrong.insert(wrong.end(), {&IN_0F, &IN_0200, &IN_A2, &IN_A3});
        if (source != OUTDOOR) wrong.insert(wrong.end(), {&OUT_43, &OUT_465, &OUT_F1, &OUT_A2});
        for (const Wire *w : wrong) {
          listen(board, *w, hm);
          assert(board.waits_for(0x68, source));
        }
        // A monitor refusal that names 2C, a DN answer, and a command's ACK.
        if (source != MONITOR) {
          board.hear(classic_reply("00 41 1A 07 80 EF 80 00 A2 00 2C"));
          assert(board.waits_for(0x68, source));
        }
        if (format == FrameFormat::HM) board.hear(hm_wire_frame(hm_wrap(hex_bytes(DN))));
        board.hear(classic_reply("00 41 18 04 80 A1 00 4C"));
        assert(board.waits_for(0x68, source));
        for (const auto s : {MONITOR, E8, OUTDOOR}) {
          assert(published[size_t(s)]->empty() && board.monitor_backoff_(0x68, s)->misses == 0);
        }
        assert(!board.monitor_busy_active_(millis()));
        listen(board, *right[size_t(source)], hm);
        assert(!board.sensor_query_outstanding_);
        for (const auto s : {MONITOR, E8, OUTDOOR})
          assert(*published[size_t(s)] == (s == source ? Values{value[size_t(s)]} : Values{}));
      }
    }
  }
  // E8 markers with other bytes after them are not E8 answers.
  Board board;
  auto &indoor = board.add(E8, 0x68), &outdoor = board.add(OUTDOOR, 0x68);
  board.ask(0x68, E8);
  board.hear(classic_reply("00 41 18 06 80 E8 00 00 00 0F"));
  board.hear(classic_reply("00 41 18 05 80 E8 00 01 00"));  // no value
  assert(board.waits_for(0x68, E8));
  board.hear(IN_0F, false);
  board.ask(0x68, OUTDOOR);
  board.hear(classic_reply("00 41 1A 09 80 EF 80 00 E8 00 01 00 43"));
  assert(board.waits_for(0x68, OUTDOOR));
  board.hear(OUT_43, false);
  assert(indoor == Values{15} && outdoor == Values{67});
  // A classic refusal that ends at A2 counts against a question answered by 1A.
  for (const auto source : {MONITOR, E8, OUTDOOR}) {
    Board bare(FrameFormat::NORMAL);
    bare.add(source, 0x68);
    bare.ask(0x68, source);
    bare.hear(classic_reply("00 41 1A 05 80 EF 80 00 A2"));
    assert(bare.sensor_query_outstanding_ == (source == E8));
    assert(bare.monitor_backoff_(0x68, source)->misses == (source == E8 ? 0 : 1));
  }
}

// Not for us, not from our master, too late, never asked.
static void stray_checks() {
  struct Stray {
    ReadSource source;
    Wire right;
    const char *other_remote, *other_unit;
  };
  const Stray strays[] = {{E8, IN_0F, "00 40 18 06 80 E8 00 01 00 05", "03 41 18 06 80 E8 00 01 00 05"},
                          {OUTDOOR, OUT_43, "00 40 1A 09 80 EF 80 00 E8 00 00 00 05", "03 41 1A 09 80 EF 80 00 E8 00 00 00 05"}};
  for (const auto &s : strays) {
    for (const auto format : {FrameFormat::NORMAL, FrameFormat::HM}) {
      Board board(format);
      auto &values = board.add(s.source, 0x94);
      board.hear(hm_wire_frame(hex_bytes(s.right.classic)));  // never asked
      board.ask(0x94, s.source);
      board.hear(classic_reply(s.other_remote));
      board.hear(classic_reply(s.other_unit));
      assert(values.empty() && board.waits_for(0x94, s.source));
      board.hear(hm_wire_frame(hex_bytes(s.right.classic)));
      assert(values.size() == 1);
      board.hear(hm_wire_frame(hex_bytes(s.right.classic)));  // nothing outstanding any more
      board.ask(0x94, s.source);
      board.time_out();
      board.hear(hm_wire_frame(hex_bytes(s.right.classic)));  // too late
      assert(values.size() == 1 && !board.sensor_query_outstanding_);
      // Too late, and a monitor query waits by now.
      board.add(MONITOR, 0x68);
      board.ask(0x68, MONITOR);
      board.hear(hm_wire_frame(hex_bytes(s.right.classic)));
      assert(values.size() == 1 && board.waits_for(0x68, MONITOR));
    }
  }
  // The air handler's answer to the wired remote at 0x40, captured.
  Board board;
  auto &level = board.add(E8, 0x94);
  board.ask(0x94, E8);
  board.hear("A0 00 18 0B 00 08 00 00 40 00 E8 00 01 00 0F 36 A6");
  assert(level.empty() && board.waits_for(0x94, E8));
}

static void refusal_checks() {
  // A2 three times: that number only, for 30 minutes, until it answers.
  for (const auto source : {E8, OUTDOOR}) {
    const Wire &a2 = source == E8 ? IN_A2 : OUT_A2, &value = source == E8 ? IN_0F : OUT_43;
    Board board;
    auto &values = board.add(source, 0x68);
    board.add(source, 0x69);
    board.add(MONITOR, 0x68);
    board.add(source == E8 ? OUTDOOR : E8, 0x68);
    for (int i = 0; i < 2; ++i) {
      board.ask(0x68, source);
      board.hear(a2, i == 0);
    }
    board.ask(0x68, source);
    board.hear(value, true);  // a value breaks the row
    for (int i = 0; i < 3; ++i) {
      board.ask(0x68, source);
      board.hear(a2, i == 0);
    }
    assert(!board.enqueue_sensor_query_(0x68, source));
    assert(board.enqueue_sensor_query_(0x69, source) && board.enqueue_sensor_query_(0x68, MONITOR) &&
           board.enqueue_sensor_query_(0x68, source == E8 ? OUTDOOR : E8));
    board.pending_count_ = 0;
    board.elapse(29 * 60000);
    assert(!board.enqueue_sensor_query_(0x68, source));
    board.elapse(60000);
    board.ask(0x68, source);
    board.hear(value, true);
    board.ask(0x68, source);  // back to its interval
    board.hear(value, true);
    assert(values.size() == 3);
  }
  // A3 to any of them pauses all three for 60 s; nothing is published or counted.
  const Wire MON_A3 = {"00 41 1A 07 80 EF 80 00 A3 00 2C 9F", "A0 00 1A 0D 00 08 00 00 41 00 EF 00 80 00 A3 00 2C 7B 4D"};
  const auto OUT_A3 = classic_reply("00 41 1A 07 80 EF 80 00 A3 00 E8");
  for (const auto source : {MONITOR, E8, OUTDOOR}) {
    Board board;
    for (const auto s : {MONITOR, E8, OUTDOOR}) board.add(s, 0x68);
    board.ask(0x68, source);
    if (source == OUTDOOR)
      board.hear(OUT_A3);
    else
      board.hear(source == E8 ? IN_A3 : MON_A3, true);
    assert(!board.sensor_query_outstanding_ && board.monitor_busy_active_(millis()));
    for (const auto s : {MONITOR, E8, OUTDOOR}) assert(board.enqueue_sensor_query_(0x68, s));
    const size_t before = board.sent();
    board.elapse(59000);
    board.transmit();
    assert(board.sent() == before && board.pending_count_ == 3);
    board.elapse(1000);
    for (const auto s : {MONITOR, E8, OUTDOOR}) {
      board.transmit();
      assert(board.waits_for(0x68, s));
      board.time_out();
    }
    for (const auto &e : board.entries) assert(e->published.empty());
    for (const auto s : {MONITOR, E8, OUTDOOR}) assert(board.monitor_backoff_(0x68, s)->misses == 0);
  }
}

// E8 number FF has the value that marks "no monitor question". A question for
// it is outstanding all the same, through other answers, until its own.
static void number_ff_checks() {
  for (const auto source : {E8, OUTDOOR}) {
    Board board;
    auto &values = board.add(source, 0xFF);
    board.ask(0xFF, source);
    assert(!board.enqueue_sensor_query_(0xFF, source));  // waiting
    board.hear(MON_CC, true);
    board.hear(source == E8 ? OUT_43 : IN_0F, true);
    assert(board.waits_for(0xFF, source) && values.empty());
    board.hear(source == E8 ? IN_0F : OUT_43, true);
    assert(!board.sensor_query_outstanding_ && values == Values{source == E8 ? 15.0f : 67.0f});
  }
  // Seen on the wall head's bus, 2026-12-28.
  Board board(FrameFormat::HM, 0x03, 0x40);
  auto &values = board.add(E8, 0xFF);
  assert(board.ask(0xFF, E8) == hex_bytes("40 03 15 06 08 E8 00 01 00 FF 4E"));
  board.hear("03 40 18 04 80 A2 00 E8 95");
  assert(!board.sensor_query_outstanding_ && values.empty() && board.monitor_backoff_(0xFF, E8)->misses == 1);
}

// Type 18 also carries command ACKs.
static void command_checks() {
  const auto command = hm_wire_frame(hex_bytes(COMMAND_41));
  Board board;
  auto &level = board.add(E8, 0x94);
  for (const Wire *w : {&IN_0F, &IN_A2, &IN_A3}) {
    board.monitor_busy_ = false;
    board.ask(0x94, E8);
    board.last_unconfirmed_command_ = command;
    board.last_unconfirmed_command_attempts_ = 1;
    board.last_unconfirmed_command_sent_ms_ = millis();
    // The ACK confirms the command and leaves the question waiting.
    board.hear(classic_reply("00 41 18 04 80 A1 00 4C"));
    assert(!board.last_unconfirmed_command_ && board.waits_for(0x94, E8));
    // The E8 answer leaves the command waiting.
    board.last_unconfirmed_command_ = command;
    board.hear(*w, true);
    assert(board.last_unconfirmed_command_ && !board.sensor_query_outstanding_);
    board.last_unconfirmed_command_.reset();
  }
  assert(level == Values{15});
  // A command queued first goes first; one that comes after the question is next.
  board.monitor_busy_ = false;
  board.elapse(MONITOR_QUERY_SPACING_MS);
  const std::vector<uint8_t> wire(command.raw, command.raw + command.size());
  assert(board.enqueue_command_(command) && board.enqueue_sensor_query_(0x94, E8));
  board.transmit();
  assert(board.uart.writes.back() == wire);
  board.last_unconfirmed_command_.reset();
  board.transmit();
  assert(board.uart.writes.back() == hex_bytes(ASK_94.classic));
  board.hear(IN_0F, true);
  board.ask(0x94, E8);
  assert(board.enqueue_command_(command));
  board.transmit();
  assert(board.uart.writes.back() == wire && board.waits_for(0x94, E8));
}

static void value_checks() {
  // One answer, several entries: bytes, scales, the first misfit logged once.
  {
    Board board;
    auto &speed = board.add(OUTDOOR, 0x3A, 0.1f, MonitorScale::DIV10, 0, 2);
    auto &last = board.add(OUTDOOR, 0x3A, 0.5f, MonitorScale::AUTO, 1, 1);
    auto &tail = board.add(OUTDOOR, 0x3A, 1.0f, MonitorScale::RAW, 5, 1);
    auto &whole = board.add(OUTDOOR, 0x3A);  // six bytes don't fit
    auto &rest = board.add(OUTDOOR, 0x3A, 1.0f, MonitorScale::AUTO, 4);
    board.ask(0x3A, OUTDOOR);
    board.hear(OUT_F1, true);
    assert(speed.size() == 1 && last.size() == 1);
    near(speed[0], 24.1f);
    near(last[0], 120.5f);
    assert(tail == Values{0} && whole.empty() && rest.empty());
    assert(!board.polled_sensors_[0].misfit_warned && board.polled_sensors_[3].misfit_warned);
    // Too short for some: they keep their value.
    board.ask(0x3A, OUTDOOR);
    board.hear(OUT_43, true);
    assert(speed.size() == 1 && last.size() == 1 && tail.size() == 1 && whole == Values{67} && rest.empty());
    assert(board.polled_sensors_[0].misfit_warned);
  }
  // 1, 2 and 4 bytes whole, from first_byte on, and the plain factors.
  {
    Board board;
    auto &whole = board.add(OUTDOOR, 0x19), &rest = board.add(OUTDOOR, 0x19, 1.0f, MonitorScale::AUTO, 2),
         &hundred = board.add(OUTDOOR, 0x19, 100.0f, MonitorScale::MUL100), &ten = board.add(OUTDOOR, 0x19, 10.0f, MonitorScale::MUL10);
    board.ask(0x19, OUTDOOR);
    board.hear(OUT_465, false);
    assert(whole == Values{1125} && rest == Values{1125} && hundred == Values{112500} && ten == Values{11250});
    // Unsigned: FF FF FF FF is not -1.
    board.ask(0x19, OUTDOOR);
    board.hear(classic_reply("00 41 1A 0C 80 EF 80 00 E8 00 00 00 FF FF FF FF"));
    assert(whole.back() == 4294967296.0f && rest.back() == 65535);
  }
  // scale: temperature, one byte.
  {
    Board board;
    auto &t = board.add(E8, 0x10, 1.0f, MonitorScale::TEMPERATURE, 0, 1);
    for (const char *raw : {"9F", "A0", "A1", "A3"}) {
      board.ask(0x10, E8);
      board.hear(classic_reply((std::string("00 41 18 06 80 E8 00 01 00 ") + raw).c_str()));
    }
    assert((t == Values{55.5f, 56, 57, 59}));
  }
  // valid_range, as the call level uses it.
  {
    Board board;
    auto &level = board.add(E8, 0x94);
    board.set_last_polled_sensor_valid_range(0, 15);
    for (const char *raw : {"00", "0F", "10", "0F"}) {
      board.ask(0x94, E8);
      board.hear(classic_reply((std::string("00 41 18 06 80 E8 00 01 00 ") + raw).c_str()));
    }
    assert((level == Values{0, 15, 15}));  // every one is published, changed or not
  }
}

static void queue_checks() {
  // 32 wait, the 33rd is refused; they go out in order.
  Board board;
  for (uint8_t i = 0; i < 32; ++i) assert(board.enqueue_sensor_query_(i / 3, ReadSource(i % 3)));
  assert(board.pending_count_ == 32 && !board.enqueue_sensor_query_(0x68));
  assert(!board.enqueue_sensor_query_(0x68, E8) && board.pending_count_ == 32);
  for (uint8_t i = 0; i < 32; ++i) {
    board.transmit();
    assert(board.waits_for(i / 3, ReadSource(i % 3)));
    // One at a time: nothing more until it is answered or times out, 2 s apart.
    const size_t before = board.sent();
    board.elapse(MONITOR_QUERY_SPACING_MS);
    board.transmit();
    assert(board.sent() == before);
    board.time_out();
    // A slot freed is used again.
    if (i < 5) assert(board.enqueue_sensor_query_(0xA0 + i, OUTDOOR));
  }
  assert(board.pending_count_ == 5);
  Board spaced;
  spaced.add(E8, 0x94);
  spaced.ask(0x94, E8);
  spaced.hear(IN_0F, true);
  assert(spaced.enqueue_sensor_query_(0x68));
  spaced.transmit();
  assert(spaced.sent() == 1);  // answered, but within 2 s
  spaced.elapse(MONITOR_QUERY_SPACING_MS);
  spaced.transmit();
  assert(spaced.sent() == 2);
}

// Read-only, a setting session, a power restore, a scan, and no registration.
static void held_checks() {
  struct Hold {
    std::function<void(Board &)> start, stop;
    bool queued;  // a question already queued goes out afterwards
  };
  const Hold holds[] = {
      {[](Board &b) { b.set_read_only(true); }, [](Board &b) { b.set_read_only(false); }, false},
      {[](Board &b) {
         b.set_setting_mode_guard(true);
         b.hear(setting_frames::ENTER_10_61);
         assert(b.setting_guard_active_());
       },
       [](Board &b) { b.setting_guard_ = decltype(b.setting_guard_)::IDLE; }, true},
      {[](Board &b) { b.restore_in_flight_ = true; }, [](Board &b) { b.restore_in_flight_ = false; }, true},
      {[](Board &b) {
         b.scan_.active = true;
         b.scan_.next_ms = scan_millis() + 60000;  // its own first query isn't due yet
       },
       [](Board &b) { b.scan_.active = false; }, true},
  };
  for (const auto source : {E8, OUTDOOR}) {
    for (const auto &hold : holds) {
      Board board;
      auto &values = board.add(source, 0x94);
      board.elapse(MONITOR_QUERY_SPACING_MS);
      assert(board.enqueue_sensor_query_(0x94, source));
      hold.start(board);
      board.transmit();
      assert(board.sent() == 0 && !board.sensor_query_outstanding_);
      hold.stop(board);
      board.transmit();
      assert(board.sent() == (hold.queued ? 1 : 0));
      if (!hold.queued) board.ask(0x94, source);
      board.hear(source == E8 ? IN_0F : OUT_43, true);
      assert(values.size() == 1);
    }
    // Refused outright while read-only or during a scan.
    Board board;
    board.set_read_only(true);
    assert(!board.enqueue_sensor_query_(0x94, source));
    board.set_read_only(false);
    board.scan_.active = true;
    assert(!board.enqueue_sensor_query_(0x94, source));
    board.scan_.active = false;
    // An answer that arrives during a setting session is dropped, uncounted.
    auto &values = board.add(source, 0x94);
    board.set_setting_mode_guard(true);
    for (const Wire *w : {source == E8 ? &IN_0F : &OUT_43, source == E8 ? &IN_A2 : &OUT_A2}) {
      board.ask(0x94, source);
      board.hear(setting_frames::ENTER_10_61);
      board.hear(*w, true);
      assert(values.empty() && !board.sensor_query_outstanding_ && board.monitor_backoff_(0x94, source)->misses == 0);
      board.setting_guard_ = decltype(board.setting_guard_)::IDLE;
    }
    // Not registered: nothing goes out until 80 s after boot.
    Board fresh;
    fresh.add(source, 0x94);
    fresh.set_frame_format(FrameFormat::NORMAL);
    fresh.set_master_address(0x00);
    fresh.announce_ack_received_ = false;
    fresh.boot_millis_ = millis() - INITIAL_FRAME_SEND_BLOCK_MILLIS;
    assert(fresh.enqueue_sensor_query_(0x94, source));
    fresh.transmit();
    assert(fresh.sent() == 0);
    assert(!fresh.sensor_query_outstanding_ && fresh.pending_count_ == 1);
    fresh.boot_millis_ = millis() - INITIAL_FRAME_SEND_BLOCK_MILLIS * 2;
    fresh.transmit();
    assert(fresh.sent() == 1 && fresh.waits_for(0x94, source));
  }
}

static void auto_checks() {
  const char *const PINGS[] = {"A0 00 10 07 00 08 00 00 FE 00 8A", "00 FE 10 02 80 8A E6"};
  for (const bool hm : {true, false}) {
    Board board;
    board.set_frame_format_auto();
    for (const auto s : {MONITOR, E8, OUTDOOR}) board.add(s, 0x68);
    assert(board.enqueue_sensor_query_(0x94, E8) && board.enqueue_sensor_query_(0x94, OUTDOOR));
    for (int i = 0; i < 5; ++i) {
      board.elapse(MONITOR_QUERY_SPACING_MS);
      board.transmit();
    }
    assert(board.sent() == 0 && board.pending_count_ == 2);
    // They don't hold up a monitor code.
    assert(board.enqueue_sensor_query_(0x68));
    for (int i = 0; i < 3; ++i) board.transmit();
    assert(board.sent() == 1 && board.waits_for(0x68, MONITOR) && board.pending_count_ == 2);
    board.time_out();
    if (hm) {
      board.hear(wire_text(hm_wrap(hex_bytes(PINGS[0]))).c_str());
    } else {
      board.hear(PINGS[1]);
    }
    assert(board.frame_format_confirmed_);
    for (int i = 0; i < 2; ++i) {
      board.elapse(MONITOR_QUERY_SPACING_MS);
      board.transmit();
      assert(board.sensor_query_outstanding_ && board.last_sensor_query_source_ != MONITOR);
      board.time_out();
    }
    assert(board.sent() == 3 && board.pending_count_ == 0);
  }
  // Another kind of bus: what waited is dropped, and nothing is asked again.
  for (const auto format : {FrameFormat::TU2C, FrameFormat::A0, FrameFormat::ESTIA}) {
    Board board;
    board.set_frame_format_auto();
    assert(board.enqueue_sensor_query_(0x94, E8) && board.enqueue_sensor_query_(0x94, OUTDOOR));
    board.confirm_frame_format_(format, "test");
    for (int i = 0; i < 4; ++i) board.drain_sensor_query_queue_();
    assert(board.pending_count_ == 0 && !board.sensor_query_outstanding_ && board.write_queue_.empty() &&
           board.raw_write_queue_.empty() && board.e8_refused_logged_);
    assert(!board.enqueue_sensor_query_(0x94, E8) && !board.enqueue_sensor_query_(0x94, OUTDOOR));
    assert(board.enqueue_sensor_query_(0x68));
  }
}

// A dropped question leaves no number for a later 1A to be published under.
static void dropped_question_checks() {
  Board board(FrameFormat::NORMAL);
  auto &values = board.add(MONITOR, 0x60);
  board.ask(0x60, MONITOR);
  board.force_bus(FrameFormat::NORMAL, true);
  assert(!board.sensor_query_outstanding_);
  board.hear("00 40 1A 07 80 EF 80 00 2C 00 22 BC");  // to another remote
  assert(values.empty());
}

}  // namespace e8_test

static void e8_read_checks() {
  e8_test::frame_checks();
  e8_test::same_number_checks();
  e8_test::other_format_checks();
  e8_test::intake_air_checks();
  e8_test::cross_checks();
  e8_test::stray_checks();
  e8_test::refusal_checks();
  e8_test::number_ff_checks();
  e8_test::dropped_question_checks();
  e8_test::command_checks();
  e8_test::value_checks();
  e8_test::queue_checks();
  e8_test::held_checks();
  e8_test::auto_checks();
  std::cout << "E8 read checks passed\n";
}
