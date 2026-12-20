// Build with ESPHome's generated host headers; see tests/README.md.
#include "components/toshiba_ab/toshiba_ab.h"
#include <cassert>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

// The raw-log hooks exist only in VERBOSE builds; see tests/README.md.
static_assert(TOSHIBA_AB_RAW_LOG, "build with -DESPHOME_LOG_LEVEL=6");

namespace esphome {
uint32_t millis() { return 0; }
// Other VERBOSE log lines are not under test; discard them.
void esp_log_printf_(int, const char *, int, const char *, ...) {}
}  // namespace esphome

using esphome::toshiba_ab::DataFrameReader;
using esphome::toshiba_ab::format_raw_log_line;
using esphome::toshiba_ab::FrameFormat;
using esphome::toshiba_ab::RawCrc;
using esphome::toshiba_ab::RawLogEntry;
using Bytes = std::vector<uint8_t>;

static const Bytes AH_58{0xA0, 0x00, 0x58, 0x21, 0x00, 0x08, 0x00, 0x00, 0xFE, 0x00, 0x81, 0x35, 0x44,
                         0x00, 0x00, 0x6A, 0x72, 0xE9, 0x00, 0x55, 0x55, 0x40, 0x00, 0x00, 0x00, 0x76,
                         0x6E, 0x55, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x53, 0xB1};
static const char AH_58_HEX[] =
    "A0 00 58 21 00 08 00 00 FE 00 81 35 44 00 00 6A 72 E9 00 55 55 40 00 00 00 76 6E 55 00 00 00 00 00 01 00 00 00 "
    "53 B1";
static const Bytes AH_PING{0xA0, 0x00, 0x10, 0x07, 0x00, 0x08, 0x00, 0x00, 0xFE, 0x00, 0x8A, 0x75, 0x05};

// Same buffer as ToshibaAbClimate::raw_log_().
static constexpr size_t LINE_SIZE = 320;
// Logger line prefix "[V][tcc_link.raw:NNNN]: " plus colour codes, and the
// default logger tx_buffer_size.
static constexpr size_t LOGGER_OVERHEAD = 40;
static constexpr size_t LOGGER_TX_BUFFER_SIZE = 512;

static std::string format(const RawLogEntry &entry, size_t size = LINE_SIZE) {
  std::vector<char> out(size + 1, '#');
  const size_t len = format_raw_log_line(out.data(), size, entry);
  assert(len < size || size == 0);
  if (size > 0) {
    assert(out[len] == '\0');
    assert(std::strlen(out.data()) == len);
  }
  assert(out[size] == '#');  // Never writes past out_size.
  return size > 0 ? std::string(out.data()) : std::string();
}

static RawLogEntry rx(const char *fmt, const Bytes &bytes, RawCrc crc, uint32_t gap) {
  RawLogEntry e;
  e.format = fmt;
  e.crc = crc;
  e.gap_ms = gap;
  e.data = bytes.data();
  e.len = bytes.size();
  return e;
}

static std::vector<std::string> lines;
static void collect(void *, const RawLogEntry &entry) { lines.push_back(format(entry)); }

static DataFrameReader observed_reader(FrameFormat format) {
  DataFrameReader reader;
  reader.set_frame_format(format);
  reader.set_raw_observer(&collect, nullptr);
  lines.clear();
  return reader;
}

static unsigned feed(DataFrameReader &reader, const Bytes &bytes) {
  unsigned completed = 0;
  for (uint8_t b : bytes) {
    if (reader.put(b)) {
      ++completed;
      reader.reset(false);
    }
  }
  return completed;
}

int main() {
  // ── Formatter ──
  assert(format(rx("hm", AH_58, RawCrc::OK, 812)) == std::string("RX hm     n=39 crc=ok  gap=812ms ") + AH_58_HEX);
  assert(format(rx("normal", {0x00, 0xFE, 0x10, 0x02, 0x80, 0x8A, 0xE6}, RawCrc::BAD, 5)) ==
         "RX normal n=7 crc=bad gap=5ms 00 FE 10 02 80 8A E6");
  assert(format(rx("hm", {0x00, 0x40, 0x1A}, RawCrc::NA, 0)) == "RX hm     n=3 crc=n/a gap=0ms 00 40 1A");

  const Bytes echoed{0x40, 0x00, 0x11};
  RawLogEntry echo = rx("normal", echoed, RawCrc::OK, 61);
  echo.echo = true;
  assert(format(echo) == "RX normal n=3 crc=ok  echo gap=61ms 40 00 11");

  const Bytes one{0x05};
  RawLogEntry discard = rx("hm", one, RawCrc::NA, 230);
  discard.discard_reason = "idle";
  assert(format(discard) == "RX hm     discard(idle) n=1 gap=230ms 05");
  discard.data = nullptr;
  discard.len = 0;
  assert(format(discard) == "RX hm     discard(idle) n=0 gap=230ms");

  const Bytes tx_bytes{0x40, 0x03, 0x17, 0x08, 0x08, 0x80, 0xEF, 0x00, 0x2C, 0x08, 0x00, 0x02, 0x1D};
  RawLogEntry tx = rx("normal", tx_bytes, RawCrc::NA, 640);
  tx.direction = "TX";
  assert(format(tx) == "TX normal n=13 gap=640ms 40 03 17 08 08 80 EF 00 2C 08 00 02 1D");

  // Pieces are joined in wire order.
  const uint8_t f0[] = {0xF0, 0xF0}, body[] = {0x0A, 0x90}, end[] = {0xA0};
  RawLogEntry pieces;
  pieces.format = "tu2c";
  pieces.discard_reason = "end";
  pieces.prefix = f0;
  pieces.prefix_len = 2;
  pieces.data = body;
  pieces.len = 2;
  pieces.suffix = end;
  pieces.suffix_len = 1;
  assert(format(pieces) == "RX tu2c   discard(end) n=5 gap=0ms F0 F0 0A 90 A0");

  // Real frames (about 40 bytes; HM broadcasts up to ~80) fit whole and leave
  // room for the logger's prefix within the default tx_buffer_size.
  Bytes eighty(80, 0xAB);
  std::string line = format(rx("hm", eighty, RawCrc::OK, 4294967295u));
  assert(line.find("..") == std::string::npos);
  assert(line.size() + LOGGER_OVERHEAD < LOGGER_TX_BUFFER_SIZE);
  line = format(rx("hm", AH_58, RawCrc::OK, 4294967295u));
  assert(line.size() + LOGGER_OVERHEAD < LOGGER_TX_BUFFER_SIZE);

  // The largest buffer the reader can hold is truncated with a count.
  Bytes huge(esphome::toshiba_ab::DATA_FRAME_MAX_SIZE, 0x11);
  RawLogEntry big = rx("tu2c", huge, RawCrc::OK, 4294967295u);
  big.prefix = f0;
  big.prefix_len = 2;
  big.suffix = end;
  big.suffix_len = 1;
  line = format(big);
  assert(line.size() < LINE_SIZE);
  const size_t more = line.rfind(" ..+");
  assert(more != std::string::npos);
  const unsigned omitted = std::stoul(line.substr(more + 4));
  const size_t shown = (more - line.find(" F0")) / 3;
  assert(shown + omitted == huge.size() + 3);

  // Tiny buffers stay NUL-terminated and in bounds.
  assert(format(rx("hm", AH_58, RawCrc::OK, 1), 0).empty());
  assert(format(rx("hm", AH_58, RawCrc::OK, 1), 1).empty());
  assert(format(rx("hm", AH_58, RawCrc::OK, 1), 12) == "RX hm     n");
  line = format(rx("hm", AH_58, RawCrc::OK, 1), 48);
  assert(line.rfind(" ..+") != std::string::npos);

  // ── Through the reader: wire bytes before canonicalisation ──
  {
    auto reader = observed_reader(FrameFormat::HM);
    assert(feed(reader, AH_58) == 1);
    assert(lines.size() == 1);
    assert(lines[0] == std::string("RX hm     n=39 crc=ok  gap=0ms ") + AH_58_HEX);
    // The frame the component processes is still canonicalised.
    assert(reader.frame.raw[0] != 0xA0);
  }
  {
    auto reader = observed_reader(FrameFormat::HM);
    Bytes bad = AH_58;
    bad[19] ^= 0x01;
    assert(feed(reader, bad) == 1);
    assert(lines.size() == 1 && lines[0].find("n=39 crc=bad") != std::string::npos);
  }
  {
    // Out-of-range byte, an equal-address header, an unwrapped HM frame
    // (checksum not checked) and an idle discard of a partial frame.
    auto reader = observed_reader(FrameFormat::HM);
    const Bytes stream{0xC9, 0x40, 0x40, 0xFE, 0x10, 0x02, 0x80, 0x8A, 0xE6};
    assert(feed(reader, stream) == 1);
    feed(reader, Bytes(AH_PING.begin(), AH_PING.end() - 1));
    reader.report_pending_discard("idle");
    assert(lines.size() == 4);
    assert(lines[0] == "RX hm     discard(source) n=1 gap=0ms C9");
    assert(lines[1] == "RX hm     discard(header) n=1 gap=0ms 40");
    assert(lines[2] == "RX hm     n=7 crc=n/a gap=0ms 40 FE 10 02 80 8A E6");
    assert(lines[3] == "RX hm     discard(idle) n=12 gap=0ms A0 00 10 07 00 08 00 00 FE 00 8A 75");
  }
  {
    auto reader = observed_reader(FrameFormat::HM);
    const Bytes bad_length{0x00, 0xFE, 0x10, 0x01};
    feed(reader, bad_length);
    assert(lines.size() == 1 && lines[0] == "RX hm     discard(length) n=4 gap=0ms 00 FE 10 01");
  }
  {
    auto reader = observed_reader(FrameFormat::NORMAL);
    assert(feed(reader, {0x00, 0xFE, 0x10, 0x02, 0x80, 0x8A, 0xE6}) == 1);
    assert(lines.size() == 1 && lines[0] == "RX normal n=7 crc=ok  gap=0ms 00 FE 10 02 80 8A E6");
  }
  {
    // A0 strips the A0 00 prefix from its buffer; the log restores it.
    auto reader = observed_reader(FrameFormat::A0);
    assert(feed(reader, Bytes{0x55}) == 0);
    assert(feed(reader, AH_PING) == 1);
    assert(lines.size() == 2);
    assert(lines[0] == "RX a0     discard(sync) n=1 gap=0ms 55");
    assert(lines[1] == "RX a0     n=13 crc=ok  gap=0ms A0 00 10 07 00 08 00 00 FE 00 8A 75 05");
  }
  for (auto format : {FrameFormat::TU2C, FrameFormat::ESTIA}) {
    // TU2C strips F0 F0 and the trailing A0; the log restores them.
    auto reader = observed_reader(format);
    const Bytes tu2c{0xF0, 0xF0, 0x0A, 0x90, 0xFF, 0xFF, 0x00, 0x3A, 0xD2, 0xA0};
    assert(feed(reader, tu2c) == 1);
    Bytes corrupt = tu2c;
    corrupt[8] ^= 1;
    assert(feed(reader, corrupt) == 1);
    Bytes no_end = tu2c;
    no_end.back() = 0x00;
    assert(feed(reader, no_end) == 0);
    const std::string name = format == FrameFormat::TU2C ? "tu2c " : "estia";
    assert(lines.size() == 3);
    assert(lines[0] == "RX " + name + "  n=10 crc=ok  gap=0ms F0 F0 0A 90 FF FF 00 3A D2 A0");
    assert(lines[1] == "RX " + name + "  n=10 crc=bad gap=0ms F0 F0 0A 90 FF FF 00 3A D3 A0");
    assert(lines[2] == "RX " + name + "  discard(end) n=10 gap=0ms F0 F0 0A 90 FF FF 00 3A D2 00");
  }

  // Without an observer the reader does exactly what it did before.
  {
    DataFrameReader plain;
    plain.set_frame_format(FrameFormat::HM);
    lines.clear();
    assert(feed(plain, AH_58) == 1);
    assert(lines.empty());
  }

  std::cout << "Raw frame log checks passed\n";
}
