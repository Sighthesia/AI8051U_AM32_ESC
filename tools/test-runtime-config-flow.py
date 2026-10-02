#!/usr/bin/env python3
"""Static checks for runtime node configuration integration."""

from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]


def main():
    main_text = (ROOT / "app/Src/main.c").read_text()
    serial_text = (ROOT / "app/Src/esc_serial.c").read_text()
    debug_text = (ROOT / "app/Mcu/8051u/Src/debug_uart.c").read_text()

    assert main_text.index("runtimeConfigLoad();") < main_text.index("loadEEpromSettings();")
    assert "runtimeConfigNodeAddress()" in serial_text
    assert "runtimeConfigSave()" in debug_text
    assert "runtimeConfigLoad()" in debug_text
    assert "runtimeConfigRestoreDefaults()" in debug_text
    assert "set node" in debug_text
    assert "OK saved" in debug_text
    assert "commands: status,set node,save,load,defaults" in debug_text
    print("runtime-config flow checks: PASS")


if __name__ == "__main__":
    try:
        main()
    except (AssertionError, ValueError) as exc:
        print("runtime-config flow checks: FAIL: %s" % exc, file=sys.stderr)
        raise SystemExit(1)
