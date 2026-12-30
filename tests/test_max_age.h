// report_sensor_temp's max_age. Included by test_estia_telemetry.cpp after
// test_report_fallback.h.
#pragma once

namespace max_age_test {

constexpr uint32_t MAX_AGE = 15 * 60 * 1000;
constexpr uint32_t MINUTE = 60 * 1000;
using Source = TestEstia::ReportSource;

struct Unit : report_test::Unit {
  sensor::Sensor beat;
  explicit Unit(bool heartbeat) {
    set_ext_temp_source(&room);
    set_ext_temp_max_age(MAX_AGE);
    if (heartbeat) set_ext_temp_heartbeat(&beat);
  }
  // Time passing, with the 1 s timer.
  void pass(uint32_t ms) {
    for (; ms >= 1000; ms -= 1000) {
      g_sim_ms += 1000;
      ext_temp_age_tick_();
    }
    g_sim_ms += ms;
  }
  bool used() { return std::isfinite(ext_temp_value_()); }
};

static void expiry_and_recovery_checks() {
  Unit unit(false);
  unit.watch_ext_temp_age_();
  unit.pass(MAX_AGE * 2);
  assert(!unit.ext_temp_expired_);  // no value yet: nothing to expire
  unit.room.publish_state(21.0f);
  unit.ta(24.0f);
  assert(unit.report() == report_payload(21.0f));
  unit.pass(MAX_AGE - 1000);
  assert(unit.used());
  unit.pass(1000);
  assert(!unit.used() && unit.ext_temp_expired_);
  unit.ta(24.0f);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::TA);
  // With TA stale too, the last TA is resent, never the expired value.
  unit.pass(TA_LAST_GOOD_MAX_AGE_MS);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::LAST_TA);
  unit.room.publish_state(NAN);  // no sign of life
  assert(unit.ext_temp_expired_);
  unit.room.publish_state(21.0f);  // the same value again is one
  assert(!unit.ext_temp_expired_ && unit.report() == report_payload(21.0f));
}

// A live source in a steady room: the value never changes, the heartbeat does.
static void steady_source_checks() {
  {
    Unit unit(true);
    unit.watch_ext_temp_age_();
    unit.room.publish_state(21.0f);
    unit.beat.publish_state(100.0f);
    for (int minute = 1; minute <= 180; ++minute) {
      unit.pass(MINUTE);
      unit.beat.publish_state(100.0f + minute / 10 * 10);  // the source reports every 10 min
      assert(unit.used());
    }
  }
  {
    // A sensor on the board publishes the same value over and over.
    Unit unit(false);
    unit.watch_ext_temp_age_();
    for (int minute = 0; minute < 180; ++minute) {
      unit.room.publish_state(21.0f);
      unit.pass(MINUTE);
      assert(unit.used());
    }
  }
}

// After a reboot Home Assistant sends a dead source's last state, and the same
// again on every reconnection.
static void dead_after_reboot_checks() {
  Unit unit(true);
  // The values are already there when the component starts.
  unit.room.publish_state(21.0f);
  unit.beat.publish_state(100.0f);
  unit.watch_ext_temp_age_();
  unit.pass(MAX_AGE - 1000);
  assert(unit.used());  // the first value starts the clock
  unit.room.publish_state(21.0f);
  unit.beat.publish_state(100.0f);
  unit.beat.publish_state(NAN);
  unit.beat.publish_state(100.0f);
  unit.pass(1000);
  assert(!unit.used());
  // A change of the source's value is not the heartbeat's.
  unit.room.publish_state(22.0f);
  assert(!unit.used());
  unit.beat.publish_state(115.0f);
  assert(unit.used());
}

// A heartbeat that arrives first starts the clock, and its first value is not
// a change.
static void heartbeat_first_checks() {
  Unit unit(true);
  unit.watch_ext_temp_age_();
  unit.pass(MINUTE);
  unit.room.publish_state(21.0f);
  unit.pass(MINUTE);
  unit.beat.publish_state(100.0f);
  unit.pass(MAX_AGE - MINUTE);
  assert(!unit.used());
}

// A value the report holds, with no fresh TA: until max_age after the sensor's
// last sign of life, then the last TA, however old.
static void held_value_checks() {
  for (bool expire_by_unavailable : {false, true}) {
    Unit unit(false);
    unit.watch_ext_temp_age_();
    unit.ta(24.0f);
    unit.pass(TA_LAST_GOOD_MAX_AGE_MS);
    unit.room.publish_state(21.0f);
    assert(unit.report() == report_payload(21.0f));
    if (expire_by_unavailable) {
      unit.room.publish_state(NAN);
      assert(unit.report() == report_payload(21.0f) && unit.report_source_ == Source::HELD_EXTERNAL);
    }
    unit.pass(MAX_AGE - 1000);
    assert(unit.report() == report_payload(21.0f));
    unit.pass(1000);
    assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::LAST_TA);
    // Recovery, and the held value again.
    unit.room.publish_state(20.0f);
    assert(unit.report() == report_payload(20.0f) && unit.report_source_ == Source::EXTERNAL_SENSOR);
    unit.room.publish_state(NAN);
    assert(unit.report() == report_payload(20.0f) && unit.report_source_ == Source::HELD_EXTERNAL);
  }
}

// A heartbeat that goes on while the sensor is unavailable, or reads out of
// range, keeps the sensor alive but not the value the report holds.
static void held_heartbeat_checks() {
  for (float unusable : {NAN, 68.0f}) {
    Unit unit(true);
    unit.watch_ext_temp_age_();
    unit.ta(24.0f);
    unit.pass(TA_LAST_GOOD_MAX_AGE_MS);
    unit.room.publish_state(21.0f);
    unit.beat.publish_state(1.0f);
    unit.beat.publish_state(2.0f);
    assert(unit.report() == report_payload(21.0f));
    unit.room.publish_state(unusable);
    for (int minute = 1; minute <= 30; ++minute) {
      unit.pass(MINUTE);
      unit.beat.publish_state(2.0f + minute);
      const int sent = unit.report();
      if (minute < 15)
        assert(sent == report_payload(21.0f));
      else if (minute > 15)
        assert(sent == report_payload(23.5f) && unit.report_source_ == Source::LAST_TA);
    }
    assert(!unit.ext_temp_expired_);
    unit.room.publish_state(20.0f);
    assert(unit.report() == report_payload(20.0f));
  }
}

// No TA ever: the held value until max_age, then 60 s of nothing, the setpoint.
static void held_no_ta_checks() {
  Unit unit(false);
  unit.watch_ext_temp_age_();
  unit.room.publish_state(21.0f);
  assert(unit.report() == report_payload(21.0f));
  unit.room.publish_state(NAN);
  unit.pass(MAX_AGE - 1000);
  assert(unit.report() == report_payload(21.0f));
  unit.pass(1000);
  assert(unit.report() == -1);
  unit.pass(REPORT_SETPOINT_DELAY_MS);
  assert(unit.report() == report_payload(29.0f) && unit.report_source_ == Source::SETPOINT);
  unit.room.publish_state(21.0f);
  assert(unit.report() == report_payload(21.0f));
  // The sensor dies again: the wait starts again.
  unit.pass(MAX_AGE);
  assert(unit.report() == -1);
  unit.pass(REPORT_SETPOINT_DELAY_MS);
  assert(unit.report() == report_payload(29.0f));
}

static void rollover_checks() {
  Unit unit(false);
  unit.watch_ext_temp_age_();
  g_sim_ms = UINT32_MAX - 5 * MINUTE;
  unit.room.publish_state(21.0f);
  unit.pass(10 * MINUTE);  // millis() wraps here
  assert(g_sim_ms < 6 * MINUTE && unit.used());
  unit.pass(5 * MINUTE);
  assert(!unit.used());
  // 49.7 days on, the age by subtraction is small again: still expired.
  g_sim_ms = unit.ext_temp_life_ms_ + 1000;
  assert(!unit.used());
  // A held value across the wrap, and it stays dropped.
  Unit held(false);
  held.watch_ext_temp_age_();
  held.ta(24.0f);
  held.pass(TA_LAST_GOOD_MAX_AGE_MS);
  g_sim_ms = UINT32_MAX - 5 * MINUTE;
  held.room.publish_state(21.0f);
  held.intake_air_good_ms_ = g_sim_ms - TA_LAST_GOOD_MAX_AGE_MS;
  assert(held.report() == report_payload(21.0f));
  held.room.publish_state(NAN);
  held.pass(10 * MINUTE);  // millis() wraps here
  held.intake_air_good_ms_ = g_sim_ms - TA_LAST_GOOD_MAX_AGE_MS;
  assert(held.report() == report_payload(21.0f));
  held.pass(5 * MINUTE);
  g_sim_ms = held.ext_temp_life_ms_ + 1000;
  held.intake_air_good_ms_ = g_sim_ms - TA_LAST_GOOD_MAX_AGE_MS;
  assert(held.report() == report_payload(23.5f) && held.report_source_ == Source::LAST_TA);
}

static void unset_checks() {
  report_test::Unit unit;
  unit.set_ext_temp_source(&unit.room);
  unit.watch_ext_temp_age_();
  unit.room.publish_state(21.0f);
  unit.later(1000u * MINUTE);
  unit.ext_temp_age_tick_();
  assert(unit.report() == report_payload(21.0f) && !unit.ext_temp_expired_);
}

// The 0x42 report stops, through the real setup() and its timers.
static void report_0x42_checks() {
  bus_sim::SchedulerScope scope;
  bus_sim::Board board(0x00, 0x40);
  sensor::Sensor room;
  board.set_ext_temp_source(&room);
  board.set_ext_temp_enabled(true);
  board.set_ext_temp_interval(MINUTE);
  board.set_ext_temp_max_age(5 * MINUTE);
  room.publish_state(21.0f);
  board.start_scheduled();
  const auto reports = [&]() {
    size_t n = 0;
    for (const auto &s : board.sent) n += s.wire.size() > 2 && s.wire[0] == TOSHIBA_TEMP_SENSOR;
    return n;
  };
  board.run(10 * MINUTE);
  const size_t before = reports();
  assert(before >= 3 && before <= 5);
  board.run(5 * MINUTE);
  assert(reports() == before);
  room.publish_state(21.0f);
  board.run(2 * MINUTE);
  assert(reports() > before);
}

// intake_air_valid_range applies to both reports: a °F sensor is never sent.
static void range_checks() {
  {
    bus_sim::SchedulerScope scope;
    bus_sim::Board board(0x00, 0x40);
    sensor::Sensor room;
    board.set_ext_temp_source(&room);
    board.set_ext_temp_enabled(true);
    board.set_ext_temp_interval(MINUTE);
    room.publish_state(68.0f);
    board.start_scheduled();
    // The temperature bytes of the 0x42 frames sent so far.
    const auto sent = [&]() {
      std::vector<int> out;
      for (const auto &s : board.sent)
        if (s.wire.size() > 6 && s.wire[0] == TOSHIBA_TEMP_SENSOR) out.push_back(s.wire[6]);
      return out;
    };
    board.run(10 * MINUTE);
    assert(sent().empty() && board.ext_temp_range_warnings_ == 1);
    for (const auto &s : board.sent) assert(s.wire.size() < 8 || s.wire[2] != 0x55 || s.wire[7] != report_payload(68.0f));
    room.publish_state(20.0f);
    board.run(3 * MINUTE);
    assert(!sent().empty() && !board.ext_temp_out_of_range_);
    for (int byte : sent()) assert(byte == report_payload(20.0f));
  }
  report_test::Unit unit;
  unit.set_ext_temp_source(&unit.room);
  unit.ta(24.0f);
  for (float c : {0.0f, 20.0f, 45.0f}) {
    unit.room.publish_state(c);
    assert(unit.report() == report_payload(c) && unit.report_source_ == Source::EXTERNAL_SENSOR);
    unit.write_queue_ = {};
    unit.send_remote_temp(c);
    assert(unit.write_queue_.size() == 1);
  }
  for (float c : {-0.5f, 45.5f, 68.0f}) {
    unit.room.publish_state(c);
    assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::TA);
    unit.write_queue_ = {};
    unit.send_remote_temp(c);
    assert(unit.write_queue_.empty());
  }
  assert(unit.ext_temp_range_warnings_ == 1);  // once per occurrence
  unit.room.publish_state(NAN);
  assert(!std::isfinite(unit.ext_temp_value_()));
  unit.room.publish_state(68.0f);
  assert(!std::isfinite(unit.ext_temp_value_()) && unit.ext_temp_range_warnings_ == 1);
  unit.room.publish_state(20.0f);
  assert(unit.report() == report_payload(20.0f));
  unit.room.publish_state(68.0f);
  assert(!std::isfinite(unit.ext_temp_value_()) && unit.ext_temp_range_warnings_ == 2);
  // A configured range is the one applied; an open one still stops at 80.
  unit.set_intake_air_valid_range(10.0f, 30.0f);
  unit.room.publish_state(9.5f);
  assert(!std::isfinite(unit.ext_temp_value_()));
  unit.room.publish_state(30.0f);
  assert(unit.ext_temp_value_() == 30.0f);
  unit.set_intake_air_valid_range(-1000.0f, 1000.0f);
  for (float c : {-35.5f, 80.5f}) {
    unit.room.publish_state(c);
    assert(!std::isfinite(unit.ext_temp_value_()));
  }
}

static void checks() {
  range_checks();
  expiry_and_recovery_checks();
  steady_source_checks();
  dead_after_reboot_checks();
  heartbeat_first_checks();
  held_value_checks();
  held_heartbeat_checks();
  held_no_ta_checks();
  rollover_checks();
  unset_checks();
  report_0x42_checks();
  std::cout << "External sensor max_age checks passed\n";
}

}  // namespace max_age_test
