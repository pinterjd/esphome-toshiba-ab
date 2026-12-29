"""wall_mounted_louvre's options follow frame_format."""
from pathlib import Path
import subprocess
import sys
import tempfile

import yaml

root = Path(__file__).resolve().parents[1]
work = root / "work"
work.mkdir(exist_ok=True)
CLASSIC = '{"Swing", "Top", "Middle", "Bottom", "Lowest"}'
HM = '{"Swing", "Top", "Upper", "Middle", "Lower", "Bottom", "Hold"}'
cases = [(None, CLASSIC), ("auto", CLASSIC), ("normal", CLASSIC), ("tcc-link", CLASSIC), ("hm", HM),
         ("tu2c", None), ("a0", None), ("estia", None)]
with tempfile.TemporaryDirectory(prefix="louvre-config-", dir=work) as temp:
    build = Path(temp) / "build"
    for index, (fmt, options) in enumerate(cases):
        climate = {"platform": "toshiba_ab", "name": "AC", "wall_mounted_louvre": {"name": "Louvre"}}
        if fmt is not None:
            climate["frame_format"] = fmt
        config = {
            "esphome": {"name": "louvre-config-test", "build_path": str(build)},
            "host": {}, "logger": {"baud_rate": 0},
            "external_components": [{"source": {"type": "local", "path": str(root / "components")}}],
            "uart": {"port": "/dev/null", "baud_rate": 2400, "parity": "NONE" if fmt == "tu2c" else "EVEN"},
            "climate": [climate],
        }
        path = Path(temp) / f"case-{index}.yaml"
        path.write_text(yaml.safe_dump(config))
        proc = subprocess.run([sys.executable, "-m", "esphome", "compile", "--only-generate", str(path)],
                              capture_output=True, text=True)
        output = proc.stdout + proc.stderr
        if options is None:
            assert proc.returncode != 0 and "wall_mounted_louvre requires" in output, (fmt, output[-2000:])
            continue
        assert proc.returncode == 0, (fmt, output[-2000:])
        source = (build / "src/main.cpp").read_text()
        assert options in source, fmt
        assert ("set_wall_mounted_louvre_hm(true)" in source) == (fmt == "hm"), fmt
print("Louvre config checks passed")
