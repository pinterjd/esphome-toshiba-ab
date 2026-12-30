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

static void nothing_checks() {
  Unit unit;
  unit.intake_air_backoff_.misses = 3;
  assert(unit.report() == -1 && unit.report_source_ == Source::NOTHING);
  assert(unit.intake_air_backoff_.misses == 0);  // TA is still asked for
  unit.later(59999);
  assert(unit.report() == -1 && !unit.report_nothing_warned_);
  unit.later(1);
  assert(unit.report() == -1 && unit.report_nothing_warned_);
  // An external sensor with no state, then one out of range: still nothing.
  unit.set_ext_temp_source(&unit.room);
  assert(unit.report() == -1);
  unit.room.publish_state(-35.0f);
  assert(unit.report() == -1);
  // A status outside the valid range is not saved.
  unit.status(50.0f);
  assert(unit.report() == -1);
}

static void boot_status_checks() {
  Unit unit;
  unit.status(21.0f);
  unit.status(23.0f);  // only the first is saved
  assert(unit.report() == report_payload(21.0f) && unit.report_source_ == Source::BOOT_STATUS);
  for (float c : {21.5f, 25.0f, 15.0f}) {
    unit.status(c);
    assert(unit.report() == report_payload(21.0f));
  }
  // TA replaces it as soon as it arrives.
  unit.ta(24.0f);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::TA);
  // Stale, it is resent unchanged: not the status, not the boot value.
  unit.later(TA_LAST_GOOD_MAX_AGE_MS);
  unit.status(19.0f);
  for (int i = 0; i < 3; ++i) {
    assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::LAST_READING);
    unit.later(30000);
  }
  unit.ta(22.0f);
  assert(unit.report() == report_payload(21.5f) && unit.report_source_ == Source::TA);
}

static void external_sensor_checks() {
  Unit unit;
  unit.set_ext_temp_source(&unit.room);
  unit.room.publish_state(22.5f);
  unit.ta(24.0f);
  assert(unit.report() == report_payload(22.5f) && unit.report_source_ == Source::EXTERNAL_SENSOR);
  // Unavailable: TA while fresh, then that TA resent.
  unit.room.publish_state(NAN);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::TA);
  unit.later(TA_LAST_GOOD_MAX_AGE_MS);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::LAST_READING);
  unit.room.publish_state(20.0f);
  assert(unit.report() == report_payload(20.0f) && unit.report_source_ == Source::EXTERNAL_SENSOR);
  // With TA already stale, the external value is the last reading.
  unit.room.publish_state(NAN);
  assert(unit.report() == report_payload(20.0f) && unit.report_source_ == Source::LAST_READING);
}

static void stale_ta_checks() {
  // A TA that went stale before any report is still a real reading.
  Unit unit;
  unit.status(21.0f);
  unit.ta(24.0f);
  unit.later(TA_LAST_GOOD_MAX_AGE_MS);
  assert(unit.report() == report_payload(23.5f) && unit.report_source_ == Source::LAST_READING);
}

// DN 32 = 1: each status room temperature is the last report + 0.5 °C.
static void echo_checks() {
  {
    // Only the status at boot: one value, however long the unit echoes it.
    Unit unit;
    unit.status(21.0f);
    for (int i = 0; i < 20; ++i) {
      const int sent = unit.report();
      assert(sent == report_payload(21.0f));
      unit.status(sent / 2.0f - 35.0f + 0.5f);
      unit.later(30000);
    }
  }
  {
    // A status that follows this board's 0x55 report is not saved.
    Unit unit;
    unit.ta(24.0f);
    assert(unit.report() == report_payload(23.5f));
    unit.status(24.0f);
    assert(std::isnan(unit.report_boot_room_c_));
  }
  {
    // Nor one that follows the 0x42 report.
    Unit unit;
    unit.write_queue_ = {};
    unit.send_remote_temp(19.0f);
    assert(unit.write_queue_.size() == 1 && unit.room_report_queued_);
    unit.status(19.5f);
    assert(std::isnan(unit.report_boot_room_c_) && unit.report() == -1);
  }
  {
    // A report that was dropped (read-only) echoes nothing.
    Unit unit;
    unit.read_only_ = true;
    unit.send_remote_temp(19.0f);
    assert(!unit.room_report_queued_);
  }
}

static void checks() {
  nothing_checks();
  boot_status_checks();
  external_sensor_checks();
  stale_ta_checks();
  echo_checks();
  std::cout << "Temperature report fallback checks passed\n";
}

}  // namespace report_test
