"""Generate real ESPHome configurations to verify the HM monitor options."""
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
        "esphome": {"name": "monitor-config-test", "build_path": str(build)},
        "host": {}, "logger": {"baud_rate": 0},
        "external_components": [{"source": {"type": "local", "path": str(root / "components")}}],
        "uart": {"port": "/dev/null", "baud_rate": 2400, "parity": "EVEN"},
        "climate": [{"platform": "toshiba_ab", "name": "AC", **climate}],
    }
    path = temp / f"case-{index}.yaml"
    path.write_text(yaml.safe_dump(config))
    subprocess.run([sys.executable, "-m", "esphome", "compile", "--only-generate", str(path)], check=True)
    return (build / "src/main.cpp").read_text()


with tempfile.TemporaryDirectory(prefix="monitor-config-", dir=work) as temp:
    temp = Path(temp)
    # monitor_temperature_unit defaults to fahrenheit (no setter call).
    source = generate(temp, 0, {"frame_format": "hm"})
    assert "set_monitor_temperature_celsius" not in source
    source = generate(temp, 1, {"frame_format": "hm", "monitor_temperature_unit": "celsius"})
    assert "set_monitor_temperature_celsius(true)" in source
print("Monitor configuration checks passed")
