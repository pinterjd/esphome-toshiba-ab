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

// A board with action_from_unit and a unit that answers E8 95 with `value`, or
// as `kind` says.
struct Action {
  Board board;
  std::vector<uint8_t> value{1};
  Answer::Kind kind{Answer::VALUE};
  uint32_t delay{bus_sim::ANSWER_DELAY_MS};
  std::vector<climate::ClimateAction> published;
  explicit Action(bool on = true) {
    board.set_action_from_unit(on);
    board.running_ms_ = board.running_next_ms_ = g_sim_ms;  // as setup() does
    board.behaviour = [this](const Question &, unsigned) { return Answer{kind, value, delay}; };
    board.add_on_state_callback([this](climate::Climate &c) { published.push_back(c.action); });
  }
  size_t asked() const { return board.count(ReadSource::E8, 0x95); }
  climate::ClimateAction now() const { return board.action; }
};

using climate::CLIMATE_ACTION_COOLING;
using climate::CLIMATE_ACTION_DEFROSTING;
using climate::CLIMATE_ACTION_DRYING;
using climate::CLIMATE_ACTION_FAN;
using climate::CLIMATE_ACTION_HEATING;
using climate::CLIMATE_ACTION_IDLE;
using climate::CLIMATE_ACTION_OFF;

static void action_checks() {
  // Off by default: heat and cool are assumed to run, and nothing is asked.
  {
    Action unit(false);
    hear(unit.board, status_1c(HEAT_ON));
    assert(unit.now() == CLIMATE_ACTION_HEATING);
    hear(unit.board, status_1c(COOL_ON));
    assert(unit.now() == CLIMATE_ACTION_COOLING);
    hear(unit.board, status_1c(HEAT_ON, 0x10));
    assert(unit.now() == CLIMATE_ACTION_HEATING);
    unit.board.run(200000);
    assert(unit.board.asked().empty());
  }
  // Every row, each asked a minute apart.
  {
    Action unit;
    unit.kind = Answer::NONE;
    hear(unit.board, status_1c(HEAT_ON));
    assert(unit.now() == CLIMATE_ACTION_IDLE);
    unit.board.run(2000);
    assert(unit.now() == CLIMATE_ACTION_IDLE && unit.asked() == 1);
    unit.kind = Answer::VALUE;
    unit.board.run(60000);
    assert(unit.asked() == 2 && unit.now() == CLIMATE_ACTION_HEATING);
    const size_t published = unit.published.size();
    unit.board.run(120000);  // the same answer again: nothing to publish
    assert(unit.asked() == 4 && unit.published.size() == published);
    for (const std::vector<uint8_t> &value : {std::vector<uint8_t>{0}, {2}, {0, 1}}) {
      unit.value = {1};
      unit.board.run(60000);
      assert(unit.now() == CLIMATE_ACTION_HEATING);
      unit.value = value;
      unit.board.run(60000);
      assert(unit.now() == CLIMATE_ACTION_IDLE);
    }
    unit.value = {1};
    hear(unit.board, status_1c(COOL_ON));
    unit.board.run(3000);
    assert(unit.now() == CLIMATE_ACTION_COOLING);
    unit.value = {0};
    unit.board.run(60000);
    assert(unit.now() == CLIMATE_ACTION_IDLE);
    // The other modes are as they were, whatever 95 says.
    for (const uint8_t value : {0, 1}) {
      unit.value = {value};
      hear(unit.board, status_1c(FAN_ON));
      unit.board.run(61000);
      assert(unit.now() == CLIMATE_ACTION_FAN);
      hear(unit.board, status_1c(DRY_ON));
      unit.board.run(61000);
      assert(unit.now() == CLIMATE_ACTION_DRYING);
      hear(unit.board, status_1c(AUTO_ON));
      unit.board.run(61000);
      assert(unit.now() == CLIMATE_ACTION_IDLE);
      hear(unit.board, status_1c(HEAT_OFF));
      unit.board.run(61000);
      assert(unit.now() == CLIMATE_ACTION_OFF);
    }
  }
  // Answers stop: the last one holds for 3 minutes, then idle until one comes.
  {
    Action unit;
    hear(unit.board, status_1c(HEAT_ON));
    unit.board.run(2000);
    assert(unit.now() == CLIMATE_ACTION_HEATING);
    for (const auto kind : {Answer::NONE, Answer::A2, Answer::A3}) {
      unit.kind = Answer::VALUE;
      unit.board.run(190000);
      assert(unit.now() == CLIMATE_ACTION_HEATING && !unit.board.running_lost_);
      const uint32_t last_good = unit.board.running_ms_;
      unit.kind = kind;
      unit.board.run(last_good + 179000 - g_sim_ms);
      assert(unit.now() == CLIMATE_ACTION_HEATING && !unit.board.running_lost_);
      unit.board.run(2000);
      assert(unit.now() == CLIMATE_ACTION_IDLE && unit.board.running_lost_);
    }
    unit.kind = Answer::VALUE;
    unit.board.run(100000);
    assert(unit.now() == CLIMATE_ACTION_HEATING && !unit.board.running_lost_);
  }
  // A mode change: idle until an answer to a question asked in the new mode.
  {
    Action unit;
    hear(unit.board, status_1c(HEAT_ON));
    unit.board.run(20000);
    assert(unit.now() == CLIMATE_ACTION_HEATING && unit.asked() == 1);
    unit.delay = 2000;
    unit.board.transmit(status_1c(COOL_ON));
    unit.board.run(1500);
    assert(unit.now() == CLIMATE_ACTION_IDLE && unit.asked() == 2);  // asked at once
    unit.board.run(3000);
    assert(unit.now() == CLIMATE_ACTION_COOLING);
    // The change comes while a question is out: its answer is the old mode's.
    while (unit.asked() == 2) unit.board.step();
    unit.board.transmit(status_1c(HEAT_ON), 100);
    unit.board.run(3000);  // the old answer is in, the new one is not
    assert(unit.now() == CLIMATE_ACTION_IDLE);
    unit.board.run(3000);
    assert(unit.now() == CLIMATE_ACTION_HEATING && unit.asked() == 4);
  }
  // Defrost shows in heat only, with or without the sensor.
  {
    Action unit;
    hear(unit.board, status_1c(HEAT_ON, 0x10));
    assert(unit.now() == CLIMATE_ACTION_DEFROSTING);
    hear(unit.board, status_58(HEAT_ON, 0x6A));  // says nothing about it
    assert(unit.now() == CLIMATE_ACTION_DEFROSTING);
    hear(unit.board, status_1c(COOL_ON, 0x10));
    unit.board.run(3000);
    assert(unit.now() == CLIMATE_ACTION_COOLING);
    hear(unit.board, status_1c(FAN_ON, 0x10));
    assert(unit.now() == CLIMATE_ACTION_FAN);
    hear(unit.board, status_1c(DRY_ON, 0x10));
    assert(unit.now() == CLIMATE_ACTION_DRYING);
    hear(unit.board, status_1c(AUTO_ON, 0x10));
    assert(unit.now() == CLIMATE_ACTION_IDLE);
    hear(unit.board, status_1c(HEAT_OFF, 0x10));
    assert(unit.now() == CLIMATE_ACTION_OFF);
    hear(unit.board, status_1c(HEAT_ON));
    unit.board.run(3000);
    assert(unit.now() == CLIMATE_ACTION_HEATING);
  }
  // A lost end of defrost: the normal rules again after 10 minutes.
  {
    Action unit;
    hear(unit.board, status_1c(HEAT_ON, 0x10));
    unit.board.run(590000);
    assert(unit.now() == CLIMATE_ACTION_DEFROSTING);
    unit.board.run(11000);
    assert(unit.now() == CLIMATE_ACTION_HEATING);
  }
  // Read-only: nothing asked, so nothing assumed.
  {
    Action unit;
    unit.board.set_read_only(true);
    hear(unit.board, status_1c(HEAT_ON));
    unit.board.run(200000);
    assert(unit.asked() == 0 && unit.now() == CLIMATE_ACTION_IDLE);
  }
  // One question serves a sensors: entry and the action.
  for (const uint32_t interval : {30000u, 60000u, 300000u}) {
    bus_sim::SchedulerScope scope;
    Action unit;
    sensor::Sensor sensor;
    std::vector<float> values;
    sensor.add_on_state_callback([&](float v) { values.push_back(v); });
    unit.board.add_polled_sensor(0x95, 1.0f, interval, &sensor, uint8_t(MonitorScale::RAW), ReadSource::E8, 0, 0);
    unit.board.start_scheduled();
    hear(unit.board, status_1c(HEAT_ON));
    unit.board.run(600000);
    const size_t expected = 600000 / std::min(interval, 60000u);
    assert(unit.asked() >= expected - 1 && unit.asked() <= expected + 1);
    assert(values.size() == unit.asked() && unit.now() == CLIMATE_ACTION_HEATING);
  }
  // And an entry without "sensor" for the same number: the same one question.
  for (const uint32_t interval : {30000u, 60000u, 300000u}) {
    Action unit;
    unit.board.running_next_ms_ = g_sim_ms + 15000;
    bus_sim::LogLines lines;
    unit.board.add_polled_sensor(0x95, 1.0f, interval, nullptr, uint8_t(MonitorScale::AUTO), ReadSource::E8);
    unit.board.start_scheduled();
    hear(unit.board, status_1c(HEAT_ON));
    unit.board.run(600000);
    const size_t expected = 600000 / std::min(interval, 60000u);
    assert(unit.asked() >= expected - 1 && unit.asked() <= expected + 1);
    assert(lines.count("E8 id=0x95 raw=01") == unit.asked() && unit.now() == CLIMATE_ACTION_HEATING);
  }
  std::cout << "Climate action checks passed\n";
}

static std::vector<uint8_t> wire(const char *hex) { return hex_bytes(hex); }

static size_t times_sent(const Board &board, const std::vector<uint8_t> &frame) {
  size_t n = 0;
  for (const auto &s : board.sent) n += s.wire == frame;
  return n;
}

static void filter_reset_checks() {
  const auto at_40 = wire("A0 00 10 07 00 00 40 00 FE 00 4B 42 FA");  // captured
  const auto at_41 = wire("A0 00 10 07 00 00 41 00 FE 00 4B 49 BE");  // calculated
  for (const uint8_t address : {0x40, 0x41}) {
    const auto &frame = address == 0x40 ? at_40 : at_41;
    Board board(0x00, address);
    board.run(10000);
    assert(times_sent(board, frame) == 0);  // never by itself
    assert(board.send_filter_reset());
    assert(!board.send_filter_reset());  // still being sent
    board.run(60000);
    assert(times_sent(board, frame) == 3);
    assert(board.send_filter_reset());
    board.run(60000);
    assert(times_sent(board, frame) == 6);
    assert(crc16_mcrf4xx(frame.data(), frame.size() - 2) == (frame[11] << 8 | frame[12]));
  }
  const std::function<void(Board &)> refusals[] = {
      [](Board &b) { b.set_read_only(true); },
      [](Board &b) { b.setting_guard_ = ToshibaAbClimate::SettingGuard::IN_SESSION; },
      [](Board &b) { b.scan_.active = true; },
      [](Board &b) { b.boot_millis_ = g_sim_ms; },  // listening after boot
      [](Board &b) { b.remote_address_available_ = false; },
      [](Board &b) {  // not registered yet
        b.boot_millis_ = g_sim_ms - 50000;
        b.announce_ack_received_ = false;
      },
  };
  for (const auto &refuse : refusals) {
    Board board;
    refuse(board);
    assert(!board.send_filter_reset() && board.raw_write_queue_.empty());
  }
  {
    Board board(0x00, 0x41, FrameFormat::NORMAL);
    assert(!board.send_filter_reset() && board.raw_write_queue_.empty());
  }
  // A frame queued under an address that turns out to be taken is not sent.
  {
    Board board(0x00, 0x40);
    board.remote_address_auto_ = true;
    assert(board.send_filter_reset());
    board.handle_remote_address_collision_(0x40, "test");
    board.run(100000);
    assert(times_sent(board, at_40) == 0 && times_sent(board, at_41) == 0);
  }
  std::cout << "Filter reset checks passed\n";
}

}  // namespace status_test
