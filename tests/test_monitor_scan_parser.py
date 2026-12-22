"""tools/parse_monitor_scan.py on a synthetic log, and on the log the host scan test produced.

usage: test_monitor_scan_parser.py [--log SCAN_LOG]   (--log: also parse the C++ test's captured log)
"""
import argparse
import csv
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
script = root / "tools" / "parse_monitor_scan.py"

SYNTHETIC = """\
[10:00:00][I][tcc_link.climate:42]: unrelated
[10:01:00][I][tcc_link.scan:10]: SCAN start first=0x00 last=0xFF reply_timeout=5000ms spacing=2000ms
[10:01:02][I][tcc_link.scan:11]: SCAN code=0x00 result=a2 ms=99
[10:01:05][I][tcc_link.scan:11]: SCAN aborted reason="stopped" code=0x01 answered=0 a2=1 a3=0 timeout=0 other=0 elapsed=5s
[11:00:00][I][tcc_link.scan:10]: SCAN start first=0x00 last=0xFF reply_timeout=5000ms spacing=2000ms
[11:00:02][I][tcc_link.scan:11]: SCAN code=0x00 result=a2 ms=121
2026-12-20T11:00:04Z [I][tcc_link.scan:11]: SCAN code=0x02 result=ok raw=0x0048 ms=118
Dec 20 11:00:06 loghost esphome: \x1b[0;32m[I][tcc_link.scan:11]: SCAN code=0x19 result=ok raw=0x002B ms=118\x1b[0m
[11:00:08][I][tcc_link.scan:11]: SCAN code=0x2F result=timeout ms=5000
[11:00:20][I][tcc_link.scan:11]: SCAN code=0x70 result=a3 ms=130 retried=1
[11:00:22][I][tcc_link.scan:11]: SCAN code=0x41 result=other ms=125 frame=EF:00:80:00:5A:00:01
[11:00:24][I][tcc_link.scan:11]: SCAN code=0x10 result=ok raw=0x048E ms=120 retried=1
[11:00:26][W][tcc_link.scan:12]: SCAN refused: a scan is already running
[11:00:30][I][tcc_link.scan:13]: SCAN done answered=3 a2=1 a3=1 timeout=1 other=1 elapsed=29s
"""


def run(log_text, *extra):
    with tempfile.TemporaryDirectory(prefix="scan-parser-") as temp:
        log = Path(temp) / "scan.log"
        log.write_text(log_text, encoding="utf-8")
        out = Path(temp) / "scan.csv"
        proc = subprocess.run([sys.executable, "-I", str(script), str(log), "-o", str(out), *extra],
                              capture_output=True, text=True)
        rows = list(csv.DictReader(out.open(encoding="utf-8"))) if out.exists() else []
        return proc, rows


proc, rows = run(SYNTHETIC)
assert proc.returncode == 0, proc.stderr
assert [r["code"] for r in rows] == ["0x00", "0x02", "0x10", "0x19", "0x2F", "0x41", "0x70"], rows  # last scan only
by = {r["code"]: r for r in rows}
assert list(rows[0].keys())[:7] == ["code", "result", "raw_hex", "raw_dec", "as_degF_to_C", "as_div10", "known_name"]
assert by["0x00"]["result"] == "a2" and by["0x00"]["ms"] == "121" and by["0x00"]["raw_hex"] == ""
assert by["0x02"]["raw_hex"] == "0x0048" and by["0x02"]["raw_dec"] == "72"
assert by["0x02"]["as_degF_to_C"] == "22.22" and by["0x02"]["as_div10"] == "7.2"
assert by["0x02"]["known_name"] == "Indoor suction air TA"
assert by["0x19"]["raw_dec"] == "43" and by["0x19"]["known_name"] == "Outdoor air TO"
assert by["0x10"]["raw_dec"] == "1166" and by["0x10"]["as_degF_to_C"] == ""  # raw >= 0x0200
assert by["0x10"]["as_div10"] == "116.6" and by["0x10"]["retried"] == "1"
assert by["0x2F"]["result"] == "timeout" and by["0x2F"]["ms"] == "5000" and by["0x2F"]["known_name"] == ""
assert by["0x70"]["result"] == "a3" and by["0x70"]["retried"] == "1"
assert by["0x41"]["result"] == "other" and by["0x41"]["frame"] == "EF:00:80:00:5A:00:01"
assert "scan done: answered=3" in proc.stdout and "2 scans in this log" in proc.stdout
assert "answered: 02 10 19" in proc.stdout and "other: 41" in proc.stdout
assert proc.stderr == ""

# An aborted scan, and a log with no scan lines.
proc, rows = run("\n".join(SYNTHETIC.splitlines()[1:4]) + "\n")
assert proc.returncode == 0 and len(rows) == 1 and "ABORTED" in proc.stdout and "stopped" in proc.stdout
proc, rows = run("[10:00:00][I][x]: nothing here\n")
assert proc.returncode == 1 and not rows

# The log the host scan test captured, when given.
ap = argparse.ArgumentParser()
ap.add_argument("--log")
args = ap.parse_args()
if args.log:
    proc, rows = run(Path(args.log).read_text(encoding="utf-8"))
    assert proc.returncode == 0, proc.stderr
    by = {r["code"]: r for r in rows}
    assert len(rows) == 14 and by["0x02"]["raw_dec"] == "72" and by["0x07"]["result"] == "a3"
    assert by["0x0C"]["result"] == "other" and by["0x0C"]["frame"] == "EF:00:80:00:5A:00:01"
    assert "scan done: answered=6 a2=6 a3=1 timeout=0 other=1" in proc.stdout, proc.stdout
    assert proc.stderr == ""
print("Monitor scan parser checks passed")
