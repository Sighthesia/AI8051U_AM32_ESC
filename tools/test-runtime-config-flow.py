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
    # 2026-10-04：'? ' 帮助文本改成应答式（前面多了 ping,report，且开头
    # 多了一行 REPLY-ONLY 声明），所以不能再钉死整行前缀。改为**逐个命令**
    # 断言 —— 意图不变（帮助里必须列出这些命令），但不再被措辞绑死。
    help_text = debug_text[debug_text.index("commands:"):]
    help_text = help_text[:help_text.index("\\r\\n")]
    for command in ("ping", "report", "status", "set node", "save", "load",
                    "defaults", "test"):
        assert command in help_text, "help text is missing %r" % command
    print("runtime-config flow checks: PASS")


if __name__ == "__main__":
    try:
        main()
    except (AssertionError, ValueError) as exc:
        print("runtime-config flow checks: FAIL: %s" % exc, file=sys.stderr)
        raise SystemExit(1)
