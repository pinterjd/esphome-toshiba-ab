"""Real ESPHome configurations for snapshot:, log-only sensors: entries and the removed watch:."""
from pathlib import Path
import subprocess
import sys
import tempfile

import yaml

root = Path(__file__).resolve().parents[1]
work = root / "work"
work.mkdir(exist_ok=True)


def generate(temp, index, climate):
    build = temp / f"build-{index}"
    config = {
        "esphome": {"name": "read-list-config-test", "build_path": str(build)},
        "host": {}, "logger": {"baud_rate": 0},
        "external_components": [{"source": {"type": "local", "path": str(root / "components")}}],
        "uart": {"port": "/dev/null", "baud_rate": 2400, "parity": "EVEN"},
        "climate": [{"platform": "toshiba_ab", "name": "AC", **climate}],
    }
    path = temp / f"case-{index}.yaml"
    path.write_text(yaml.safe_dump(config))
    subprocess.run([sys.executable, "-m", "esphome", "compile", "--only-generate", str(path)], check=True,
                   capture_output=True)
    return (build / "src/main.cpp").read_text(), (build / "src/esphome/core/defines.h").read_text()


def refused(temp, index, climate, message=""):
    try:
        generate(temp, index, climate)
    except subprocess.CalledProcessError as error:
        said = " ".join((error.stdout + error.stderr).decode().split())
        assert message in said, said
        return
    raise AssertionError(f"accepted: {climate}")


with tempfile.TemporaryDirectory(prefix="read-list-config-", dir=work) as temp:
    temp = Path(temp)
    lists = {"monitor": [0x0E, 0xE1], "e8": [0x90, 0x0E], "outdoor_e8": [0x1B]}
    # Without the options there is no define and no setter.
    source, defines = generate(temp, 0, {"frame_format": "hm"})
    assert "ToshibaAbReadSwitch" not in source and "add_polled_sensor" not in source
    assert "USE_TOSHIBA_AB_MONITOR_SCAN" not in defines
    assert "add_snapshot" not in source and "USE_TOSHIBA_AB_SNAPSHOT" not in defines

    # An entry without "sensor": polled, with no sensor behind it.
    entries = [{"address": 0x0E}, {"source": "e8", "address": 0x90, "interval": "60s"},
               {"source": "outdoor_e8", "address": 0xFF}]
    source, defines = generate(temp, 1, {"frame_format": "hm", "sensors": entries})
    for call in ("add_polled_sensor(14, 1.0f, uint32_t(300000), nullptr, 0)",
                 "add_polled_sensor(144, 1.0f, uint32_t(60000), nullptr, 0, toshiba_ab::ReadSource::E8, 0, 0)",
                 "add_polled_sensor(255, 1.0f, uint32_t(300000), nullptr, 0, toshiba_ab::ReadSource::OUTDOOR_E8, 0, 0)"):
        assert call in source, (call, [line for line in source.splitlines() if "add_polled" in line])
    # What only shapes a published value needs one.
    for index, (key, value) in enumerate((("scale", "raw"), ("scale", "temperature"), ("valid_range", {"min": 0}),
                                          ("first_byte", 0), ("byte_count", 1)), 10):
        refused(temp, index, {"frame_format": "hm", "sensors": [{"source": "e8", "address": 1, key: value}]},
                f'{key} shapes a published value: it needs "sensor"')
    refused(temp, 20, {"frame_format": "hm", "sensors": [{"address": 0xFF}]}, "0xFF can't be polled")

    # watch: is gone, and says what to write instead.
    for index, old in enumerate(({"switch": "Watch", **lists}, {"e8": [1]}, None), 30):
        refused(temp, index, {"frame_format": "hm", "watch": old},
                'watch: has been removed. List those numbers under sensors: without "sensor"')

    # snapshot: a button or a switch, the defaults, and the scan engine.
    source, defines = generate(temp, 40, {"frame_format": "hm", "snapshot": {"button": "Snapshot", **lists}})
    assert "#define USE_TOSHIBA_AB_SNAPSHOT" in defines and "#define USE_TOSHIBA_AB_MONITOR_SCAN" in defines
    assert "set_snapshot_switch" not in source
    assert source.count("add_snapshot(") == 5 and "set_setting_mode_guard(true)" in source
    assert "set_snapshot_interval(3600000)" in source and "set_snapshot_quiet_time(500)" in source
    # 0xFF is a command as a monitor code only: E8 number 0xFF is read like any other.
    e8_ff = {"e8": [0xFF], "outdoor_e8": [1, 0xFF]}
    ff_source, _ = generate(temp, 39, {"frame_format": "hm", "snapshot": {"button": "S", **e8_ff}})
    for name in ("E8", "OUTDOOR_E8"):
        assert f"add_snapshot(toshiba_ab::ReadSource::{name}, 0xFF)" in ff_source, name
    source, defines = generate(temp, 41, {"frame_format": "hm", "snapshot": {
        "switch": "Hourly", "interval": "2h", "quiet_time": "250ms", "e8": [1]}})
    assert "set_snapshot_switch" in source and "RESTORE_DEFAULT_OFF" in source
    assert "set_snapshot_interval(7200000)" in source and "set_snapshot_quiet_time(250)" in source
    for index, bad in enumerate((
            {"button": "S"},                                   # no list
            {"e8": [1]},                                       # nothing to start it
            {"button": "S", "monitor": [0xFF]},
            {"button": "S", "outdoor_e8": [2, 2]},
            {"button": "S", "e8": [1], "interval": "59min"},
            {"button": "S", "e8": [1], "quiet_time": "249ms"},
            {"button": "S", "e8": [1], "quiet_time": "501ms"},
    ), 50):
        refused(temp, index, {"frame_format": "hm", "snapshot": bad})
    for index, frame_format in enumerate(("a0", "tu2c", "estia"), 70):
        refused(temp, index, {"frame_format": frame_format, "snapshot": {"button": "S", "e8": [1]}})

    # monitor_scan's E8 buttons, which also turn on the setting-mode guard.
    source, defines = generate(temp, 80, {"frame_format": "hm", "monitor_scan": {"button": "Scan"}})
    assert "ToshibaAbE8ScanButton" not in source and "set_setting_mode_guard" not in source
    source, defines = generate(temp, 81, {"frame_format": "hm", "monitor_scan": {
        "button": "Scan", "e8_button": "Scan E8", "outdoor_e8_button": "Scan outdoor E8"}})
    assert source.count("ToshibaAbE8ScanButton(") == 2 and "set_setting_mode_guard(true)" in source
    for name in ("E8", "OUTDOOR_E8"):
        assert f"toshiba_ab::ReadSource::{name});" in source, name

print("Read list config checks passed")
