"""Real ESPHome configurations for watch:."""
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
            {"switch": "W", "e8": [0xFF]},
            {"switch": "W", "outdoor_e8": [1, 0xFF]},
            {"switch": "W", "e8": [1, 1]},                     # twice in one list
            {"switch": "W", "e8": [1], "interval": "1s"},
    ), 10):
        refused(temp, index, {"frame_format": "hm", "watch": bad})
    for index, frame_format in enumerate(("a0", "tu2c", "estia"), 30):
        refused(temp, index, {"frame_format": frame_format, "watch": {"switch": "W", "e8": [1]}})

print("Read list config checks passed")
