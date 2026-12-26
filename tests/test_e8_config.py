"""The sensors: options of E8 reads: what is accepted, what is refused and why, and the generated code."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import yaml

root = Path(__file__).resolve().parents[1]
work = root / "work"
work.mkdir(exist_ok=True)


def item(address=0x94, **extra):
    return {"address": address, "sensor": {"name": "S"}, **extra}


E8, OUTDOOR = {"source": "e8"}, {"source": "outdoor_e8"}
# (frame_format, entry, message); no message: accepted.
cases = [(fmt, item(**source), None) for fmt in ("auto", "normal", "n", "tcc-link", "hm") for source in (E8, OUTDOOR)]
cases += [(fmt, item(**source), "requires a Normal or HM bus") for fmt in ("tu2c", "a0", "estia")
          for source in (E8, OUTDOOR)]
cases += [(fmt, item(), None) for fmt in ("tu2c", "a0", "estia")]
cases += [("hm", item(first_byte=0), "first_byte needs source"), ("hm", item(byte_count=1), "byte_count needs source"),
          ("hm", item(source="monitor", byte_count=1), "byte_count needs source"),
          ("hm", item(source="dn"), "Unknown value 'dn'"), ("hm", item(0xFF, source="monitor"), "0xFF can't be polled")]
for source in (E8, OUTDOOR):
    cases += [
        ("hm", item(first_byte=5, byte_count=1, **source), None),
        ("hm", item(first_byte=2, byte_count=4, **source), None),
        ("hm", item(first_byte=5, byte_count=2, **source), "must not exceed 6"),
        ("hm", item(first_byte=3, byte_count=4, **source), "must not exceed 6"),
        ("hm", item(first_byte=6, **source), "at most 5"),
        ("hm", item(byte_count=0, **source), "at least 1"),
        ("hm", item(byte_count=5, **source), "at most 4"),
        ("hm", item(0xFF, **source), "address 0xFF can't be read"),
        ("normal", item(0xFF, **source), "address 0xFF can't be read"),
        ("hm", item(0xFE, **source), None),
        ("hm", item(scale="temperature", **source), None),
        ("hm", item(scale="temperature", byte_count=1, first_byte=5, **source), None),
        ("hm", item(scale="temperature", byte_count=2, **source), "byte_count must be 1"),
    ]


def config(name, fmt, items, build=None):
    esphome = {"name": name} if build is None else {"name": name, "build_path": str(build)}
    return {
        "esphome": esphome, "host": {}, "logger": {"baud_rate": 0},
        "external_components": [{"source": {"type": "local", "path": str(root / "components")}}],
        "uart": {"port": "/dev/null", "baud_rate": 2400, "parity": "EVEN"},
        "climate": [{"platform": "toshiba_ab", "name": "AC", "frame_format": fmt, "sensors": items}],
    }


with tempfile.TemporaryDirectory(prefix="e8-config-", dir=work) as temp:
    temp = Path(temp)

    def check(case):
        index, (fmt, entry, message) = case
        path = temp / f"case-{index}.yaml"
        path.write_text(yaml.safe_dump(config(f"e8-config-{index}", fmt, [entry])))
        proc = subprocess.run([sys.executable, "-m", "esphome", "config", str(path)], capture_output=True, text=True)
        output = " ".join((proc.stdout + proc.stderr).split())
        assert (proc.returncode == 0) == (message is None), (fmt, entry, output[-1500:])
        assert message is None or message in output, (fmt, entry, message, output[-1500:])

    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(check, enumerate(cases)))

    # The generated calls; a monitor entry's is the one it always was.
    items = [item(0x68), item(0x94, **E8), item(0x3A, scale="div10", byte_count=2, **OUTDOOR),
             item(0x10, scale="temperature", first_byte=3, **E8)]
    for i, entry in enumerate(items):
        entry["sensor"] = {"name": f"S{i}"}
    path = temp / "generate.yaml"
    path.write_text(yaml.safe_dump(config("e8-generate", "hm", items, temp / "build")))
    subprocess.run([sys.executable, "-m", "esphome", "compile", "--only-generate", str(path)], check=True)
    source = (temp / "build/src/main.cpp").read_text()
    calls = re.findall(r"add_polled_sensor\((\d+), [\d.e+-]+f?, uint32_t\(\d+\), \w+, (.*)\);", source)
    assert calls == [("104", "0"), ("148", "0, toshiba_ab::ReadSource::E8, 0, 0"),
                     ("58", "3, toshiba_ab::ReadSource::OUTDOOR_E8, 0, 2"),
                     ("16", "2, toshiba_ab::ReadSource::E8, 3, 1")], calls
print("E8 config checks passed")
