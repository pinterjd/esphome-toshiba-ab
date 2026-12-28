# Testing

- While working, run only the relevant test (see [tests/README.md](tests/README.md)).
- Run `tests/run_all.sh` (quick mode) once before each commit.
- CI covers the second ESPHome version and the ESP8266 builds. Don't run them locally unless I ask, or the change is specific to one of them.
- After pushing, report and stop. Don't wait for CI unless I ask.
- CI must pass before merging to `memory-scan` or flashing.
- For docs-only changes, run no tests.
