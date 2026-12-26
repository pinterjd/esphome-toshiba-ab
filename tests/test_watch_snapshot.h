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

}  // namespace bus_sim
