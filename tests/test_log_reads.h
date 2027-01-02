// `sensors:` entries without "sensor": asked like any other, answered only in
// the log. Included by test_estia_telemetry.cpp after test_bus_sim.h.
#pragma once

#include <cstdarg>
#include <string>
#include <vector>

// The runner links with --wrap, so that the component's own log lines can be read.
static std::vector<std::string> *g_log_lines = nullptr;

extern "C" void __wrap__ZN7esphome15esp_log_printf_EiPKciS1_z(int, const char *, int, const char *format, ...) {
  if (g_log_lines == nullptr)
    return;
  char text[256];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  g_log_lines->push_back(text);
}

// ESPHome 2026.12 sends a line with no arguments here instead.
extern "C" void __wrap__ZN7esphome12esp_log_str_EiPKciS1_(int, const char *, int, const char *text) {
  if (g_log_lines != nullptr)
    g_log_lines->push_back(text);
}

namespace bus_sim {

struct LogLines {
  std::vector<std::string> all;
  LogLines() { g_log_lines = &all; }
  ~LogLines() { g_log_lines = nullptr; }
  size_t count(const std::string &line) const { return std::count(all.begin(), all.end(), line); }
  size_t containing(const std::string &text) const {
    return std::count_if(all.begin(), all.end(), [&](const std::string &l) { return l.find(text) != std::string::npos; });
  }
};

// A classic 1A for another remote is still taken as our reply, with one warning
// per destination. None for our own replies, or on HM.
static void other_dest_warning_checks() {
  const char *const ours = "00 41 1A 07 80 EF 80 00 2C 00 CC";
  const char *const theirs = "00 40 1A 07 80 EF 80 00 2C 00 22";
  const char *const theirs_a2 = "00 42 1A 07 80 EF 80 00 A2 00 2C";
  const char *const warning = "taken as our reply";
  {
    e8_test::Board board(FrameFormat::NORMAL);
    auto &values = board.add(ReadSource::MONITOR, 0x60);
    LogLines lines;
    const auto answer = [&](const DataFrame &reply) {
      board.ask(0x60, ReadSource::MONITOR);
      assert(board.receive_data_frame(&reply));
    };
    answer(classic_reply(ours));
    assert(lines.containing(warning) == 0);
    answer(classic_reply(theirs));
    assert(values.size() == 2 && values.back() == 34.0f && !board.sensor_query_outstanding_);
    assert(lines.containing("1A for 0x40 taken as our reply (we are 0x41, query 0x60): "
                            "00:40:1A:07:80:EF:80:00:2C:00:22:BC") == 1);
    answer(classic_reply(theirs));
    assert(values.size() == 3 && lines.containing(warning) == 1);
    answer(classic_reply(theirs_a2));
    assert(board.monitor_backoff_(0x60, ReadSource::MONITOR)->misses == 1 && lines.containing(warning) == 2);
    // Nothing asked: not taken, so nothing to say.
    const auto stray = classic_reply("00 43 1A 07 80 EF 80 00 2C 00 22");
    assert(board.receive_data_frame(&stray));
    assert(values.size() == 3 && lines.containing(warning) == 2);
  }
  e8_test::Board hm(FrameFormat::HM);
  auto &values = hm.add(ReadSource::MONITOR, 0x60);
  LogLines lines;
  hm.ask(0x60, ReadSource::MONITOR);
  const auto reply = classic_reply(theirs);
  assert(hm.receive_data_frame(&reply));
  assert(values.empty() && hm.sensor_query_outstanding_ && lines.containing(warning) == 0);
}

// Through setup()'s own timers, so the schedule is the real one.
static void log_only_checks() {
  SchedulerScope scope;
  Board board;
  LogLines lines;
  const Question reads[] = {{ReadSource::MONITOR, 0x68}, {ReadSource::E8, 0x90}, {ReadSource::OUTDOOR_E8, 0x1B},
                            {ReadSource::E8, 0x84}};
  for (const auto &q : reads)
    board.add_polled_sensor(q.number, 1.0f, 60000, nullptr, uint8_t(MonitorScale::AUTO), q.source);
  board.behaviour = [](const Question &q, unsigned) {
    Answer a;
    if (q.source == ReadSource::OUTDOOR_E8) a.value = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
    if (q.number == 0x84) a.kind = Answer::A2;
    return a;
  };
  board.start_scheduled();
  // ESPHome runs a new interval a few seconds after it is set, so each entry is
  // asked twice near boot, as entries with sensors are. Count after that.
  board.run(60000);
  std::vector<size_t> before;
  for (const auto &q : reads) before.push_back(board.count(q.source, q.number));
  board.run(300000);
  for (size_t i = 0; i < 3; ++i) assert(board.count(reads[i].source, reads[i].number) == before[i] + 5);
  assert(lines.count("Monitor id=0x68 raw=0x0168 (HM)") == board.count(ReadSource::MONITOR, 0x68));
  assert(lines.count("E8 id=0x90 raw=CA") == board.count(ReadSource::E8, 0x90));
  assert(lines.count("Outdoor E8 id=0x1B raw=010203040506") == board.count(ReadSource::OUTDOOR_E8, 0x1B));
  assert(lines.containing("doesn't fit") == 0 && lines.containing("rejected") == 0);
  // Refused: said once, then asked at most every 30 minutes, like any entry.
  assert(board.count(ReadSource::E8, 0x84) == 3);
  assert(lines.count("E8 id=0x84 not available (A2 3 times); polling it every 30 min") == 1);
  assert(board.sensor_query_timeouts_ == 0 && board.collisions == 0);
}

// A temperature code with no reading: nothing to reject, the line shows it.
static void log_only_monitor_checks() {
  for (const bool hm_unit : {true, false}) {
    SchedulerScope scope;
    Board board;
    if (!hm_unit) board.set_monitor_temperature_unit(uint8_t(MonitorUnit::LEGACY));
    LogLines lines;
    board.add_polled_sensor(0x03, 1.0f, 60000, nullptr);
    board.behaviour = [](const Question &, unsigned) {
      Answer a;
      a.value = {0xFF, 0xE1};
      return a;
    };
    board.start_scheduled();
    board.run(30000);
    assert(lines.containing("rejected") == 0);
    const size_t asked = board.count(ReadSource::MONITOR, 0x03);
    assert(asked >= 1 && lines.containing(hm_unit ? "Monitor id=0x03 raw=0xFFE1 (HM)" : "Sensor id=0x03 raw=0xFFE1") == asked);
  }
}

// One number in several entries is asked once per interval, by the fastest of
// them, and every sensor gets the answer.
static void listed_twice_checks() {
  struct Case {
    uint32_t log_only, with_sensor;
    bool sensor_first;
  };
  for (const Case &c : {Case{60000, 60000, false}, Case{60000, 60000, true}, Case{60000, 300000, true},
                        Case{300000, 60000, false}}) {
    for (const Question q : {Question{ReadSource::MONITOR, 0x0E}, Question{ReadSource::E8, 0x90},
                             Question{ReadSource::OUTDOOR_E8, 0x1B}}) {
      SchedulerScope scope;
      Board board;
      sensor::Sensor sensor;
      std::vector<float> values;
      sensor.add_on_state_callback([&](float v) { values.push_back(v); });
      const auto add = [&](bool published) {
        board.add_polled_sensor(q.number, 1.0f, published ? c.with_sensor : c.log_only, published ? &sensor : nullptr,
                                uint8_t(MonitorScale::RAW), q.source);
      };
      add(c.sensor_first);
      add(!c.sensor_first);
      board.start_scheduled();
      board.run(60000);
      const size_t before = board.count(q.source, q.number);
      assert(before >= 1 && before <= 2 && values.size() == before);
      board.run(600000);
      assert(board.count(q.source, q.number) == before + 10 && values.size() == before + 10);
    }
  }
  // The same number from another source is another question.
  SchedulerScope scope;
  Board board;
  for (const ReadSource source : {ReadSource::MONITOR, ReadSource::E8, ReadSource::OUTDOOR_E8})
    board.add_polled_sensor(0x20, 1.0f, 60000, nullptr, 0, source);
  board.start_scheduled();
  board.run(22000);  // one turn each: 15, 17 and 19 s
  for (const ReadSource source : {ReadSource::MONITOR, ReadSource::E8, ReadSource::OUTDOOR_E8})
    assert(board.count(source, 0x20) >= 1);
}

static void log_read_checks() {
  other_dest_warning_checks();
  log_only_checks();
  log_only_monitor_checks();
  listed_twice_checks();
  std::cout << "Log-only read checks passed\n";
}

}  // namespace bus_sim
