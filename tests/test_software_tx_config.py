"""Exercise the real UART final-validation/codegen selection on ESP8266."""
from pathlib import Path
import subprocess
import sys
import tempfile

import yaml

# Generates the code, then writes the names of the libraries it asked for. Read
# from ESPHome itself: not every version writes platformio.ini when only generating.
GENERATE = """
import sys
from pathlib import Path
from esphome.__main__ import run_esphome
from esphome.core import CORE
code = run_esphome(["esphome", "compile", "--only-generate", sys.argv[1]])
Path(sys.argv[2]).write_text("\\n".join(CORE.platformio_libraries))
sys.exit(code)
"""

root = Path(__file__).resolve().parents[1]
work = root / "work"
work.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(prefix="software-tx-config-", dir=work) as temp:
    temp = Path(temp)
    for index, (tx, rx, parity, framing, explicit_rx, expected) in enumerate([
        (12, 13, "EVEN", "normal", None, True),
        (12, 13, "NONE", "tu2c", None, True),
        (12, 13, "ODD", "a0", None, True),
        (15, 13, "EVEN", "normal", None, False),
        (4, 5, "EVEN", "normal", None, False),
        (14, None, "EVEN", "estia", 3, True),
        (10, 13, "EVEN", "normal", None, False),
    ]):
        build = temp / f"build-{index}"
        config = {
            "esphome": {"name": "software-tx-test", "build_path": str(build)},
            "esp8266": {"board": "esp12e"}, "logger": {"baud_rate": 0},
            "external_components": [{"source": {"type": "local", "path": str(root / "components")}}],
            "uart": {"tx_pin": {"number": tx, "inverted": index == 2},
                     "baud_rate": 2400, "parity": parity},
            "climate": [{"platform": "toshiba_ab", "name": "UART test", "frame_format": framing}],
        }
        if rx is not None:
            config["uart"]["rx_pin"] = rx
        if explicit_rx is not None:
            config["climate"][0]["hardware_uart_rx_pin"] = explicit_rx
        path = temp / f"case-{index}.yaml"
        path.write_text(yaml.safe_dump(config))
        libraries = temp / f"libraries-{index}.txt"
        subprocess.run([sys.executable, "-c", GENERATE, str(path), str(libraries)], check=True)
        source = (build / "src/main.cpp").read_text()
        defines = (build / "src/esphome/core/defines.h").read_text()
        assert ("set_interruptible_tx_pin(" in source) == expected
        assert ("USE_TOSHIBA_AB_INTERRUPTIBLE_TX" in defines) == expected
        assert ("EspSoftwareSerial" in libraries.read_text().splitlines()) == expected
        if expected:
            assert f"set_interruptible_tx_config(EspSoftwareSerial::SWSERIAL_8{parity[0]}1)" in source
            assert "set_hardware_uart_rx_pin(" in source
        if index == 2:
            assert "set_inverted(true)" in source
    # The receive-error sensors need the hardware UART0 receive path.
    for name, tx, rx, valid in [("hw", 12, 13, True), ("parent", 15, 13, False), ("soft", 4, 5, False)]:
        path = temp / f"rx-errors-{name}.yaml"
        path.write_text(yaml.safe_dump({
            "esphome": {"name": "rx-error-test", "build_path": str(temp / f"build-{name}")},
            "esp8266": {"board": "esp12e"}, "logger": {"baud_rate": 0},
            "external_components": [{"source": {"type": "local", "path": str(root / "components")}}],
            "uart": {"tx_pin": tx, "rx_pin": rx, "baud_rate": 2400, "parity": "EVEN"},
            "climate": [{"platform": "toshiba_ab", "name": "UART test",
                         "rx_error_events": {"name": "RX Error Events"},
                         "rx_error_events_during_tx": {"name": "RX Error Events During TX"}}],
        }))
        result = subprocess.run([sys.executable, "-m", "esphome", "config", str(path)],
                                capture_output=True, text=True)
        assert (result.returncode == 0) == valid, result.stdout + result.stderr
        assert valid or "needs ESP8266 hardware UART0 receive" in result.stdout + result.stderr
print("Software TX configuration checks passed")
