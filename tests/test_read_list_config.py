"""Real ESPHome configurations for watch: and snapshot:."""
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


def refused(temp, index, climate):
    try:
        generate(temp, index, climate)
    except subprocess.CalledProcessError:
        return
    raise AssertionError(f"accepted: {climate}")


with tempfile.TemporaryDirectory(prefix="read-list-config-", dir=work) as temp:
    temp = Path(temp)
    lists = {"monitor": [0x0E, 0xE1], "e8": [0x90, 0x0E], "outdoor_e8": [0x1B]}
    # Without the options there is no define and no setter.
    source, defines = generate(temp, 0, {"frame_format": "hm"})
    assert "add_watch" not in source and "ToshibaAbReadSwitch" not in source
    assert "USE_TOSHIBA_AB_WATCH" not in defines and "USE_TOSHIBA_AB_MONITOR_SCAN" not in defines
    assert "add_snapshot" not in source and "USE_TOSHIBA_AB_SNAPSHOT" not in defines

    # watch: every number of every list, and a switch that is off but keeps its state.
    source, defines = generate(temp, 1, {"frame_format": "hm", "watch": {"switch": "Watch", **lists}})
    assert "#define USE_TOSHIBA_AB_WATCH" in defines and "USE_TOSHIBA_AB_MONITOR_SCAN" not in defines
    assert source.count("add_watch(") == 5 and "set_watch_interval(60000)" in source
    assert "RESTORE_DEFAULT_OFF" in source
    for source_name, number in (("MONITOR", 0x0E), ("E8", 0x0E), ("OUTDOOR_E8", 0x1B)):
        assert f"add_watch(toshiba_ab::ReadSource::{source_name}, 0x{number:02X})" in source, source_name

    for index, bad in enumerate((
            {"switch": "W"},                                   # no list
            {"e8": [1]},                                       # no switch
            {"switch": "W", "monitor": [0xFF]},                # a command
            {"switch": "W", "e8": [1, 1]},                     # twice in one list
            {"switch": "W", "e8": [1], "interval": "1s"},
    ), 10):
        refused(temp, index, {"frame_format": "hm", "watch": bad})
    for index, frame_format in enumerate(("a0", "tu2c", "estia"), 30):
        refused(temp, index, {"frame_format": frame_format, "watch": {"switch": "W", "e8": [1]}})

    # 0xFF is a command as a monitor code only: E8 number 0xFF is read like any other.
    e8_ff = {"e8": [0xFF], "outdoor_e8": [1, 0xFF]}
    source, _ = generate(temp, 39, {"frame_format": "hm", "watch": {"switch": "W", **e8_ff},
                                    "snapshot": {"button": "S", **e8_ff}})
    for call in ("add_watch", "add_snapshot"):
        for name in ("E8", "OUTDOOR_E8"):
            assert f"{call}(toshiba_ab::ReadSource::{name}, 0xFF)" in source, (call, name)

    # snapshot: a button or a switch, the defaults, and the scan engine.
    source, defines = generate(temp, 40, {"frame_format": "hm", "snapshot": {"button": "Snapshot", **lists}})
    assert "#define USE_TOSHIBA_AB_SNAPSHOT" in defines and "#define USE_TOSHIBA_AB_MONITOR_SCAN" in defines
    assert "USE_TOSHIBA_AB_WATCH" not in defines and "set_snapshot_switch" not in source
    assert source.count("add_snapshot(") == 5 and "set_setting_mode_guard(true)" in source
    assert "set_snapshot_interval(3600000)" in source and "set_snapshot_quiet_time(500)" in source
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
