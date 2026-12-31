// What the periodic temperature report carries when its readings run out.
// Included by test_estia_telemetry.cpp after test_status_features.h.
#pragma once

namespace report_test {

using Source = TestEstia::ReportSource;

struct Unit : bus_sim::Clock, TestEstia {
  sensor::Sensor room;
  Unit() {
    hm_monitor_setup(*this);
    set_always_report_temperature(true);
    boot_millis_ = g_sim_ms - INITIAL_FRAME_SEND_BLOCK_MILLIS;
    target_temperature = 29.0f;  // never to be reported
  }
  // A 0x58 from the unit with this room temperature.
  void status(float c) {
    mode_test::from_master(*this, FrameFormat::HM, 0xFE, OPCODE_EXTENDED_STATUS,
                           {0x80, 0x81, 0x35, 0x44, 0x00, 0x00, 0x6A, report_payload(c), 0xE9, 0x00});
  }
  // An accepted TA, as a monitor reply leaves it.
  void ta(float c) {
    intake_air_temperature_ = c;
    intake_air_good_ms_ = g_sim_ms;
  }
  // The temperature byte of one report, or -1 when none is queued.
  int report() {
    write_queue_ = {};
    send_regular_remote_temperature_();
    if (write_queue_.empty()) return -1;
    assert(write_queue_.size() == 1 && write_queue_.front().opcode1 == OPCODE_TEMPERATURE);
    return write_queue_.front().data[3];
  }
  void later(uint32_t ms) { g_sim_ms += ms; }
};

static constexpr uint32_t WAIT = REPORT_SETPOINT_DELAY_MS;

// No TA ever and no external value: nothing for 60 s, then the setpoint.
static void no_ta_checks() {
  Unit unit;
  unit.intake_air_backoff_.misses = 3;
  assert(unit.report() == -1 && unit.report_source_ == Source::NOTHING);
  assert(unit.intake_air_backoff_.misses == 0);  // TA is still asked for
  unit.later(WAIT - 1);
  assert(unit.report() == -1);
  unit.later(1);
  assert(unit.report() == report_payload(29.0f) && unit.report_source_ == Source::SETPOINT);
  // It follows the setpoint, and nothing starts the wait again.
  unit.target_temperature = 21.0f;
  assert(unit.report() == report_payload(21.0f) && unit.report_source_ == Source::SETPOINT);
  // A sensor with no state, then one out of range: still the setpoint.
  unit.set_ext_temp_source(&unit.room);
  assert(unit.report() == report_payload(21.0f));
  unit.room.publish_state(-35.0f);
  assert(unit.report() == report_payload(21.0f));
}

// A setpoint the report may not send, or none yet.
static void no_setpoint_checks() {
  Unit unit;
  unit.target_temperature = NAN;
  assert(unit.report() == -1);
  unit.later(WAIT);
  assert(unit.report() == -1 && unit.report_nothing_warned_);
  unit.set_intake_air_valid_range(10.0f, 25.0f);
  unit.target_temperature = 29.0f;
  assert(unit.report() == -1 && unit.report_source_ == Source::NOTHING);
  unit.target_temperature = 22.0f;
  assert(unit.report() == report_payload(22.0f));
}

// The unit's status room temperature is never used.
static void status_ignored_checks() {
  Unit unit;
  unit.status(21.0f);
  assert(unit.report() == -1);
  unit.later(WAIT);
  // The status' setpoint (18), not its room temperature (21).
  assert(unit.target_temperature == 18.0f && unit.report() == report_payload(18.0f));
}

// Once there has been a TA, the setpoint is never sent again.
static void recovery_checks() {
  Unit unit;
  unit.report();
  unit.later(WAIT);
  assert(unit.report() == report_payload(29.0f));
  unit.ta(24.0f);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::TA);
  unit.later(TA_LAST_GOOD_MAX_AGE_MS);
  for (int i = 0; i < 5; ++i) {
    assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::LAST_TA);
    unit.later(WAIT);
  }
  // A TA that went stale before any report is still a reading.
  Unit early;
  early.ta(24.0f);
  early.later(TA_LAST_GOOD_MAX_AGE_MS);
  assert(early.report() == report_payload(23.5f) && early.report_source_ == Source::LAST_TA);
}

static void external_sensor_checks() {
  Unit unit;
  unit.set_ext_temp_source(&unit.room);
  unit.room.publish_state(22.5f);
  unit.ta(24.0f);
  assert(unit.report() == report_payload(22.5f) && unit.report_source_ == Source::EXTERNAL_SENSOR);
  // Unavailable: TA while fresh, then that TA resent: it is the newer of the two.
  unit.room.publish_state(NAN);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::TA);
  unit.later(TA_LAST_GOOD_MAX_AGE_MS);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::LAST_TA);
  unit.room.publish_state(20.0f);
  assert(unit.report() == report_payload(20.0f) && unit.report_source_ == Source::EXTERNAL_SENSOR);
  // With TA already stale, the external value is held. No max_age: no limit.
  unit.room.publish_state(NAN);
  for (int i = 0; i < 100; ++i) {
    unit.later(60u * 60 * 1000);
    unit.ext_temp_age_tick_();
    assert(unit.report() == report_payload(20.0f) && unit.report_source_ == Source::HELD_EXTERNAL);
  }
}

static void rollover_checks() {
  Unit unit;
  g_sim_ms = UINT32_MAX - WAIT / 2;
  assert(unit.report() == -1);
  unit.later(WAIT - 1);  // millis() wraps here
  assert(unit.report() == -1);
  unit.later(1);
  assert(unit.report() == report_payload(29.0f));
  unit.later(UINT32_MAX - WAIT);  // 49.7 days on: no second wait
  assert(unit.report() == report_payload(29.0f));
}

// TU2C sends the setpoint too, and keeps its unfiltered TA.
static void tu2c_checks() {
  Unit unit;
  unit.set_frame_format(FrameFormat::TU2C);
  const auto sent = [&]() {
    unit.write_queue_ = {};
    unit.send_regular_remote_temperature_();
    return unit.write_queue_.empty() ? -1 : int(unit.write_queue_.front().raw[7]);
  };
  assert(sent() == -1);
  unit.later(WAIT);
  assert(sent() == report_payload(29.0f));
  unit.ta(50.0f);
  unit.later(TA_LAST_GOOD_MAX_AGE_MS);
  assert(sent() == report_payload(49.5f) && unit.report_source_ == Source::TA);
}

// Through the real setup() and timers, on a unit that never answers TA.
static void scheduled_checks() {
  bus_sim::SchedulerScope scope;
  bus_sim::Board board(0x00, 0x40);
  board.report_last_external_ = NAN;
  board.behaviour = [](const bus_sim::Question &, unsigned) { return bus_sim::Answer{bus_sim::Answer::NONE}; };
  board.start_scheduled();
  const auto reports = [&]() {
    std::vector<std::pair<uint32_t, int>> out;
    for (const auto &s : board.sent)
      if (s.wire.size() > 7 && s.wire[2] == 0x55) out.push_back({s.start - board.start_ms, s.wire[7]});
    return out;
  };
  board.run(180 * 1000);
  const auto out = reports();
  assert(!out.empty() && out.front().first >= WAIT && out.front().first < 2 * WAIT);
  for (const auto &r : out) assert(r.second == report_payload(18.0f));
}

static void checks() {
  no_ta_checks();
  no_setpoint_checks();
  status_ignored_checks();
  recovery_checks();
  external_sensor_checks();
  rollover_checks();
  tu2c_checks();
  scheduled_checks();
  std::cout << "Temperature report fallback checks passed\n";
}

}  // namespace report_test
