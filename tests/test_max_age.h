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
  // With TA stale too, the last real reading is resent: here still TA's.
  unit.pass(TA_LAST_GOOD_MAX_AGE_MS);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::LAST_READING);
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

static void checks() {
  expiry_and_recovery_checks();
  steady_source_checks();
  dead_after_reboot_checks();
  heartbeat_first_checks();
  rollover_checks();
  unset_checks();
  report_0x42_checks();
  std::cout << "External sensor max_age checks passed\n";
}

}  // namespace max_age_test
