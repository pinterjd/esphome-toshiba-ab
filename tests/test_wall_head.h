// Wall-head features on an HM bus: energy saving read-back, five fan levels and
// the louver select. The frames are captures from an MMK-UB0071 (2026-12-28);
// the commands are its wired remote's. Included by test_estia_telemetry.cpp
// after test_gaps.h.
#pragma once

namespace wall_head {

static DataFrame wire(const char *hex) {
  const auto f = hm_wire_frame(hex_bytes(hex));
  assert(f.is_hm_wrapped());
  return f;
}

// The bedroom head's board: master 0x03, board 0x40.
static void setup(TestEstia &unit) {
  mode_test::setup(unit, FrameFormat::HM);
  unit.set_master_address(0x03);
}

static void hear(TestEstia &unit, const char *hex) {
  const auto f = wire(hex);
  assert(unit.receive_data_frame(&f));
}

// A frame from the head, given as data only.
static void from_head(TestEstia &unit, uint8_t opcode, const std::vector<uint8_t> &data) {
  const auto f = hm_wire_frame(bus_sim::hm_from_unit(0x03, 0xFE, opcode, data));
  assert(unit.receive_data_frame(&f));
}

static const char *const SAVING_ON =
    "A0 00 1C 18 00 08 03 00 FE 00 81 51 A4 04 00 6C 00 40 00 01 00 00 00 76 6E 00 00 00 A9 6A";
static const char *const SAVING_OFF =
    "A0 00 1C 18 00 08 03 00 FE 00 81 51 A4 04 00 6C 00 40 00 00 00 00 00 76 6E 00 00 00 E4 97";

static void energy_saving_checks() {
  TestEstia unit;
  setup(unit);
  ToshibaAbFunctionSwitch night(&unit, 0), saving(&unit, 1), soft(&unit, 2);
  unit.set_function_switch(0, &night);
  unit.set_function_switch(1, &saving);
  unit.set_function_switch(2, &soft);
  // The switches the head's status says nothing about keep what they show.
  night.publish_state(true);
  soft.publish_state(true);
  hear(unit, SAVING_ON);
  assert(saving.state && night.state && soft.state);
  hear(unit, SAVING_OFF);
  assert(!saving.state && night.state && soft.state);

  // Data only: the flags are at data[10], the trailer at data[14].
  const auto status = [&](uint8_t opcode, uint8_t first, uint8_t second, uint8_t flags, uint8_t trailer) {
    std::vector<uint8_t> data{0x80, 0x81, 0x51, 0xA4, 0x04, 0x00, 0x6C, 0x00};
    if (opcode == OPCODE_EXTENDED_STATUS) data.insert(data.end(), {0x00, 0x00});
    data.insert(data.end(), {first, second, flags, 0x00, 0x00, 0x00, trailer, 0x6E, 0x00, 0x00, 0x00});
    from_head(unit, opcode, data);
  };
  for (uint8_t code = 1; code <= 7; ++code) {
    status(OPCODE_STATUS, uint8_t(code << 4), 0x00, 0x01, 0x76);
    assert(saving.state);
    status(OPCODE_STATUS, uint8_t(code << 4), 0x00, 0x00, 0x76);
    assert(!saving.state);
  }
  // Other shapes, a broken trailer and a head's 0x58 are not read.
  for (const uint8_t first : {0x00, 0x41, 0x80}) status(OPCODE_STATUS, first, 0x00, 0x01, 0x76);
  status(OPCODE_STATUS, 0x40, 0x40, 0x01, 0x76);
  status(OPCODE_STATUS, 0x40, 0x00, 0x01, 0x77);
  status(OPCODE_EXTENDED_STATUS, 0x40, 0x00, 0x01, 0x76);
  assert(!saving.state && night.state && soft.state);
}

// The board's one queued command, converted from HM if the board transmits in it.
static DataFrame command(TestEstia &unit) {
  assert(unit.write_queue_.size() == 1);
  const auto f = unit.write_queue_.front();
  unit.write_queue_.pop();
  assert(f.source == 0x40 && f.dest == 0x03 && f.opcode1 == OPCODE_PARAMETER && f.crc() == f.calculate_crc());
  return f;
}

// Data from the opcode2 byte up to, not including, the trailing bytes: the
// wired remote leaves its own values there.
static std::vector<uint8_t> meaningful(const DataFrame &f) {
  assert(f.data_length >= 8);
  return {f.data + 1, f.data + 8};
}

static const char *const LEVEL_2_COMMAND = "A0 00 11 10 00 00 40 08 03 00 4C 13 4D 75 00 10 00 00 00 22 25 06";
static const char *const LEVEL_2_STATUS =
    "A0 00 1C 18 00 08 03 00 FE 00 81 65 A4 04 00 75 00 10 00 00 00 04 00 76 6E 00 00 00 1C AB";
static const char *const LEVEL_4_COMMAND = "A0 00 11 10 00 00 40 08 03 00 4C 13 4C 75 00 10 00 00 00 22 A4 B9";
static const char *const LEVEL_4_STATUS =
    "A0 00 1C 18 00 08 03 00 FE 00 81 65 84 04 00 75 00 10 00 00 00 04 00 76 6E 00 00 00 57 AA";

struct Level {
  uint8_t code;
  bool half;
  const char *custom;  // nullptr: a standard fan mode
  climate::ClimateFanMode mode;
};
static const Level LEVELS[] = {
    {FAN_PEED_AUTO, false, nullptr, climate::CLIMATE_FAN_AUTO},
    {FAN_PEED_LOW, false, nullptr, climate::CLIMATE_FAN_LOW},
    {FAN_PEED_LOW, true, "Low-Medium", climate::CLIMATE_FAN_ON},
    {FAN_PEED_MED, false, nullptr, climate::CLIMATE_FAN_MEDIUM},
    {FAN_PEED_MED, true, "Medium-High", climate::CLIMATE_FAN_ON},
    {FAN_PEED_HIGH, false, nullptr, climate::CLIMATE_FAN_HIGH},
};

static std::vector<uint8_t> status_data(uint8_t opcode, uint8_t mode, const Level &level, uint8_t louver = 1) {
  std::vector<uint8_t> data{0x80, 0x81, uint8_t(mode << 5 | louver << 2 | 1), uint8_t(level.code << 5),
                            0x04, 0x00, 0x75, 0x00};
  if (opcode == OPCODE_EXTENDED_STATUS) data.insert(data.end(), {0x00, 0x00});
  data.insert(data.end(), {uint8_t(louver << 4), 0x00, 0x00, 0x00, uint8_t(level.half ? 0x04 : 0x00), 0x00, 0x76, 0x6E});
  return data;
}

static void check_shown(TestEstia &unit, const Level &level) {
  assert(unit.tcc_state.fan == level.code && unit.tcc_state.fan_half == level.half);
  if (level.custom != nullptr) {
    assert(unit.has_custom_fan_mode() && unit.get_custom_fan_mode() == level.custom);
  } else {
    assert(!unit.has_custom_fan_mode() && unit.fan_mode == level.mode);
  }
}

static void request(TestEstia &unit, const Level &level) {
  auto call = unit.make_call();
  if (level.custom != nullptr) {
    call.set_fan_mode(level.custom);
  } else {
    call.set_fan_mode(level.mode);
  }
  call.perform();
}

static void fan_level_checks(bool transmit_hm) {
  for (const uint8_t opcode : {OPCODE_STATUS, OPCODE_EXTENDED_STATUS}) {
    TestEstia unit;
    setup(unit);
    unit.set_hm_transmit_framing(transmit_hm);
    unit.set_fan_levels(5);
    assert(unit.get_traits().get_supported_custom_fan_modes().size() == 2);
    for (const auto &from : LEVELS) {
      for (const auto &to : LEVELS) {
        from_head(unit, opcode, status_data(opcode, MODE_HEAT, from));
        check_shown(unit, from);
        request(unit, to);
        if (&from == &to) {
          assert(unit.write_queue_.empty());
          continue;
        }
        const uint8_t b2 = uint8_t(to.code | 0x28 | (to.half ? 0x40 : 0x00));
        assert((meaningful(command(unit)) ==
                std::vector<uint8_t>{0x4C, uint8_t(MODE_HEAT | COMMAND_SET_FAN), b2, 0x75, 0x00, 0x55, 0x55}));
      }
      // A setpoint change keeps the level.
      from_head(unit, opcode, status_data(opcode, MODE_HEAT, from));
      unit.make_call().set_target_temperature(24.0f).perform();
      const uint8_t b2 = uint8_t(from.code | 0x28 | (from.half ? 0x40 : 0x00));
      assert((meaningful(command(unit)) ==
              std::vector<uint8_t>{0x4C, uint8_t(MODE_HEAT | COMMAND_SET_TEMP), b2, 0x76, 0x00, 0x55, 0x55}));
    }
  }
}

// The captured statuses, and Medium-High to Medium, which differs in the half
// step alone. The louver bits of b2 are checked with the select.
static void captured_level_checks() {
  TestEstia unit;
  setup(unit);
  unit.set_fan_levels(5);
  hear(unit, LEVEL_2_STATUS);
  check_shown(unit, LEVELS[2]);
  unit.make_call().set_fan_mode("Medium-High").perform();
  assert((command(unit).data[3] & 0x47) == (wire(LEVEL_4_COMMAND).data[3] & 0x47));
  hear(unit, LEVEL_4_STATUS);
  check_shown(unit, LEVELS[4]);
  unit.make_call().set_fan_mode("Low-Medium").perform();
  assert((command(unit).data[3] & 0x47) == (wire(LEVEL_2_COMMAND).data[3] & 0x47));
  unit.make_call().set_fan_mode(climate::CLIMATE_FAN_MEDIUM).perform();
  assert((command(unit).data[3] & 0x47) == FAN_PEED_MED);
}

// Auto fan in fan-only is refused; the rest of the same call is not.
static void fan_only_auto_checks() {
  TestEstia unit;
  setup(unit);
  unit.set_fan_levels(5);
  hear(unit, LEVEL_2_STATUS);
  unsigned publishes = 0;
  unit.add_on_state_callback([&](climate::Climate &) { ++publishes; });
  unit.make_call().set_fan_mode(climate::CLIMATE_FAN_AUTO).perform();
  assert(unit.write_queue_.empty() && publishes == 1);
  check_shown(unit, LEVELS[2]);
  unit.make_call().set_fan_mode(climate::CLIMATE_FAN_AUTO).set_target_temperature(24.0f).perform();
  assert(meaningful(command(unit))[1] == (MODE_FAN_ONLY | COMMAND_SET_TEMP));
  // Together with a change into fan-only, only the mode goes.
  from_head(unit, OPCODE_STATUS, status_data(OPCODE_STATUS, MODE_HEAT, LEVELS[1]));
  unit.make_call().set_mode(climate::CLIMATE_MODE_FAN_ONLY).set_fan_mode(climate::CLIMATE_FAN_AUTO).perform();
  assert(command(unit).data[1] == OPCODE2_SET_MODE);
  // A three-level board sends it as before.
  TestEstia three;
  setup(three);
  hear(three, LEVEL_2_STATUS);
  three.make_call().set_fan_mode(climate::CLIMATE_FAN_AUTO).perform();
  assert(command(three).data[1] == OPCODE2_SET_TEMP_WITH_FAN);
}

// A board with neither option sends what it did before, whatever the status says
// about the half step and the louver.
static void three_level_unchanged_checks() {
  TestEstia unit;
  setup(unit);
  unit.set_fan_levels(3);
  assert(unit.get_traits().get_supported_custom_fan_modes().empty());
  hear(unit, LEVEL_2_STATUS);
  assert(!unit.tcc_state.fan_half && unit.fan_mode == climate::CLIMATE_FAN_LOW);
  unit.make_call().set_fan_mode(climate::CLIMATE_FAN_LOW).perform();
  assert(unit.write_queue_.empty());
  unit.make_call().set_target_temperature(24.0f).perform();
  const auto f = command(unit);
  assert((std::vector<uint8_t>(f.data, f.data + f.data_length) ==
          std::vector<uint8_t>{0x08, 0x4C, 0x0B, 0x1D, 0x76, 0x00, 0x33, 0x33, 0x00, 0x00, 0x00}));
}

}  // namespace wall_head

static void wall_head_checks() {
  wall_head::energy_saving_checks();
  for (const bool transmit_hm : {false, true}) wall_head::fan_level_checks(transmit_hm);
  wall_head::captured_level_checks();
  wall_head::fan_only_auto_checks();
  wall_head::three_level_unchanged_checks();
  std::cout << "Wall-head checks passed\n";
}
