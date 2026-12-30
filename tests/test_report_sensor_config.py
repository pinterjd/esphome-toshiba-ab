"""report_sensor_temp: max_age_from needs max_age, and a long interval on HM warns."""
from pathlib import Path
import subprocess
import sys
import tempfile

import yaml

root = Path(__file__).resolve().parents[1]
work = root / "work"
work.mkdir(exist_ok=True)
WARNING = "is over 120 s"
NEEDS_MAX_AGE = "max_age_from requires max_age"
# (frame_format, report_sensor_temp options, accepted, warns)
cases = [
    ("hm", {"enforce_use": True}, True, True),  # the default 5 min
    ("hm", {"enforce_use": True, "interval": "121s"}, True, True),
    ("hm", {"enabled": True, "interval": "5min"}, True, True),
    ("hm", {"enforce_use": True, "interval": "120s"}, True, False),
    ("hm", {"enforce_use": False, "interval": "5min"}, True, False),
    ("normal", {"enforce_use": True, "interval": "5min"}, True, False),
    ("hm", {"interval": "60s", "max_age": "15min"}, True, False),
    ("hm", {"interval": "60s", "max_age": "15min", "max_age_from": "beat"}, True, False),
    ("hm", {"interval": "60s", "max_age_from": "beat"}, False, False),
]
with tempfile.TemporaryDirectory(prefix="report-config-", dir=work) as temp:
    for index, (fmt, options, accepted, warns) in enumerate(cases):
        climate = {"platform": "toshiba_ab", "name": "AC", "frame_format": fmt,
                   "report_sensor_temp": {"sensor": "room", **options}}
        config = {
            "esphome": {"name": "report-config-test"}, "host": {}, "logger": {"baud_rate": 0},
            "external_components": [{"source": {"type": "local", "path": str(root / "components")}}],
            "uart": {"port": "/dev/null", "baud_rate": 2400, "parity": "EVEN"},
            "sensor": [{"platform": "template", "id": name, "name": name} for name in ("room", "beat")],
            "climate": [climate],
        }
        path = Path(temp) / f"case-{index}.yaml"
        path.write_text(yaml.safe_dump(config))
        proc = subprocess.run([sys.executable, "-m", "esphome", "config", str(path)], capture_output=True, text=True)
        output = proc.stdout + proc.stderr
        assert (proc.returncode == 0) == accepted, (fmt, options, output[-2000:])
        assert accepted or NEEDS_MAX_AGE in output, (fmt, options, output[-2000:])
        assert (WARNING in output) == warns, (fmt, options, output[-2000:])
print("report_sensor_temp config checks passed")
