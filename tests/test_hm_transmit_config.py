"""hm_transmit_framing: hm is accepted with frame_format: hm, or auto (where it waits for HM)."""
from pathlib import Path
import subprocess
import sys
import tempfile

import yaml

root = Path(__file__).resolve().parents[1]
work = root / "work"
work.mkdir(exist_ok=True)
MESSAGE = "hm_transmit_framing: hm requires frame_format: hm"
# (frame_format, hm_transmit_framing, accepted); None leaves the option out.
cases = [(fmt, "hm", fmt in (None, "auto", "hm")) for fmt in (None, "auto", "normal", "n", "tcc-link", "tu2c", "a0", "estia", "hm")]
cases += [(fmt, "classic", True) for fmt in ("auto", "normal", "hm")]
with tempfile.TemporaryDirectory(prefix="hm-config-", dir=work) as temp:
    for index, (fmt, framing, accepted) in enumerate(cases):
        climate = {"platform": "toshiba_ab", "name": "AC", "hm_transmit_framing": framing}
        if fmt is not None:
            climate["frame_format"] = fmt
        config = {
            "esphome": {"name": "hm-config-test"}, "host": {}, "logger": {"baud_rate": 0},
            "external_components": [{"source": {"type": "local", "path": str(root / "components")}}],
            "uart": {"port": "/dev/null", "baud_rate": 2400, "parity": "EVEN"},
            "climate": [climate],
        }
        path = Path(temp) / f"case-{index}.yaml"
        path.write_text(yaml.safe_dump(config))
        proc = subprocess.run([sys.executable, "-m", "esphome", "config", str(path)], capture_output=True, text=True)
        output = proc.stdout + proc.stderr
        assert (proc.returncode == 0) == accepted, (fmt, framing, output[-2000:])
        assert accepted or MESSAGE in output, (fmt, framing, output[-2000:])
print("HM transmit framing config checks passed")
