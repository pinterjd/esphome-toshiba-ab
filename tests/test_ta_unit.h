// The monitor_temperature_unit warning. Included by test_estia_telemetry.cpp
// after test_wall_head.h.
#pragma once

namespace ta_unit {

// 0x48 = 72 is a captured °F TA (22.2 °C). The °C raw value is made up: no
// unit that answers in °C has been captured.
constexpr uint16_t RAW_F = 72, RAW_C_MADE_UP = 22;

struct Unit : TestEstia {
  sensor::Sensor ta;
  explicit Unit(MonitorUnit setting) {
    hm_monitor_setup(*this);
    set_monitor_temperature_unit(uint8_t(setting));
    set_intake_air_temperature_sensor(&ta);
  }
  // A 0x58 with room temperature 22 °C.
  void status() {
    mode_test::from_master(*this, FrameFormat::HM, 0xFE, OPCODE_EXTENDED_STATUS,
                           {0x80, 0x81, 0x35, 0x44, 0x00, 0x00, 0x6A, 0x72, 0xE9, 0x00});
  }
  void reading(uint16_t raw, bool hm = true) {
    const std::vector<uint8_t> data{0x80, 0xEF, 0x80, 0x00, 0x2C, uint8_t(raw >> 8), uint8_t(raw)};
    hm_monitor_answer(*this, 0x02, hm_wire_frame(hm ? bus_sim::hm_from_unit(0x00, 0x41, 0x1A, data)
                                                    : bus_sim::classic(0x00, 0x41, 0x1A, data)));
  }
  void readings(unsigned n, uint16_t raw, bool hm = true) {
    for (unsigned i = 0; i < n; ++i) reading(raw, hm);
  }
};

static void setting_checks() {
  struct Case {
    MonitorUnit setting;
    bool hm_reply;
    uint16_t raw;
    float published;
    bool warns;
    MonitorUnit better;
  };
  const MonitorUnit L = MonitorUnit::LEGACY, F = MonitorUnit::FAHRENHEIT, C = MonitorUnit::CELSIUS;
  const Case cases[] = {
      {F, true, RAW_F, 22.2222f, false, F},
      {F, true, RAW_C_MADE_UP, -5.5556f, true, C},
      {C, true, RAW_F, 72.0f, true, F},
      {C, true, RAW_C_MADE_UP, 22.0f, false, C},
      // Legacy HM, raw / 2 - 15, looks right for a °F unit at room temperature.
      {L, true, RAW_F, 21.0f, false, F},
      {L, true, RAW_C_MADE_UP, -4.0f, true, C},
      // Legacy reads a classic-framed reply as it is.
      {L, false, RAW_F, 72.0f, true, F},
      {L, false, RAW_C_MADE_UP, 22.0f, false, C},
  };
  for (const auto &c : cases) {
    Unit unit(c.setting);
    unit.status();
    unit.readings(TA_UNIT_BAD_READINGS, c.raw, c.hm_reply);
    assert(unit.ta_unit_warnings_ == (c.warns ? 1 : 0));
    near(unit.ta.state, c.published);  // published as decoded, warning or not
    assert(better_monitor_unit(c.raw, 22.0f) == c.better);
    assert(unit.monitor_unit_ == c.setting);
  }
}

static void count_checks() {
  {
    // Five in a row, one warning, and again only after a good reading.
    Unit unit(MonitorUnit::CELSIUS);
    unit.status();
    unit.readings(4, RAW_F);
    unit.reading(RAW_C_MADE_UP);
    unit.readings(4, RAW_F);
    assert(unit.ta_unit_warnings_ == 0);
    unit.reading(RAW_F);
    assert(unit.ta_unit_warnings_ == 1);
    unit.readings(300, RAW_F);
    assert(unit.ta_unit_warnings_ == 1);
    unit.reading(RAW_C_MADE_UP);
    unit.readings(5, RAW_F);
    assert(unit.ta_unit_warnings_ == 2);
  }
  {
    // No status, a stale one, FF E1 and a setting session: neither counted nor
    // clearing the count.
    Unit unit(MonitorUnit::CELSIUS);
    unit.readings(10, RAW_F);
    assert(unit.ta_unit_bad_readings_ == 0);
    unit.status();
    unit.readings(4, RAW_F);
    unit.reading(MONITOR_TEMPERATURE_SENTINEL);
    unit.ta_unit_room_ms_ -= TA_UNIT_ROOM_MAX_AGE_MS + 1;
    unit.reading(RAW_F);
    unit.reading(RAW_C_MADE_UP);
    unit.status();
    unit.setting_guard_enter_("test");
    unit.check_ta_unit_(RAW_F, 72.0f);
    unit.check_ta_unit_(RAW_C_MADE_UP, 22.0f);
    assert(unit.ta_unit_warnings_ == 0 && unit.ta_unit_bad_readings_ == 4);
  }
  {
    // HM only.
    Unit unit(MonitorUnit::CELSIUS);
    unit.status();
    unit.set_frame_format(FrameFormat::NORMAL);
    for (unsigned i = 0; i < 10; ++i) unit.check_ta_unit_(RAW_F, 72.0f);
    assert(unit.ta_unit_warnings_ == 0 && unit.ta_unit_bad_readings_ == 0);
  }
}

}  // namespace ta_unit

static void ta_unit_checks() {
  ta_unit::setting_checks();
  ta_unit::count_checks();
  std::cout << "Monitor temperature unit warning checks passed\n";
}
