# Reader regression checks

## Running the checks

```sh
tests/run_all.sh          # quick: ESPHome 2026.9.1, rebuilds only what changed
tests/run_all.sh --full   # from scratch with 2026.9.1 and 2026.12.2
```

Neither builds for the ESP8266. The script looks for each ESPHome version in `ESPHOME_PYTHON`, `work/venv*`,
`work/tools/venv*` and `python3`, and says how to install a missing one. Steps run in parallel; their logs are in
`work/run_all/<version>/`.

Quick mode keeps objects in `work/obj/`. An object is rebuilt when the content of a file it was compiled from
changes (g++ `-MMD`; file times are not used), and all of them when the flags, the compiler, the ESPHome version or the generated source change.
"Generated source" leaves out the tree's copies of `components/`, which are tracked file by file, and
`build_info_data`. The config tests are skipped, with a message, when `components/*.py`, `tests/*.yaml` and
`tests/test_*_config.py` all match HEAD.

## Reader checks

These checks exercise the component's actual `DataFrameReader` with clean,
zero-prefixed, back-to-back, and invalid-CRC PING frames, plus the option that
allows equal source and destination addresses.

Generate an ESPHome host build using this repository's local component, then
run from the repository root (replace the include path with that build's `src`
directory):

```sh
mkdir -p work
g++ -std=c++20 -DUSE_HOST -DESPHOME_LOG_LEVEL=0 \
  -I. -I/path/to/host-build/src tests/test_reader_resync.cpp \
  -o work/test_reader_resync
work/test_reader_resync
```

Keep assertions enabled (do not define `NDEBUG`). No hardware is needed.

`tests/test_reader_hm.cpp` builds the same way. It replays captured HM wire
frames (issue #323) and checks the two-byte CRC-16/MCRF4XX trailer on
`A0:00`-wrapped frames: single and back-to-back frames, a status frame
following a remote frame with and without idle gaps, a flipped bit, a truncated
frame, the canonical layout, and unwrapped (classic) frames keeping the one-byte
XOR trailer, including a wall head's classic `0x58` between wrapped frames.

`tests/test_raw_log.cpp` builds the same way but with `-DESPHOME_LOG_LEVEL=6`
(VERBOSE), because the raw-log hooks are compiled only into VERBOSE builds. It covers the `tcc_link.raw`
line formatter (frames, discards, TX, echo, empty and truncated input, the
longest headers, small buffers), the fixed event queue (40-byte cap, merged
discards, drop counting when full) and the events the real reader queues for HM,
Normal, A0, TU2C and first-generation Estia frames and discards, using the wire
bytes before canonicalisation.

The host integration suite also verifies the pre-keep-alive transmit hold-off
for Normal, HM, TU2C, first-generation ESTIA and A0. Checks cover the 4.5-second
boundary, late/missing keep-alives, clock rollover and timestamp zero, source and
checksum rejection (HM via its wire CRC-16 trailer), independent status traffic,
queued/raw frames, sensor-query deferral, command retries and post-RX silence.
HM mixed-framing checks replay a wall head's classic `0x58` captures and an air
handler's wrapped `0x58` through the production reader and receive path, and
reject a classic frame with a bad XOR in HM mode as a CRC failure.
HM sensor-reply checks send the board's real 0x17 query and replay captured
wrapped 0x1A replies (TA, TCJ, an air handler's TA and a "not available" TO),
a below-zero TCJ, a reply addressed to another remote, the air handler's 7-byte
"not available" form and the classic 16-bit fan-speed reply.
HM monitor temperatures are whole °F (UL models) converted to °C, including a
negative value; `monitor_temperature_unit: celsius` reads whole °C, a
classic-framed reply on an HM bus decodes the same way, and classic TCC-Link
keeps its signed whole degrees. `tests/test_monitor_config.py` checks the
generated code for the monitor options.
HM monitor checks replay HM-wrapped replies addressed to the board for each
captured code (TA, TCJ, TC1, TO, TD, TL1, Pd, Ps, capacity, PMV, unit count, an
unknown code) plus the manual-only power and energy scales, every `scale:` name
and a numeric factor, `celsius` and a negative value. They verify the A2
back-off (three in a row, the 30-minute retry, reset on success), that replies
to the AWSU52 at 0x40 (HM, A2 and classic-framed) leave the board's query
outstanding, that a reply with no query outstanding is ignored, the 1-second
query spacing, and that classic TCC-Link keeps its raw-times-factor decoding.
Setting-mode checks replay the captured AWSU52 field-menu frames (CRC-checked
by the HM reader) on the air handler bus: two back-to-back sessions, with no
query sent, no monitor value published and HA commands dropped from the first
enter frame until settle after the second exit, the garbage `FF E1` reply
dropped uncounted, and the guard clearing once. They also cover `A3` (busy
back-off and the guard it starts), both failsafes, the wall-head bus where only
the master's exit echo is seen (the 0x55 report is held), that without the
option Normal and HM ignore the frames and keep sending commands, and that TU2C,
Estia and A0 ignore them.
Plausibility checks replay the wall head's `FF E1` replies to TA and TCJ
(nothing published, the 0x55 report keeps the last good TA and never sends
0x08). They check that every other TA is published while the TA range and the
jump filter (an outlier is held then dropped; a confirmed step is accepted)
decide only what the report may send, the 10-minute last-good age, an
out-of-range external sensor falling back to TA, `valid_range` on another
code, and the sentinel applying only to temperature codes.
Power-restore checks replay both buses. On the air handler: two back-to-back
sessions keep the first snapshot and send exactly one restore, confirmed by
ACK and status; a replayed AWSU52 power-on cancels it; the option off and the
switch off send nothing; one retry when the unit stays off; no ACK or an A3
brings the guard back and the restore waits for the next exit, and the
failsafe cancels it. On the wall head: an uncommanded off is inferred and
restored, but not an off by the board's own HA command, one followed by
another remote's power-off, or one older than the window. With a hint: the
guard and snapshot start at the hint, an IR-style off before it stays off, a
restore needs the local exit (never hint-off alone), repeats keep the hint
fresh, a stale or offline hint falls back to inference, and a working hint
that showed no session blocks inference.
Legacy-default checks replay HM-wrapped and classic-framed replies with no
monitor options set and compare every published value, as float bits, with
the output of 54e83ca's code for the same replies. They also check that the
`FF E1` sentinel and the TA range (for the report) still apply, and that a named scale works
without a code table.
Initial binary-sensor checks verify that Filter Alert and Remote Error publish
their first decoded value, including false, and that a 0x1C status (which does
not carry the filter flag) publishes nothing.
HM registration checks replay the master's ACKs of the board's 0x15/0x0C
keep-alive (the wall head's classic reply to 0x40, the air handler's classic
reply to 0x41 and an HM-wrapped reply to 0x41) and verify that they don't
register the board, which goes on announcing and holds commands until 80 s after
boot. The 0x0D announce ACK registers and ends the announces, the head's presence
probe neither registers nor causes a transmission, and an address collision with
the AWSU52 still moves the board.
HM announce checks run the loop over simulated time: accepted at once, busy twice
and then accepted, never answered (the schedule, a round every 30 s
for five minutes, then the unit back), only the classic announce answered
and an announce held up in the queue.
`frame_format: auto` with `master: auto` runs real bytes through `loop()`: a
classic unit at `0x03` is announced to at 40 s and registered at once; with an HM
unit no classic announce goes before the bus is identified, and a frame with a
bad CRC does not hold it back.
Four-byte command ACK checks replay the wall head's 0x11 command and its
captured `80 A1 00 4C` reply, and the HM-wrapped `A1 00 00 4C` form addressed to
0x41: each completes the command after one attempt with no retries. The
AWSU52's ACKs to 0x40, a different echoed opcode2 or a misplaced marker do not,
and the two-byte ACK still matches.
Target-range checks replay a classic 0x58 with target byte 0x5A and verify the
climate entity publishes 10.0 °C. Normal/HM accept 5–35 °C targets; TU2C keeps
16–29 °C.

An outdoor DN read's wrapped reply (status `0x14`) arriving with a monitor query outstanding, during ordinary
polling and during a scan, leaves the query pending and the real reply is still taken.

A wired remote's HM-wrapped ping (captured, no mode byte) lists the remote in the bus inventory and changes
no address.

Monitor-scan checks (`monitor_scan:`, built into the host tree by `tests/estia_host.yaml` and run with a
simulated clock) replay a scan over an air-handler bus with every kind of answer (value, A2, A3 then a
value, A3 twice, no reply, a reply that arrives after its timeout, and an unrecognised status) and a
classic wall-head bus. They verify that only the standard monitor query is ever queued, the 1 s spacing,
the 5 s timeout and the 10 s A3 wait, that a late reply is never credited to the next code, the exact log
lines and counts, that regular polling is held and resumes, that no sensor, A2 back-off or A3 pause is
touched, the abort on a `10/61` session frame (and no resume afterwards), on the stop button and on
`read_only`, the refusals (guard active, `read_only`, already running, wrong bus, not registered) and the
progress text. The runner then parses the captured log, dressed with ESPHome, ANSI and logger prefixes,
with `tools/parse_monitor_scan.py` (`tests/test_monitor_scan_parser.py` also checks the script on a
synthetic log by itself). The host tree is compiled with `-DTOSHIBA_AB_SCAN_TEST_CLOCK`, which swaps the
scan's clock and log sink for test ones.

E8 read checks (`tests/test_e8_reads.h`) send every documented question and decode every documented answer in
both framings, on classic and HM buses. They cover one number read from all three sources, each kind of
question hearing each other kind of answer first, answers to another remote, from another unit, late or never
asked for, the `A2` back-off per number and the `A3` pause for all, command ACKs while a question waits, byte
ranges and scales, 32 waiting questions, everything that holds a question back, and `frame_format: auto`.
`tests/test_monitor_session.h` compares a board with only monitor entries, query by query and value by value
over 150 s, with what it did before E8 joined the queue. `tests/test_e8_config.py` checks the YAML options.

Command ACK checks send a `0x11` command through the queue and confirm that both
the two-byte `80 A1` and four-byte `80 A1 00 4C` replies complete it.

Bus simulator checks (`tests/test_bus_sim.h`) run the board's `loop()` in simulated time (the runner links
with `-Wl,--wrap` to replace `millis()` and `random_uint32()`): bytes arrive at 2400 baud, the board's own writes
block and echo, and the unit answers what it is asked. The random numbers (send jitter, scheduler delays) come
from a generator seeded once per run, so a run can be repeated: `SIM_SEED=<number>` overrides the seed, and a
failing run prints the one it used. The checks are meant to pass with any seed. They check that questions queued before registration stay queued and
are each asked once afterwards, with the announce ACK and without it.

Timer checks (`tests/test_scheduler.h`) call the real `setup()` and let ESPHome's scheduler fire its timers in
the same simulated time (`millis_64()` is replaced too): the repeated announce, the periodic temperature report,
the query timeout, the setting-mode guard clearing, the night operation re-send and the setpoint correction.
Every interval starts after a random delay of up to half of it, at most 5 s.

Mode checks (`tests/test_modes.h`) verify, on the Normal and HM formats, the exact frames queued for Dry,
Heat/Cool and Fan only, that Off queues the power-off alone, and the HA mode and action shown for Dry, Fan only
and Auto (cooling, heating and idle).

Further checks (`tests/test_gaps.h`) cover the vent bit of a `0x58` status, the 500 ms wait after the board's own
frame with no echo to hide it, and the wall-mounted louvre select: command bytes, status decoding and the
refusals (HM bus, no status yet, position out of range).

`tests/test_status_features.h` checks `defrosting:` (0x1C only, unknown at boot, HM only) and
`action_from_unit:` on the simulated bus: each E8 `95` answer, no answer, answers stopping and returning, a
mode change, defrost, and one question shared with `sensors:` entries with and without a sensor. It also checks the
`filter_reset:` frame's bytes, that a press sends it exactly three times, and each refusal.

`max_age` checks (`tests/test_max_age.h`) cover expiry and recovery, a steady live source, a dead source after a
reboot, `millis()` wrapping and the `0x42` reports through the real timers. `tests/test_report_sensor_config.py`
checks its options and the interval warning.

**Known failure `louvre-auto-6`.** A unit can report Auto as mode 6. `decode_status_mode()` reads that as Auto,
but `decode_wall_mounted_louvre_()` keeps the 6, so `control_wall_mounted_louvre()` refuses every position while
the unit is in Auto. Upstream main has the same bug (checked at `2dd5abe`). Boards on an HM bus can't hit it:
the HM louvre select takes the mode as the climate entity reads it. The check asserts the refusal, so it passes while the bug is
there and fails once it is fixed, until the check and this note are changed.

Full auto-detection checks (`tests/test_detect.h`) give every captured frame (`tests/detect_frames.inc`) to the
detector with and without the UART's error flag, then run whole boards from boot through the real `setup()` on the
simulated bus, with the flag modelled from each side's parity: nothing sent before 40 s, parity of every write,
late and silent buses. The hardware flag, the run-time parity change and the software UART's restart are not
covered.

Log-only checks (`tests/test_log_reads.h`) run `sensors:` entries without `sensor` through `setup()`'s own
timers: a monitor code, an indoor and an outdoor E8 number (a six-byte answer), a refused number, and one number
in several entries, asked once per interval. They read the component's log lines, so the host tests are built
at DEBUG level and linked with `--wrap` on `esp_log_printf_` and `esp_log_str_`. `tests/test_read_list_config.py` checks the YAML
options of these entries and of `snapshot:`, and the error for the removed `watch:`.

Check code read checks (`tests/test_check_code_read.h`) run on the simulated bus as the bedroom head: a fault
marked with no broadcast, one that clears before the answer or before the read is sent, refusals (`A2`, `A3`), no
answer, another unit's address and other unusable bytes, a stale code that must not reach `fault_code`, a
broadcast that wins before or after the answer, no read without `last_fault_code`, and the sequence captured
2027-01-01 at 02:20 (with the memory answer read later that day). They check the read's bytes, that nothing else
reads memory and that nothing is written.

`snapshot:` checks (`tests/test_snapshot.h`) run on the same simulated bus (`tests/test_bus_sim.h`): a full list; lost, late, busy and
refused answers; five misses; each reason to stop; a command and a temperature report in the middle; polling
before and after; another remote asking its own questions; a message half received; and the hourly turns.
The load and timing checks also print what they measure; the full-range code and memory
scans must finish within about 10 % of their durations of December 2026. The same file checks `monitor_scan:`'s E8 and
outdoor E8 buttons over `00`–`FF`.

## Estia R32 telemetry

Generate a host source tree and run the integration checks with ESPHome 2026.9.1
or 2026.12.2 (CI runs both) and a C++20 compiler:

```sh
esphome compile --only-generate tests/estia_host.yaml
python3 tests/run_estia_telemetry.py work/estia-host/src
```

Checks cover temperature conversions, STATUS and event offsets, missing sensors,
truncated payloads, extra E8 values, zone traits, zone-only setback feedback,
and the CRC-validated receive path. The host GPIO shims replace only the existing board
setup calls; decoding and ESPHome sensor/climate publishing use production code.

Zone control checks verify CRC-valid outgoing frames, full 7–65 °C targets with
20–40 °C visuals, read-only mode, Automatik suppression, late ACK handling and
Zone-2-only mode/power sequencing. The runner uses GCC's `-fno-access-control`
only for tests to inspect the production send queue. The host shim also defines
the ESP8266 Arduino `word(...)` macro to catch naming collisions.

Configuration/default/visual override checks:

```sh
python3 tests/test_estia_config.py
esphome compile tests/estia_esp8266.yaml
```

GitHub Actions (`.github/workflows/estia.yml`) runs `tests/run_all.sh --full` with each ESPHome version and
compiles every `*_esp8266.yaml` fixture here, one job each (add a new fixture to the workflow's list), on each push to any branch, and on pull requests from other repositories.
`monitor_scan_esp8266.yaml` builds the scan alone; `monitor_scan_full_esp8266.yaml` adds `quiet_time`,
`max_pause`, the memory scan and `snapshot:`, which change the code by `#define`.

A0 demand checks verify unknown startup without zero heartbeats, master-echo and
interface payload offsets, CRC/length/address/range rejection, retained AI2/AI3
channels, explicit zero, pending-command protection, startup silence, read-only
decoding, enable/disable behavior and isolation from the other protocols.
The restored-slider check uses ESPHome's actual template-number setup and
preferences to verify startup forwarding of saved 6 and 0 without a master echo,
rejection of invalid stored values, later slider changes, and startup hold-off.
Preferences are isolated in the test runner's temporary directory.

Custom preset API compatibility checks (legacy traits API, current entity API,
and transitional releases exposing both):

```sh
g++ -std=c++17 -Wall -Wextra -Werror -I. tests/test_climate_compat.cpp -o /tmp/test_climate_compat
/tmp/test_climate_compat
```

First-generation fault checks replay captured A01/F23/E09/clear broadcasts,
verify checksum/source/destination/length rejection, independent remote status,
no-fault boot defaults and unknown timeout/reconnection behavior. Startup/recovery
refresh checks verify a single captured query with the selected controller address,
boot/master/timing/address guards, read-only deferral, no periodic retries, actual
reply-driven state updates and isolation from other protocols. Configuration checks verify both default diagnostic entities
on R410A only, including naming overrides. The first-generation ESP8266 fixture
includes the native API to compile unknown-state notifications.

The host suite also checks first-generation DN read/write frames, query
serialization, timeout recovery, reply checksums/addresses/codes, signed curve
shift values and read-only/boot guards. Configuration checks cover the optional
`curve_shift` entity and reject other frame formats. Compile its ESP8266 path with:

```sh
esphome compile tests/estia_curve_esp8266.yaml
```

First-generation status temperature checks replay the 18-byte `0x15` status
layout from issue #242. They cover byte-13 Zone 1 readings when byte 14 is empty,
byte-14 precedence when populated, empty temperature slots, absent DHW sensors,
short status frames and checksum rejection. Byte-14 compatibility is tested at
the same length; the leading `0x15` includes three framing bytes stripped by the reader.

First-generation setpoint checks replay the accepted 20°C cooling command and
exercise Cool 7–25°C, unchanged Heat 20–65°C, full companion bytes and checksums,
both remote addresses, pending/explicit modes, selected mode while Off, running
Auto and retained Auto while Off,
invalid values, read-only mode and startup transmission guards. See
[the setpoint reference](../docs/estia_first_gen_setpoints.md) for provenance and
hardware-validation limits.
First-generation DHW demand checks cross all four Auto/DHW-enable combinations
with Zone 1 enable and both heating-activity bits through the CRC-validated
receive path. DHW reports its own enable; Zone 1 Auto and both temperature
targets remain independent. These logical states do not establish physical
heating or compressor operation.
First-generation mode checks replay the Series 5 DHW-availability status bit
with both captured status lengths. They verify Heat/Cool/Auto command bytes,
independence from DHW On/Off, startup deferral and cancellation, live status
updates, malformed/wrong-source rejection, and read-only/boot send guards.

## ESP8266 software TX selection

```sh
python3 tests/test_software_tx_config.py
```

These real ESPHome codegen checks cover the GPIO12 / hardware-RX split, automatic
and explicit hardware RX, EVEN/NONE/ODD parity, pin inversion and exclusion of
hardware TX, legacy GPIO10 TX and configurations without component-owned hardware RX. The existing
ESP8266 fixtures compile the bundled EspSoftwareSerial backend, and host tests
continue to exercise frame bytes, bus guards and retries across all protocols.
Physical bit timing and long-term watchdog stability require hardware testing.
