// A board with monitor entries only: every query, when it goes out and what is
// published, over 150 s. Included by test_estia_telemetry.cpp after
// test_hm_transmit.h. The expected lines were taken from the commit before E8
// joined the queue (built there with CAPTURE_MONITOR_SESSION).
#pragma once

static std::vector<std::string> monitor_session(FrameFormat format) {
  SendUnit unit(format);
  unit.set_monitor_temperature_unit(uint8_t(MonitorUnit::FAHRENHEIT));
  unit.set_monitor_code_table_vrf(true);
  std::vector<std::string> out;
  uint32_t clock = 0;
  const auto note = [&](const std::string &text) { out.push_back(std::to_string(clock) + " " + text); };
  struct Entry {
    uint8_t id;
    float scale;
    MonitorScale mode;
    uint32_t interval;
  };
  const Entry entries[] = {{0x02, 1.0f, MonitorScale::AUTO, 9000},
                     {0x68, 1.0f, MonitorScale::AUTO, 11000},
                     {0x68, 1.0f, MonitorScale::RAW, 11000},
                     {0x94, 0.5f, MonitorScale::AUTO, 13000},
                     {0x19, 1.0f, MonitorScale::TEMPERATURE, 17000}};
  sensor::Sensor sensors[5];
  for (size_t i = 0; i < 5; ++i) {
    const Entry &e = entries[i];
    unit.add_polled_sensor(e.id, e.scale, 0, &sensors[i], uint8_t(e.mode));
    sensors[i].add_on_state_callback([&note, e](float v) {
      char text[40];
      std::snprintf(text, sizeof(text), "%02X/%u = %.3f", e.id, unsigned(e.mode), v);
      note(text);
    });
  }
  unit.last_sensor_query_ms_ = millis() - MONITOR_QUERY_SPACING_MS;
  int asked = 0;
  for (; clock < 150000; clock += 250) {
    for (const auto &e : entries)
      if (clock % e.interval == 0) unit.enqueue_sensor_query_(e.id);
    // The 1 s timer's timeout.
    if (clock % 1000 == 0 && unit.sensor_query_outstanding_ &&
        millis() - unit.last_sensor_query_ms_ > unit.sensor_query_timeout_ms_) {
      unit.sensor_query_outstanding_ = false;
      unit.last_sensor_query_id_ = 0xFF;
    }
    const size_t before = unit.uart.writes.size();
    unit.transmit();
    for (size_t i = before; i < unit.uart.writes.size(); ++i) {
      note(wire_text(unit.uart.writes[i]));
      ++asked;
      // Answers in turn: classic, HM, "not available", none; "busy" once.
      const auto reply = [&](const char *classic, const char *hm) {
        const bool wrapped = format == FrameFormat::HM && asked % 2 == 0;
        const auto f = wrapped ? hm_wire_frame(hm_wrap(hex_bytes(hm))) : classic_reply(classic);
        assert(unit.receive_data_frame(&f));
      };
      if (asked == 20) {
        reply("00 40 1A 07 80 EF 80 00 A3 00 2C", "A0 00 1A 0D 00 08 00 00 40 00 EF 00 80 00 A3 00 2C");
      } else if (asked % 7 == 3) {
        reply("00 40 1A 07 80 EF 80 00 A2 00 2C", "A0 00 1A 0D 00 08 00 00 40 00 EF 00 80 00 A2 00 2C");
      } else if (asked % 7 != 5) {
        reply("00 40 1A 07 80 EF 80 00 2C 00 48", "A0 00 1A 0D 00 08 00 00 40 00 EF 00 80 00 2C 00 4A");
      }
    }
    unit.last_sensor_query_ms_ -= 250;
    unit.monitor_busy_since_ms_ -= 250;
  }
  return out;
}

#ifdef CAPTURE_MONITOR_SESSION
static void monitor_session_checks() {
  for (const auto format : {FrameFormat::NORMAL, FrameFormat::HM}) {
    std::cout << "static const std::vector<std::string> MONITOR_SESSION_" << (format == FrameFormat::HM ? "HM" : "NORMAL")
              << "{\n";
    for (const auto &line : monitor_session(format)) std::cout << "    \"" << line << "\",\n";
    std::cout << "};\n";
  }
}
#else
#include "monitor_session.inc"

static void monitor_session_checks() {
  assert(monitor_session(FrameFormat::NORMAL) == MONITOR_SESSION_NORMAL);
  assert(monitor_session(FrameFormat::HM) == MONITOR_SESSION_HM);
  std::cout << "Monitor session checks passed\n";
}
#endif
