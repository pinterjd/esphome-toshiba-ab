// The defrost sensor, the climate action from the unit and the filter sign
// reset. Included by test_estia_telemetry.cpp after test_bus_sim.h.
#pragma once

namespace status_test {

using bus_sim::Answer;
using bus_sim::Board;
using bus_sim::Question;

// A wall head's mode/power bytes.
constexpr uint8_t HEAT_ON = 0x35, COOL_ON = 0x55, FAN_ON = 0x6D, DRY_ON = 0x95, AUTO_ON = 0xB5, HEAT_OFF = 0x34;

// A 1C STATUS from the unit, in HM. d7 is the byte after the setpoint.
static std::vector<uint8_t> status_1c(uint8_t mode_power, uint8_t d7 = 0x00, uint8_t flags = 0x00) {
  return bus_sim::hm_from_unit(0x00, 0xFE, 0x1C, {0x80, 0x81, mode_power, 0x84, flags, 0x00, 0x6A, d7, 0x30, 0x00});
}

// A 58 EXTENDED STATUS, where that byte is the room temperature.
static std::vector<uint8_t> status_58(uint8_t mode_power, uint8_t room) {
  return bus_sim::hm_from_unit(0x00, 0xFE, 0x58,
                               {0x80, 0x81, mode_power, 0x84, 0x00, 0x00, 0x6A, room, 0xE9, 0x00, 0x50, 0x00});
}

static void hear(Board &board, const std::vector<uint8_t> &frame) {
  board.transmit(frame);
  board.run(600);
}

struct Defrosting {
  binary_sensor::BinarySensor sensor;
  std::vector<bool> published;
  explicit Defrosting(Board &board) {
    sensor.add_on_state_callback([this](bool v) { published.push_back(v); });
    board.set_defrosting_binary_sensor(&sensor);
  }
};

static void defrost_checks() {
  {
    Board board;
    Defrosting d(board);
    board.run(100000);
    assert(!d.sensor.has_state() && d.published.empty());  // nothing at boot
    hear(board, status_58(HEAT_ON, 0x7A));                // 0x10 set, but it is a temperature
    assert(!d.sensor.has_state());
    hear(board, status_1c(HEAT_ON));
    assert(d.published == std::vector<bool>{false});
    hear(board, status_1c(FAN_ON, 0x10, 0x04));  // the captured conflicted head
    assert((d.published == std::vector<bool>{false, true}));
    hear(board, status_58(HEAT_ON, 0x6A));  // says nothing about defrost
    assert(d.published.size() == 2);
    hear(board, status_1c(HEAT_ON));
    assert((d.published == std::vector<bool>{false, true, false}));
  }
  // HM only, even with a sensor set from a lambda.
  {
    Board board(0x00, 0x41, FrameFormat::NORMAL);
    Defrosting d(board);
    board.transmit(bus_sim::classic(0x00, 0xFE, 0x1C, {0x80, 0x81, HEAT_ON, 0x84, 0x00, 0x00, 0x6A, 0x10, 0x30}));
    board.run(600);
    assert(!d.sensor.has_state());
  }
  // The end is lost: cleared 10 minutes after the last 1C with the flag on.
  {
    Board board;
    Defrosting d(board);
    hear(board, status_1c(HEAT_ON, 0x10));
    board.run(300000);
    hear(board, status_1c(HEAT_ON, 0x10));  // starts the 10 minutes again
    const uint32_t from = board.defrost_ms_;
    board.run(from + 599000 - g_sim_ms);
    assert(d.published == std::vector<bool>{true});
    board.run(2000);
    assert((d.published == std::vector<bool>{true, false}));
    board.run(700000);
    assert(d.published.size() == 2);
    hear(board, status_1c(HEAT_ON, 0x10));
    assert(d.published.size() == 3 && d.sensor.state);
  }
  // Across the millis() rollover, and with a loop time older than the frame.
  {
    Board board;
    Defrosting d(board);
    board.defrost_ = true;
    board.defrost_ms_ = 0xFFFFFF00u;
    board.defrost_tick_(board.defrost_ms_ - 5);
    board.defrost_tick_(board.defrost_ms_ + 599999u);  // wrapped
    assert(board.defrost_ && d.published.empty());
    board.defrost_tick_(board.defrost_ms_ + 600000u);
    assert(!board.defrost_ && d.published == std::vector<bool>{false});
  }
  std::cout << "Defrost checks passed\n";
}

}  // namespace status_test
