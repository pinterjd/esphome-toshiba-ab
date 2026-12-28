#!/usr/bin/env bash
# Run the regression checks.
#
#   tests/run_all.sh          quick: one ESPHome version, objects kept in work/
#   tests/run_all.sh --full   everything from scratch with each version CI uses
#
# ESP8266 builds are not run; CI covers them.
# --esphome VERSION picks the one version to run, in either mode.
# ESPHOME_PYTHON names a Python that has that version installed.
set -euo pipefail
cd "$(dirname "$0")/.."

# The same versions as the matrix in .github/workflows/estia.yml. Quick mode uses the first.
versions=(2026.9.1 2026.12.2)
full=0
only=
while [ $# -gt 0 ]; do
  case $1 in
    --full) full=1 ;;
    --esphome) only=${2:?--esphome needs a version}; shift ;;
    *) echo "usage: $0 [--full] [--esphome VERSION]" >&2; exit 2 ;;
  esac
  shift
done
if [ -n "$only" ]; then
  versions=("$only")
elif [ $full -eq 0 ]; then
  versions=("${versions[0]}")
fi

find_python() {
  local python
  for python in ${ESPHOME_PYTHON:-} work/venv*/bin/python work/tools/venv*/bin/python python3; do
    command -v "$python" >/dev/null || continue
    if [ "$("$python" -c 'import esphome.const as c; print(c.__version__)' 2>/dev/null)" = "$1" ]; then
      echo "$python"
      return
    fi
  done
  echo "No Python with ESPHome $1. Install it with:" >&2
  echo "  python3 -m venv work/venv-$1 && work/venv-$1/bin/pip install esphome==$1" >&2
  return 1
}

# Find every interpreter first, so a missing one fails before any test runs.
pythons=()
for version in "${versions[@]}"; do
  python=$(find_python "$version")
  pythons+=("$python")
done

# True when the config tests can't give a different result than at HEAD.
config_inputs_unchanged() {
  local changed
  changed=$(git status --porcelain --untracked-files=all -- \
    'components/*.py' 'tests/*.yaml' 'tests/test_*_config.py') || return 1
  [ -z "$changed" ]
}

# Steps run in parallel, each logging to its own file.
names=()
pids=()
start() {
  local name=$1
  shift
  (
    begin=$SECONDS
    status=0
    "$@" >"$logs/$name.log" 2>&1 || status=$?
    echo $((SECONDS - begin)) >"$logs/$name.time"
    exit $status
  ) &
  names+=("$name")
  pids+=($!)
}

# Waits for every started step, so that one run reports every failure.
finish() {
  local i failed=0
  for i in "${!pids[@]}"; do
    if wait "${pids[$i]}"; then
      echo "  ok    ${names[$i]} ($(cat "$logs/${names[$i]}.time") s)"
      grep -h ': compiled ' "$logs/${names[$i]}.log" | sed 's/^/          /' || true
      # CI's log keeps everything the tests print.
      if [ -n "${CI:-}" ]; then sed 's/^/        /' "$logs/${names[$i]}.log"; fi
    else
      echo "  FAIL  ${names[$i]}: $logs/${names[$i]}.log ends with:"
      if [ -n "${CI:-}" ]; then cat "$logs/${names[$i]}.log"; else tail -n 30 "$logs/${names[$i]}.log"; fi | sed 's/^/        /'
      failed=1
    fi
  done
  names=()
  pids=()
  return $failed
}

# compile_and_run NAME SOURCE FLAGS...
compile_and_run() {
  local name=$1 source=$2
  shift 2
  local extra=()
  if [ $full -eq 0 ]; then extra=(--build-dir "work/obj/$name"); fi
  "$python" tests/build.py --src "$src" "${extra[@]}" -o "$bin/$name" "$source" -- "$@" || return
  "$bin/$name"
}

telemetry() {
  local extra=()
  if [ $full -eq 0 ]; then extra=(--build-dir work/obj/telemetry); fi
  "$python" tests/run_estia_telemetry.py "${extra[@]}" "$src"
}

total=$SECONDS
src=work/estia-host/src
for i in "${!versions[@]}"; do
  version=${versions[$i]}
  python=${pythons[$i]}
  logs=work/run_all/$version
  bin=$logs/bin
  rm -rf "$logs"
  mkdir -p "$bin"
  if [ $full -eq 1 ]; then rm -rf work/estia-host; fi
  echo "ESPHome $version"

  # Everything below compiles against the generated source.
  start generate "$python" -m esphome compile --only-generate tests/estia_host.yaml
  finish

  start telemetry telemetry
  log_level=-DESPHOME_LOG_LEVEL
  for test in reader_hm reader_resync raw_log; do
    # The raw-log hooks exist only in VERBOSE builds.
    level=0
    if [ $test = raw_log ]; then level=6; fi
    start $test compile_and_run $test tests/test_$test.cpp \
      -std=c++20 -O0 -DUSE_HOST $log_level=$level -I. -I$src
  done
  start climate_compat compile_and_run climate_compat tests/test_climate_compat.cpp \
    -std=c++17 -O0 -Wall -Wextra -Werror -I.
  start monitor_scan_parser "$python" tests/test_monitor_scan_parser.py

  if [ $full -eq 0 ] && config_inputs_unchanged; then
    echo "  SKIPPED the config tests: components/*.py, tests/*.yaml and the config tests match HEAD"
  else
    for test in tests/test_*_config.py; do
      name=${test#tests/test_}
      start "${name%.py}" "$python" "$test"
    done
  fi
  finish
done
echo "All passed in $((SECONDS - total)) s"
