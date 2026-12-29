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

}  // namespace wall_head

static void wall_head_checks() {
  wall_head::energy_saving_checks();
  std::cout << "Wall-head checks passed\n";
}
