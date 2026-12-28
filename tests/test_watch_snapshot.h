// watch: and snapshot: on the simulated bus. Included by
// test_estia_telemetry.cpp after test_bus_sim.h.
#pragma once

namespace bus_sim {

static void flip(switch_::Switch &sw, bool on) { sw.publish_state(on); }

struct WatchSetup {
  ToshibaAbReadSwitch sw;
  std::vector<Question> numbers;
  WatchSetup(Board &board, const std::vector<Question> &list, uint32_t interval = 60000) : numbers(list) {
    flip(sw, false);
    board.set_watch_switch(&sw);
    board.set_watch_interval(interval);
    for (const auto &q : list) board.add_watch(q.source, q.number);
  }
};

static const std::vector<Question> WATCHED = {
    {ReadSource::MONITOR, 0x0E}, {ReadSource::MONITOR, 0xE1}, {ReadSource::E8, 0x90},
    {ReadSource::E8, 0x95},      {ReadSource::E8, 0x97},      {ReadSource::E8, 0x9A},
    {ReadSource::OUTDOOR_E8, 0x1B}, {ReadSource::OUTDOOR_E8, 0x20}};

static void watch_checks() {
  // Nothing with the switch off; every number once per interval, spread out.
  {
    Board board;
    WatchSetup watch(board, WATCHED);
    board.run(130000);
    assert(board.asked().empty() && board.log.empty() && board.pending_count_ == 0);
    flip(watch.sw, true);
    const uint32_t from = board.elapsed();
    board.run(180000);
    const auto asked = board.asked();
    for (const auto &q : WATCHED) {
      std::vector<uint32_t> at;
      for (const auto &a : asked)
        if (a.q.source == q.source && a.q.number == q.number) at.push_back(a.at - from);
      assert(at.size() == 3);
      for (size_t i = 1; i < at.size(); ++i) assert(at[i] - at[i - 1] > 59000 && at[i] - at[i - 1] < 61000);
    }
    // 7.5 s apart: the queue never holds more than one of them.
    for (size_t i = 1; i < asked.size(); ++i) assert(asked[i].at - asked[i - 1].at > 6000);
    assert(board.deepest_queue <= 1 && board.sensor_query_timeouts_ == 0 && board.collisions == 0);
    for (const char *line : {"mon 0E value 01 0E", "mon E1 value 01 E1", "E8 90 value CA", "E8 95 value CF",
                             "E8 97 value CD", "E8 9A value C0", "out E8 1B value AB 1B", "out E8 20 value AB 20"})
      assert(board.lines(std::string("[e8_watch] ") + line) == 3);
    // Switched off: no more questions, no more lines.
    flip(watch.sw, false);
    const size_t sent = board.asked().size();
    const std::string log = board.log;
    board.run(130000);
    assert(board.asked().size() == sent && board.log == log);
  }
  // Read-only: nothing.
  {
    Board board;
    WatchSetup watch(board, WATCHED);
    board.set_read_only(true);
    flip(watch.sw, true);
    board.run(70000);
    assert(board.asked().empty() && board.log.empty());
  }
  // The same number as a monitor code and as an E8 number; not available, busy, no answer.
  {
    Board board;
    WatchSetup watch(board, {{ReadSource::MONITOR, 0x90}, {ReadSource::E8, 0x90}, {ReadSource::E8, 0x84},
                             {ReadSource::OUTDOOR_E8, 0x47}, {ReadSource::MONITOR, 0x2F},
                             {ReadSource::OUTDOOR_E8, 0x19}});
    board.behaviour = [](const Question &q, unsigned) {
      Answer a;
      if (q.number == 0x84 || q.number == 0x47) a.kind = Answer::A2;
      if (q.number == 0x2F) a.kind = Answer::NONE;
      if (q.number == 0x19) a.kind = Answer::A3;
      return a;
    };
    flip(watch.sw, true);
    board.run(65000);
    assert(board.lines("[e8_watch] mon 90 value 01 90") >= 1);
    assert(board.lines("[e8_watch] E8 90 value CA") >= 1);
    assert(board.lines("[e8_watch] E8 84 not available") == 1);
    assert(board.lines("[e8_watch] out E8 47 not available") == 1);
    assert(board.lines("[e8_watch] mon 2F no answer") == 1);
    assert(board.lines("[e8_watch] out E8 19 busy") == 1);
  }
  // A number that is also a sensors: entry: one question, published and logged.
  {
    Board board;
    WatchSetup watch(board, {{ReadSource::MONITOR, 0x0E}, {ReadSource::E8, 0x90}}, 60000);
    board.sensor(ReadSource::MONITOR, 0x0E, 60000, 1000);
    board.sensor(ReadSource::E8, 0x90, 60000, 31000);
    board.at(1000, [&]() { flip(watch.sw, true); });
    board.run(181000 - 5000);
    for (auto &p : board.polled) assert(p->values.size() == 3);
    assert(board.count(ReadSource::MONITOR, 0x0E) == 3 && board.count(ReadSource::E8, 0x90) == 3);
    assert(board.lines("[e8_watch] mon 0E value 01 0E") == 3 && board.lines("[e8_watch] E8 90 value CA") == 3);
    assert(board.polled[0]->values.back() == 0x010E && board.polled[1]->values.back() == 0xCA);
  }
  // A sensor backed off after three "not available" is still asked every turn.
  {
    Board board;
    WatchSetup watch(board, {{ReadSource::E8, 0x84}}, 10000);
    board.sensor(ReadSource::E8, 0x84, 10000, 500);
    board.behaviour = [](const Question &, unsigned) {
      Answer a;
      a.kind = Answer::A2;
      return a;
    };
    flip(watch.sw, true);
    board.run(100000);
    assert(board.count(ReadSource::E8, 0x84) >= 10 && board.lines("[e8_watch] E8 84 not available") >= 10);
  }
  // Watched numbers queued before registration are asked after it.
  {
    Board board(0x00, 0x40);
    board.booting();
    WatchSetup watch(board, {{ReadSource::E8, 0x90}, {ReadSource::E8, 0x95}}, 10000);
    flip(watch.sw, true);
    board.run(100000);
    assert(board.sensor_query_timeouts_ == 0 && board.count(ReadSource::E8, 0x90) >= 2);
    assert(board.asked().front().at >= 80000);
  }
  std::cout << "Watch checks passed\n";
}

// ---- snapshot ----------------------------------------------------------------

struct SnapshotSetup {
  ToshibaAbReadSwitch sw;
  SnapshotSetup(Board &board, const std::vector<Question> &list, uint32_t quiet = 500) {
    flip(sw, false);
    board.set_snapshot_switch(&sw);
    board.set_snapshot_quiet_time(quiet);
    for (const auto &q : list) board.add_snapshot(q.source, q.number);
  }
};

static std::vector<Question> numbers(ReadSource source, uint8_t first, size_t count) {
  std::vector<Question> out;
  for (size_t i = 0; i < count; i++) out.push_back({source, uint8_t(first + i)});
  return out;
}
static std::vector<Question> operator+(std::vector<Question> a, const std::vector<Question> &b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

static std::string value_line(const Question &q) {
  const char *kind = q.source == ReadSource::E8 ? "E8" : q.source == ReadSource::OUTDOOR_E8 ? "out E8" : "mon";
  char text[64];
  size_t n = std::snprintf(text, sizeof(text), "[e8_scan] %s %02X value", kind, q.number);
  for (const uint8_t b : value_of(q)) n += std::snprintf(text + n, sizeof(text) - n, " %02X", b);
  return text;
}

static const std::vector<Question> SHORT_LIST =
    numbers(ReadSource::MONITOR, 0x0E, 2) + numbers(ReadSource::E8, 0x90, 4) + numbers(ReadSource::OUTDOOR_E8, 0x05, 4);

static std::string end_line(size_t asked, size_t value, size_t na, size_t busy, size_t none, const std::string &how) {
  char text[160];
  std::snprintf(text, sizeof(text), "end snapshot scan: asked %zu, value %zu, not available %zu, busy %zu, no answer %zu, %s;",
                asked, value, na, busy, none, how.c_str());
  return text;
}

// The snapshot's questions on the wire, in order.
static std::vector<std::pair<Question, uint32_t>> questions_from(const Board &board, size_t first) {
  std::vector<std::pair<Question, uint32_t>> out;
  for (size_t i = first; i < board.sent.size(); ++i)
    if (const auto q = question_of(board.sent[i].wire)) out.push_back({*q, board.sent[i].quiet});
  return out;
}

static void snapshot_full_checks() {
  for (const uint32_t quiet : {500u, 250u}) {
    Board board;
    const auto list = numbers(ReadSource::MONITOR, 0x0E, 3) + numbers(ReadSource::E8, 0x0E, 20) +
                      numbers(ReadSource::OUTDOOR_E8, 0x0E, 20);
    SnapshotSetup snapshot(board, list, quiet);
    text_sensor::TextSensor progress;
    std::vector<std::string> states;
    progress.add_on_state_callback([&](const std::string &s) { states.push_back(s); });
    board.set_monitor_scan_progress(&progress);
    board.run(1000);
    board.start_snapshot();
    assert(board.scan_.active);
    board.run(60000);
    assert(!board.scan_.active && board.scan_.end == 1);
    const auto asked = questions_from(board, 0);
    assert(asked.size() == list.size() && board.collisions == 0);
    uint32_t least = UINT32_MAX, most = 0;
    for (size_t i = 0; i < list.size(); ++i) {
      assert(asked[i].first.source == list[i].source && asked[i].first.number == list[i].number);
      least = std::min(least, asked[i].second);
      if (asked[i].second < 600) most = std::max(most, asked[i].second);
      assert(board.lines(value_line(list[i])) == 1);
    }
    // Quiet time, plus at random up to 50 ms, plus the loop interval.
    assert(least >= quiet && most <= quiet + 50 + 2 * LOOP_MS && most >= least + 20);
    assert(board.has("[e8_scan] start snapshot scan: heap 0 free, 0 largest block\n"));
    assert(board.has("[e8_scan] start state: mode HEAT, setpoint 18.0 C, room 23.5 C\n"));
    assert(board.has(end_line(43, 43, 0, 0, 0, "complete")));
    assert(board.has("[e8_scan] end state: mode HEAT, setpoint 18.0 C, room 23.5 C\n"));
    board.run(100);
    assert(states.front() == "snapshot 1/43" && states.back() == "done: 43 answered");
  }
  std::cout << "Snapshot list checks passed\n";
}

static void snapshot_answer_checks() {
  // Lost once, lost twice, late, busy once, busy twice, not available. An
  // indoor and an outdoor number of each kind of trouble.
  for (const ReadSource source : {ReadSource::E8, ReadSource::OUTDOOR_E8, ReadSource::MONITOR}) {
    Board board;
    const auto list = numbers(source, 0x20, 9);
    SnapshotSetup snapshot(board, list, 250);
    board.behaviour = [](const Question &q, unsigned attempt) {
      Answer a;
      switch (q.number) {
        case 0x21: if (attempt == 1) a.kind = Answer::NONE; break;
        case 0x22: a.kind = Answer::NONE; break;
        case 0x23: a.delay = 3700; break;  // after the timeout, during the retry: both attempts answer
        case 0x24: if (attempt == 1) a.kind = Answer::A3; break;
        case 0x25: a.kind = Answer::A3; break;
        case 0x26: a.kind = Answer::A2; break;
        case 0x27: if (attempt == 1) a.delay = 2900; break;  // before the retry: taken for nothing
      }
      return a;
    };
    board.start_snapshot();
    board.run(60000);
    assert(!board.scan_.active && board.scan_.end == 1);
    const char *kind = source == ReadSource::E8 ? "E8" : source == ReadSource::OUTDOOR_E8 ? "out E8" : "mon";
    const auto line = [&](const std::string &rest) { return "[e8_scan] " + std::string(kind) + " " + rest; };
    for (const uint8_t n : {0x20, 0x21, 0x23, 0x24, 0x27, 0x28}) assert(board.lines(value_line({source, n})) == 1);
    assert(board.lines(line("22 no answer")) == 1);
    assert(board.lines(line("25 busy")) == 1 && board.lines(line("26 not available")) == 1);
    // The first attempt's late answer counts for the retry of 23; the retry's own
    // reaches no other number.
    for (const uint8_t n : {0x21, 0x22, 0x23, 0x24, 0x25, 0x27}) assert(board.count(source, n) == 2);
    for (const uint8_t n : {0x20, 0x26, 0x28}) assert(board.count(source, n) == 1);
    assert(board.has(end_line(9, 6, 1, 1, 1, "complete")));
    // Retries 1 s later; after a miss the next number waits longer.
    std::vector<uint32_t> start, end;
    std::vector<uint8_t> number;
    for (const auto &s : board.sent)
      if (const auto q = question_of(s.wire)) {
        start.push_back(s.start);
        number.push_back(q->number);
      }
    for (size_t i = 1; i < number.size(); ++i) {
      const uint32_t gap = start[i] - start[i - 1];
      if (number[i] == number[i - 1] && number[i] != 0x24 && number[i] != 0x25)
        assert(gap >= 2500 + 1000);  // timeout, then the retry delay
      if (number[i] == 0x23 && number[i - 1] == 0x22)
        assert(gap >= 2500 + (source == ReadSource::OUTDOOR_E8 ? 1000 : 2500));
    }
  }
  // A late answer of an indoor number is not taken for the next one.
  {
    Board board;
    SnapshotSetup snapshot(board, numbers(ReadSource::E8, 0x30, 3), 250);
    board.behaviour = [](const Question &q, unsigned attempt) {
      Answer a;
      if (q.number == 0x30) {
        if (attempt == 1)
          a.kind = Answer::NONE;
        else
          a.delay = 4000;  // 1.5 s after the retry was given up
      }
      return a;
    };
    board.start_snapshot();
    board.run(30000);
    assert(board.lines("[e8_scan] E8 30 no answer") == 1);
    assert(board.lines(value_line({ReadSource::E8, 0x31})) == 1 && board.lines(value_line({ReadSource::E8, 0x32})) == 1);
    assert(board.has(end_line(3, 2, 0, 0, 1, "complete")));
  }
  // Five numbers in a row without an answer end it; four don't.
  for (const unsigned silent : {4u, 5u}) {
    Board board;
    SnapshotSetup snapshot(board, numbers(ReadSource::OUTDOOR_E8, 0x40, 10), 250);
    board.behaviour = [silent](const Question &q, unsigned) {
      Answer a;
      if (q.number >= 0x41 && q.number < 0x41 + silent) a.kind = Answer::NONE;
      return a;
    };
    board.start_snapshot();
    board.run(90000);
    assert(!board.scan_.active);
    if (silent == 5) {
      assert(board.scan_.end == 2 && board.count(ReadSource::OUTDOOR_E8, 0x46) == 0);
      assert(board.has(end_line(6, 1, 0, 0, 5, "stopped: no answer 5 times in a row")));
    } else {
      assert(board.scan_.end == 1 && board.has(end_line(10, 6, 0, 0, 4, "complete")));
    }
  }
  std::cout << "Snapshot answer checks passed\n";
}

static void snapshot_stop_checks() {
  struct Reason {
    const char *stopped, *refused;
    std::function<void(Board &)> happen, undo;
  };
  const Reason reasons[] = {
      {"setting mode", "setting mode is active",
       [](Board &b) {
         b.set_setting_mode_guard(true);
         b.transmit(hex_bytes("A0 00 10 08 00 00 40 00 FE 00 61 00 10 FC"));
       },
       [](Board &b) { b.setting_guard_ = decltype(b.setting_guard_)::IDLE; }},
      {"a fault code is showing", "a fault code is showing", [](Board &b) { b.hm_check_code_ = 0x43; },
       [](Board &b) { b.hm_check_code_ = 0; }},
      {"a fault code is showing", "a fault code is showing", [](Board &b) { b.remote_error_active_ = true; },
       [](Board &b) { b.remote_error_active_ = false; }},
      {"read-only mode", "read-only mode is on", [](Board &b) { b.set_read_only(true); },
       [](Board &b) { b.set_read_only(false); }},
      {"the board is not registered", "the board is not registered yet", [](Board &b) { b.booting(); b.boot_millis_ -= 45000; },
       [](Board &b) { b.announce_ack_received_ = true; }},
      {"stopped", nullptr, [](Board &b) { b.stop_monitor_scan(); }, [](Board &) {}},
  };
  for (const auto &r : reasons) {
    Board board;
    SnapshotSetup snapshot(board, numbers(ReadSource::E8, 0x10, 30), 250);
    board.start_snapshot();
    board.run(3000);
    assert(board.scan_.active);
    r.happen(board);
    board.run(500);
    assert(!board.scan_.active && board.scan_.end == 2);
    assert(board.has(std::string("stopped: ") + r.stopped + ";"));
    const size_t asked = board.asked().size();
    board.run(20000);
    assert(board.asked().size() == asked);
    if (r.refused == nullptr)
      continue;
    // Nor does it start while the reason lasts.
    board.start_snapshot();
    assert(!board.scan_.active && board.has(std::string("snapshot scan not started: ") + r.refused + "\n"));
    r.undo(board);
    board.run(2000);
    board.start_snapshot();
    assert(board.scan_.active);
  }
  // One scan or snapshot at a time.
  {
    Board board;
    SnapshotSetup snapshot(board, SHORT_LIST);
    board.set_monitor_scan_range(0, 3);
    board.start_snapshot();
    board.start_monitor_scan();
    assert(board.has("SCAN refused: a scan is already running"));
    assert(board.scan_.kind == ScanKind::SNAPSHOT);
    board.run(30000);
    board.start_monitor_scan();
    board.start_snapshot();
    assert(board.has("snapshot scan not started: a scan is already running\n"));
  }
  // A power or mode change is logged and doesn't stop it.
  {
    Board board;
    SnapshotSetup snapshot(board, SHORT_LIST);
    board.start_snapshot();
    board.run(2000);
    board.mode = climate::CLIMATE_MODE_OFF;
    board.run(1000);
    board.target_temperature = 20.0f;
    board.run(30000);
    assert(board.scan_.end == 1 && board.has(end_line(10, 10, 0, 0, 0, "complete")));
    assert(board.lines("[e8_scan] change: mode HEAT -> OFF, setpoint 18.0 -> 18.0 C") == 1);
    assert(board.lines("[e8_scan] change: mode OFF -> OFF, setpoint 18.0 -> 20.0 C") == 1);
  }
  std::cout << "Snapshot stop checks passed\n";
}

// Commands and the 55 report in the middle of a snapshot, on the wall head.
static void snapshot_command_checks() {
  Board board(0x03, 0x40);
  SnapshotSetup snapshot(board, numbers(ReadSource::E8, 0x10, 20), 250);
  board.start_snapshot();
  board.run(3000);
  const size_t before = board.sent.size();
  {
    auto call = board.make_call();
    call.set_target_temperature(24.0f);
    call.perform();
  }
  board.send_regular_remote_temperature_();
  board.run(30000);
  assert(board.scan_.end == 1 && board.has(end_line(20, 20, 0, 0, 0, "complete")) && board.collisions == 0);
  // Both go out next, after the question already out, and before further ones.
  std::vector<uint8_t> order;
  for (size_t i = before; i < board.sent.size(); ++i) order.push_back(board.sent[i].wire[2]);
  auto first_question = std::find(order.begin(), order.end(), 0x15);
  const size_t command = std::find(order.begin(), order.end(), 0x11) - order.begin();
  const size_t report = std::find(order.begin(), order.end(), 0x55) - order.begin();
  assert(command < order.size() && report < order.size());
  assert(first_question - order.begin() == 0 || command == 0);
  assert(command <= 1 && report <= 2);
  // quiet_time is for the snapshot's own questions only.
  for (size_t i = before; i < board.sent.size(); ++i) {
    const auto &s = board.sent[i];
    if (s.wire[2] == 0x11 || s.wire[2] == 0x55) assert(s.quiet >= 500);
  }
  std::cout << "Snapshot command checks passed\n";
}

// Ordinary polling before, during and after.
static void snapshot_polling_checks() {
  Board board;
  SnapshotSetup snapshot(board, numbers(ReadSource::E8, 0x10, 20) + numbers(ReadSource::OUTDOOR_E8, 0x10, 10));
  const Question polled[] = {{ReadSource::MONITOR, 0x10}, {ReadSource::E8, 0x10}, {ReadSource::OUTDOOR_E8, 0x10},
                             {ReadSource::MONITOR, 0x68}, {ReadSource::E8, 0x94}, {ReadSource::OUTDOOR_E8, 0x47}};
  uint32_t first = 1000;
  for (const auto &q : polled) board.sensor(q.source, q.number, 20000, first += 10);
  // Pressed while the first question is out and the others wait.
  board.run(1100);
  assert(board.sensor_query_outstanding_ && board.pending_count_ == 5);
  board.start_snapshot();
  const size_t at_start = board.sent.size();
  assert(board.pending_count_ == 5);
  uint32_t ended = 0;
  while (board.scan_.active) board.step();
  ended = board.elapsed();
  // Only the snapshot's questions went out meanwhile, and the one already out was published.
  assert(questions_from(board, at_start).size() == 30 && board.pending_count_ == 5);
  assert(board.polled[0]->values.size() == 1);
  board.run(65000 - ended);
  assert(board.sensor_query_timeouts_ == 0 && board.scan_.end == 1);
  for (size_t i = 0; i < 6; ++i) {
    auto &p = *board.polled[i];
    assert(p.values.size() >= 2);
    const auto bytes = value_of(p.q);
    uint32_t raw = 0;
    for (const uint8_t b : bytes) raw = (raw << 8) | b;
    for (const float v : p.values) assert(v == float(raw));
  }
  std::cout << "Snapshot polling checks passed\n";
}

// A wired remote that asks its own questions, after 139 to 180 ms of quiet, and
// gets the unit's answers.
struct WiredRemote {
  Board &board;
  uint32_t every, next, wait{139};
  unsigned asked{0};
  WiredRemote(Board &b, uint32_t every) : board(b), every(every), next(g_sim_ms + 500) {}
  void run(uint32_t ms) {
    for (const uint32_t end = g_sim_ms + ms; int32_t(end - g_sim_ms) > 0;) {
      board.step();
      if (int32_t(g_sim_ms - next) < 0 || !board.wire.empty() || g_sim_ms - board.last_byte_ms < wait)
        continue;
      wait = 139 + (wait - 139 + 17) % 42;
      next = g_sim_ms + every;
      const Question q = asked % 3 == 0   ? Question{ReadSource::MONITOR, 0xEE}
                         : asked % 3 == 1 ? Question{ReadSource::E8, 0xED}
                                          : Question{ReadSource::OUTDOOR_E8, 0xEC};
      ++asked;
      const uint8_t me = 0x42, unit = board.unit_address;
      std::vector<uint8_t> frame;
      if (q.source == ReadSource::E8)
        frame = classic(me, unit, 0x15, {0x08, 0xE8, 0x00, 0x01, 0x00, q.number});
      else if (q.source == ReadSource::MONITOR)
        frame = classic(me, unit, 0x17, {0x08, 0x80, 0xEF, 0x00, 0x2C, 0x08, 0x00, q.number});
      else
        frame = classic(me, unit, 0x17, {0x08, 0x80, 0xEF, 0x00, 0xE8, 0x00, 0x00, 0x00, q.number});
      board.transmit(frame);
      board.transmit(answer_frame(unit, me, q, Answer{Answer::VALUE, {0x77, 0x77}}), ANSWER_DELAY_MS);
    }
  }
};

static void snapshot_other_remote_checks() {
  for (const uint32_t quiet : {500u, 250u}) {
    Board board;
    const auto list = numbers(ReadSource::MONITOR, 0x10, 10) + numbers(ReadSource::E8, 0x10, 20) +
                      numbers(ReadSource::OUTDOOR_E8, 0x10, 20);
    SnapshotSetup snapshot(board, list, quiet);
    WiredRemote remote(board, 1300);
    board.start_snapshot();
    remote.run(90000);
    // The two can still start within one byte time of each other; the retry covers it.
    assert(!board.scan_.active && board.scan_.end == 1 && remote.asked > 30 && board.collisions <= 3);
    assert(board.has(end_line(50, 50, 0, 0, 0, "complete")) && !board.has("77 77"));
    for (const auto &q : list) assert(board.lines(value_line(q)) == 1);
  }
  std::cout << "Snapshot with another remote checks passed\n";
}

static void snapshot_partial_message_checks() {
  // The unit starts a long message 100 ms after an answer, and stalls in its
  // middle for longer than the quiet time.
  for (const bool stall : {true, false}) {
    Board board;
    SnapshotSetup snapshot(board, numbers(ReadSource::E8, 0x10, 5), 250);
    board.pings = false;
    board.packet_min_wait_millis_ = 600;
    board.start_snapshot();
    while (board.asked().size() < 2) board.step();
    board.run(150);
    const auto message = classic(0x00, 0xFE, 0x58, std::vector<uint8_t>(20, 0x55));
    uint32_t done;
    if (stall) {
      board.trickle({message.begin(), message.begin() + 10}, 100, 5);
      board.trickle({message.begin() + 10, message.end()}, 100 + 45 + 400, 5);
      done = g_sim_ms + 545 + (message.size() - 11) * 5;
    } else {
      // Bytes 30 ms apart: at no loop is one waiting every time.
      board.trickle(message, 100, 30);
      done = g_sim_ms + 100 + (message.size() - 1) * 30;
    }
    const size_t sent = board.sent.size();
    while (board.sent.size() == sent) board.step();
    assert(int32_t(board.sent.back().start - done) >= 250);
    board.run(30000);
    assert(board.scan_.end == 1 && board.has(end_line(5, 5, 0, 0, 0, "complete")));
  }
  // Bytes that never make a frame: the quiet is counted from the last of them.
  {
    Board board;
    SnapshotSetup snapshot(board, numbers(ReadSource::E8, 0x10, 5), 500);
    board.pings = false;
    board.start_snapshot();
    while (board.asked().size() < 2) board.step();
    board.run(150);
    board.transmit({0x00, 0x41, 0x58, 0x30, 0x01}, 100);
    const size_t sent = board.sent.size();
    while (board.sent.size() == sent) board.step();
    assert(board.sent.back().quiet >= 500);
    board.run(30000);
    assert(board.scan_.end == 1);
  }
  std::cout << "Snapshot partial message checks passed\n";
}

static void snapshot_hourly_checks() {
  Board board;
  SnapshotSetup snapshot(board, SHORT_LIST);
  board.pings = false;
  board.boot_millis_ = g_sim_ms;
  board.announce_ack_received_ = true;
  board.run(300000);
  assert(board.asked().empty() && board.log.empty());  // off by default
  board.boot_millis_ = g_sim_ms;
  const uint32_t boot = board.elapsed();
  flip(snapshot.sw, true);
  board.run(119000);
  assert(board.asked().empty());
  board.run(2000);
  assert(board.asked().size() > 0 && board.asked().front().at - boot >= 120000);
  board.run(20000);
  assert(board.lines("[e8_scan] start snapshot scan: heap 0 free, 0 largest block") == 1);
  board.run(3600000);
  assert(board.lines("[e8_scan] start snapshot scan: heap 0 free, 0 largest block") == 2);
  // A turn that can't start is skipped and logged; the next comes an hour later.
  board.hm_check_code_ = 0x43;
  board.run(3600000);
  assert(board.lines("[e8_scan] snapshot every hour: turn skipped, a fault code is showing") == 1);
  board.hm_check_code_ = 0;
  board.run(1800000);
  assert(board.lines("[e8_scan] start snapshot scan: heap 0 free, 0 largest block") == 2);
  board.run(1800000);
  assert(board.lines("[e8_scan] start snapshot scan: heap 0 free, 0 largest block") == 3);
  flip(snapshot.sw, false);
  board.run(7200000);
  assert(board.lines("[e8_scan] start snapshot scan: heap 0 free, 0 largest block") == 3);
  std::cout << "Snapshot hourly checks passed\n";
}

// 18 sensor questions a minute and 12 watched numbers, a ping every 5 s and a
// wired remote on the bus. Prints what it finds. The remote's 2137 ms is out of
// step with the sensors: in step, it keeps starting in the one byte time before
// the board can hear it.
static void load_checks() {
  Board board;
  std::vector<Question> watched = numbers(ReadSource::MONITOR, 0x50, 3) + numbers(ReadSource::E8, 0x90, 6) +
                                  numbers(ReadSource::OUTDOOR_E8, 0x1B, 3);
  WatchSetup watch(board, watched);
  for (uint8_t i = 0; i < 18; ++i)
    board.sensor(i % 3 == 2 ? ReadSource::E8 : ReadSource::MONITOR, 0x20 + i, 60000, 15000 + i * 2000);
  WiredRemote remote(board, 2137);
  remote.run(60000);
  flip(watch.sw, true);
  remote.run(60000);
  const size_t before = board.asked().size();
  board.deepest_queue = 0;
  remote.run(600000);
  const size_t asked = board.asked().size() - before;
  std::cout << "Load: " << asked / 10.0 << " questions a minute, deepest queue " << board.deepest_queue
            << ", timeouts " << board.sensor_query_timeouts_ << ", collisions " << board.collisions << std::endl;
  assert(asked >= 299 && asked <= 301 && board.sensor_query_timeouts_ == 0 && board.deepest_queue < 8);
  for (auto &p : board.polled) assert(p->values.size() >= 11);
  for (const auto &q : watched) assert(board.count(q.source, q.number) >= 10);
}

static void time_checks() {
  const auto list = numbers(ReadSource::E8, 0x80, 21) + numbers(ReadSource::OUTDOOR_E8, 0x01, 86);
  for (const bool other : {false, true}) {
    for (const uint32_t quiet : {500u, 250u}) {
      Board board;
      SnapshotSetup snapshot(board, list, quiet);
      WiredRemote remote(board, 2000);
      board.start_snapshot();
      const uint32_t from = board.elapsed();
      while (board.scan_.active) {
        if (other)
          remote.run(10);
        else
          board.step();
      }
      assert(board.scan_.end == 1 && (other ? board.collisions <= 5 : board.collisions == 0));
      std::cout << "Snapshot of 21 indoor and 86 outdoor, quiet_time " << quiet << " ms"
                << (other ? ", wired remote every 2 s: " : ": ") << (board.elapsed() - from) / 1000.0 << " s, collisions "
                << board.collisions << std::endl;
    }
  }
}

// monitor_scan's E8 buttons: 00 to FF of one source.
static void e8_scan_checks() {
  for (const ReadSource source : {ReadSource::E8, ReadSource::OUTDOOR_E8}) {
    const bool outdoor = source == ReadSource::OUTDOOR_E8;
    const std::string kind = outdoor ? "out E8" : "E8", name = outdoor ? "scan outdoor E8" : "scan E8";
    Board board(0x03, 0x40);
    text_sensor::TextSensor progress;
    std::vector<std::string> states;
    progress.add_on_state_callback([&](const std::string &s) { states.push_back(s); });
    board.set_monitor_scan_progress(&progress);
    board.behaviour = [](const Question &q, unsigned attempt) {
      Answer a;
      if (q.number == 0x10) a.kind = Answer::A2;
      if (q.number == 0x11 && attempt == 1) a.kind = Answer::A3;
      if (q.number == 0x12) a.kind = Answer::NONE;
      return a;
    };
    board.sensor(ReadSource::MONITOR, 0x68, 20000, 1000);
    board.run(5000);
    const size_t before = board.sent.size();
    board.start_e8_scan(source);
    const uint32_t from = board.elapsed();
    board.run(60000);
    {
      auto call = board.make_call();
      call.set_target_temperature(24.0f);
      call.perform();
    }
    while (board.scan_.active) board.step();
    const uint32_t took = board.elapsed() - from;
    assert(board.scan_.end == 1 && board.collisions == 0);
    // 00 to FF once each (11 twice), and none of the sensor's questions meanwhile.
    const auto asked = questions_from(board, before);
    assert(asked.size() == 257);
    for (const auto &q : asked) assert(q.first.source == source);
    for (unsigned n = 0; n <= 0xFF; ++n) assert(board.count(source, n) == (n == 0x11 ? 2u : 1u));
    assert(board.lines("[e8_scan] " + kind + " 10 not available") == 1);
    assert(board.lines("[e8_scan] " + kind + " 12 no answer") == 1);
    assert(board.lines(value_line({source, 0x11})) == 1 && board.lines(value_line({source, 0xFE})) == 1);
    assert(board.has("[e8_scan] start " + name + ": heap 0 free, 0 largest block\n"));
    assert(board.has("end " + name + ": asked 256, value 254, not available 1, busy 0, no answer 1, complete;"));
    // The command and the temperature reports went out during it.
    size_t commands = 0, reports = 0;
    for (size_t i = before; i < board.sent.size(); ++i) {
      commands += board.sent[i].wire[2] == 0x11;
      reports += board.sent[i].wire[2] == 0x55;
    }
    assert(commands == 1 && reports >= 8 && took > 180000);
    board.run(30000);
    assert(states.front() == (outdoor ? "outdoor E8 1/256" : "E8 1/256") && states.back() == "done: 254 answered");
    assert(board.polled[0]->values.size() >= 2 && board.sensor_query_timeouts_ == 0);
    std::cout << "Full " << name << ": " << took / 1000 << " s" << std::endl;
  }
  // The same reasons stop it, and the stop button.
  {
    Board board;
    board.hm_check_code_ = 0x43;
    board.start_e8_scan(ReadSource::E8);
    assert(!board.scan_.active && board.has("scan E8 not started: a fault code is showing\n"));
    board.hm_check_code_ = 0;
    board.start_e8_scan(ReadSource::OUTDOOR_E8);
    board.run(5000);
    board.start_e8_scan(ReadSource::E8);
    assert(board.has("scan E8 not started: a scan is already running\n"));
    board.stop_monitor_scan();
    assert(!board.scan_.active && board.has("stopped: stopped;"));
  }
  std::cout << "E8 scan checks passed\n";
}

// E8 number FF is an ordinary number: only monitor code FF is a command. It is
// also the value that marks "no question" for monitor codes.
static void e8_number_ff_checks() {
  struct Bus {
    FrameFormat format;
    bool hm_answers;
  };
  for (const Bus bus : {Bus{FrameFormat::NORMAL, false}, Bus{FrameFormat::HM, false}, Bus{FrameFormat::HM, true}})
    for (const ReadSource source : {ReadSource::E8, ReadSource::OUTDOOR_E8})
      for (const bool refused : {false, true}) {
        const bool outdoor = source == ReadSource::OUTDOOR_E8;
        const Question ff{source, 0xFF};
        const std::string line = refused ? std::string("[e8_scan] ") + (outdoor ? "out E8" : "E8") + " FF not available"
                                         : value_line(ff);
        const std::string watched = "[e8_watch]" + line.substr(line.find(' '));
        const std::vector<uint8_t> value = value_of(ff);
        const auto setup = [&](Board &board) {
          board.behaviour = [&board, &bus, ff, outdoor, refused](const Question &q, unsigned) {
            Answer a;
            if (q.number == ff.number && refused) a.kind = Answer::A2;
            if (!bus.hm_answers) return a;
            if (a.kind == Answer::VALUE) a.value = value_of(q);
            const auto f = answer_frame(board.unit_address, board.board_address, q, a);
            board.transmit(hm_from_unit(board.unit_address, board.board_address, outdoor ? 0x1A : 0x18,
                                        std::vector<uint8_t>(f.begin() + 4, f.end() - 1)),
                           ANSWER_DELAY_MS);
            a.kind = Answer::NONE;
            return a;
          };
        };
        // A sensors: entry.
        {
          Board board(0x00, 0x41, bus.format);
          setup(board);
          board.sensor(source, 0xFF, 10000, 500);
          board.run(25000);
          assert(board.count(source, 0xFF) == 3 && board.sensor_query_timeouts_ == 0);
          if (refused)
            assert(board.polled[0]->values.empty() && board.monitor_backoff_(0xFF, source)->misses == 3);
          else
            assert(board.polled[0]->values == std::vector<float>(3, outdoor ? 0xABFF : 0xA5));
        }
        // watch:
        {
          Board board(0x00, 0x41, bus.format);
          setup(board);
          WatchSetup watch(board, {ff}, 10000);
          flip(watch.sw, true);
          board.run(25000);
          assert(board.lines(watched) == 3 && board.sensor_query_timeouts_ == 0);
        }
        // snapshot:
        {
          Board board(0x00, 0x41, bus.format);
          setup(board);
          SnapshotSetup snapshot(board, {ff, {source, 0x01}});
          board.run(1000);
          assert(board.start_snapshot());
          board.run(20000);
          assert(board.scan_.end == 1 && board.count(source, 0xFF) == 1);
          assert(board.lines(line) == 1 && board.lines(value_line({source, 0x01})) == 1);
        }
        // The scan's last number.
        {
          Board board(0x00, 0x41, bus.format);
          setup(board);
          board.run(1000);
          assert(board.start_e8_scan(source));
          while (board.scan_.active) board.step();
          assert(board.scan_.end == 1 && board.count(source, 0xFF) == 1 && board.lines(line) == 1);
          assert(board.has(std::string("asked 256, value ") + (refused ? "255, not available 1" : "256, not available 0") +
                           ", busy 0, no answer 0, complete;"));
        }
      }
  // Monitor code FF stays unasked on an HM bus, with E8 number FF waiting or not.
  Board board;
  assert(board.enqueue_sensor_query_(0xFF, ReadSource::E8) && board.enqueue_sensor_query_(0xFF, ReadSource::OUTDOOR_E8));
  assert(!board.enqueue_sensor_query_(0xFF, ReadSource::MONITOR) && board.pending_count_ == 2);
  board.run(10000);
  assert(board.count(ReadSource::MONITOR, 0xFF) == 0 && board.count(ReadSource::E8, 0xFF) == 1 &&
         board.count(ReadSource::OUTDOOR_E8, 0xFF) == 1);
  std::cout << "E8 number FF checks passed\n";
}

static void snapshot_checks() {
  e8_scan_checks();
  e8_number_ff_checks();
  snapshot_full_checks();
  snapshot_answer_checks();
  snapshot_stop_checks();
  snapshot_command_checks();
  snapshot_polling_checks();
  snapshot_other_remote_checks();
  snapshot_partial_message_checks();
  snapshot_hourly_checks();
  load_checks();
  time_checks();
}

}  // namespace bus_sim
