#!/usr/bin/env python3
"""Turn the log of a monitor scan into a CSV and a summary.

The toshiba_ab `monitor_scan:` button logs one line per monitor code (tag
tcc_link.scan), for example:

    SCAN code=0x19 result=ok raw=0x002B ms=118
    SCAN code=0x06 result=a2 ms=121
    SCAN code=0x2F result=timeout ms=5000
    SCAN code=0x70 result=a3 ms=130 retried=1
    SCAN code=0x41 result=other ms=125 frame=EF:00:80:00:5A
    SCAN done answered=41 a2=180 a3=0 timeout=35 other=0 elapsed=612s

This script reads an ESPHome log (plain, ANSI-coloured, or with a logger's
date prefix) and writes one CSV row per code of the LAST scan in the file
(from its `SCAN start` line, or the whole file if there is none). A code that
appears twice in that scan keeps its last line.

Columns: code, result, raw_hex, raw_dec, as_degF_to_C ((raw - 32) / 1.8, for
raw < 0x0200), as_div10 (raw / 10), known_name (from the code tables in
docs/frame_formats.md, if present), then ms, retried and frame. The values
are guesses at units, not decoded readings: the same raw means different
things on different codes.

usage: parse_monitor_scan.py LOGFILE [-o OUT.csv] [--docs frame_formats.md]
"""
import argparse
import csv
import re
import sys
from pathlib import Path

ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
# Anything may precede "SCAN" (timestamp, [I][tcc_link.scan:123]:, a logger's date prefix).
LINE = re.compile(r"\bSCAN (code(?==)|start\b|done\b|aborted\b|refused\b)(.*)$")
PAIR = re.compile(r'(\w+)=("[^"]*"|\S+)')
DOC_ROW = re.compile(r"^\|\s*`([0-9A-Fa-f]{2})`\s*\|\s*([^|]+?)\s*\|")
COLUMNS = ["code", "result", "raw_hex", "raw_dec", "as_degF_to_C", "as_div10", "known_name", "ms", "retried", "frame"]


def known_names(docs_path):
    names = {}
    try:
        text = Path(docs_path).read_text(encoding="utf-8")
    except OSError:
        return names
    for line in text.splitlines():
        m = DOC_ROW.match(line)
        if m:
            names.setdefault(int(m.group(1), 16), m.group(2))
    return names


def parse_log(lines):
    """Returns (rows, summary) for the last scan in `lines`."""
    scans = [[]]
    for line in lines:
        m = LINE.search(ANSI.sub("", line))
        if not m:
            continue
        kind, rest = m.groups()
        fields = {k: v.strip('"') for k, v in PAIR.findall(("code" + rest) if kind == "code" else rest)}
        if kind == "start":
            scans.append([])
        scans[-1].append((kind, fields))
    events = scans[-1]
    rows = {}
    summary = {"state": "incomplete", "scans_in_log": len(scans) - (1 if not scans[0] else 0)}
    for kind, f in events:
        if kind == "code":
            try:
                code = int(f["code"], 16)
            except (KeyError, ValueError):
                continue
            rows[code] = f
        elif kind == "done":
            summary.update(state="done", **f)
        elif kind == "aborted":
            summary.update(state="aborted", **f)
        elif kind == "refused":
            summary["refused_lines"] = summary.get("refused_lines", 0) + 1
    return rows, summary


def build_row(code, f, names):
    row = {c: "" for c in COLUMNS}
    row["code"] = f"0x{code:02X}"
    row["result"] = f.get("result", "")
    row["known_name"] = names.get(code, "")
    row["ms"] = f.get("ms", "")
    row["retried"] = f.get("retried", "")
    row["frame"] = f.get("frame", "")
    raw = f.get("raw")
    if raw is not None:
        try:
            value = int(raw, 16)
        except ValueError:
            value = None
        if value is not None:
            row["raw_hex"] = f"0x{value:04X}"
            row["raw_dec"] = str(value)
            if value < 0x0200:
                row["as_degF_to_C"] = f"{(value - 32) / 1.8:.2f}"
            row["as_div10"] = f"{value / 10:g}"
    return row


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("log", help="ESPHome log file")
    ap.add_argument("-o", "--output", help="CSV to write (default: LOG with .csv)")
    ap.add_argument("--docs", default=str(Path(__file__).resolve().parent.parent / "docs" / "frame_formats.md"),
                    help="frame_formats.md, for known_name")
    args = ap.parse_args(argv)

    try:
        lines = Path(args.log).read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError as e:
        print(f"cannot read {args.log}: {e}", file=sys.stderr)
        return 2
    names = known_names(args.docs)
    rows, summary = parse_log(lines)
    if not rows:
        print("no 'SCAN code=' lines found", file=sys.stderr)
        return 1

    out = Path(args.output) if args.output else Path(args.log).with_suffix(".csv")
    with out.open("w", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(fh, fieldnames=COLUMNS)
        w.writeheader()
        for code in sorted(rows):
            w.writerow(build_row(code, rows[code], names))

    counts = {}
    for f in rows.values():
        counts[f.get("result", "?")] = counts.get(f.get("result", "?"), 0) + 1
    lo, hi = min(rows), max(rows)
    print(f"{out}: {len(rows)} codes 0x{lo:02X}-0x{hi:02X}; " +
          ", ".join(f"{k}={counts[k]}" for k in sorted(counts)))
    answered = sorted(c for c, f in rows.items() if f.get("result") == "ok")
    print("answered: " + (" ".join(f"{c:02X}" for c in answered) or "none"))
    others = sorted(c for c, f in rows.items() if f.get("result") == "other")
    if others:
        print("other: " + " ".join(f"{c:02X}" for c in others))
    state = summary["state"]
    if state == "done":
        print(f"scan done: answered={summary.get('answered')} a2={summary.get('a2')} a3={summary.get('a3')} "
              f"timeout={summary.get('timeout')} other={summary.get('other')} elapsed={summary.get('elapsed')}")
        if int(summary.get("answered", -1)) != counts.get("ok", 0):
            print("warning: the log's answered count differs from the lines parsed (lines missing?)",
                  file=sys.stderr)
    elif state == "aborted":
        print(f"scan ABORTED: reason={summary.get('reason')} at code {summary.get('code')}")
    else:
        print(f"scan {state}: no 'SCAN done' line (log cut short?)")
    if summary.get("scans_in_log", 1) > 1:
        print(f"note: {summary['scans_in_log']} scans in this log; showing the last")
    return 0


if __name__ == "__main__":
    sys.exit(main())
