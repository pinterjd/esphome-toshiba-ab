"""Compile and link a C++ test, optionally keeping the objects for the next run.

usage: build.py [--src GENERATED_SRC] [--build-dir DIR] -o BINARY SOURCE... -- FLAG...

Without a build directory everything is compiled from scratch. With one, an
object is reused only while its key and every file it was compiled from (g++
-MMD) are unchanged. Files are compared by content only: the clock can step
backwards, so file times say nothing. The key covers the flags, the compiler and the generated
source, which includes ESPHome's version, so a change to any of those rebuilds
everything.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import argparse
import hashlib
import json
import os
import subprocess
import sys
import tempfile

repo = Path(__file__).resolve().parents[1]


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def generated_digest(src):
    """The generated tree without the copies of this repository's components.

    ESPHome copies components/ into the tree, so an edit there changes the tree
    too. Those files are tracked object by object instead. build_info_data holds
    the generation time and is tracked the same way.
    """
    copies = {src / "esphome/components" / p.name for p in (repo / "components").iterdir()}
    state = hashlib.sha256()
    for path in sorted(src.rglob("*")):
        if path.is_file() and not copies.intersection(path.parents) and not path.name.startswith("build_info_data"):
            state.update(f"{path.relative_to(src)}\0{digest(path)}\0".encode())
    return state.hexdigest()


def dependencies(dep_file):
    """The prerequisites in the make rule written by -MMD."""
    text = dep_file.read_text().replace("\\\n", " ").split(": ", 1)[1]
    return [p.replace("\0", " ") for p in text.replace("\\ ", "\0").split()]


def snapshot(roots):
    """Every file's content before anything is compiled.

    An object is recorded with these, so a file saved during the build no longer
    matches its record and is compiled again next time.
    """
    return {p: digest(p) for root in roots for p in Path(root).resolve().rglob("*") if p.is_file()}


def compile_object(source, flags, key, directory, before):
    name = f"{source.stem}-{hashlib.sha256(str(source).encode()).hexdigest()[:12]}"
    obj, dep_file, record = (directory / f"{name}{suffix}" for suffix in (".o", ".d", ".json"))
    try:
        saved = json.loads(record.read_text())
        if saved["key"] == key and obj.exists() and all(digest(p) == h for p, h in saved["deps"].items()):
            return obj, False
    except (OSError, ValueError, KeyError):
        pass
    record.unlink(missing_ok=True)
    subprocess.run(["g++", *flags, "-MMD", "-MF", str(dep_file), "-c", str(source), "-o", str(obj)], check=True)
    deps = dependencies(dep_file)
    hashes = {p: before.get(Path(p).resolve()) for p in deps}
    # A dependency outside the snapshot leaves the object unrecorded, to be rebuilt.
    if None not in hashes.values():
        record.write_text(json.dumps({"key": key, "deps": hashes}))
    return obj, True


def build(binary, sources, flags, link_flags=(), src=None, build_dir=None):
    with tempfile.TemporaryDirectory(prefix="estia-build-") as temp:
        directory = Path(build_dir or temp)
        directory.mkdir(parents=True, exist_ok=True)
        key = hashlib.sha256(json.dumps([
            list(flags), subprocess.run(["g++", "--version"], check=True, capture_output=True, text=True).stdout,
            generated_digest(Path(src).resolve()) if src else None,
        ]).encode()).hexdigest()
        before = snapshot([repo / "components", repo / "tests", *([src] if src else [])])
        with ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
            results = list(pool.map(lambda s: compile_object(Path(s), flags, key, directory, before), sources))
        print(f"{Path(binary).name}: compiled {sum(built for _, built in results)} of {len(results)} objects", flush=True)
        subprocess.run(["g++", *link_flags, *(str(obj) for obj, _ in results), "-o", str(binary)], check=True)


if __name__ == "__main__":
    split = sys.argv.index("--")
    parser = argparse.ArgumentParser()
    parser.add_argument("--src")
    parser.add_argument("--build-dir")
    parser.add_argument("-o", dest="binary", required=True)
    parser.add_argument("sources", nargs="+")
    args = parser.parse_args(sys.argv[1:split])
    try:
        build(args.binary, args.sources, sys.argv[split + 1:], src=args.src, build_dir=args.build_dir)
    except subprocess.CalledProcessError as error:
        sys.exit(error.returncode)
