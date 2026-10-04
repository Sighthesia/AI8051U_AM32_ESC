#!/usr/bin/env python3
"""Static checks for the persistent runtime-node configuration contract."""

from pathlib import Path
import sys
import re


ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "app" / "Inc" / "runtime_config.h"
SOURCE = ROOT / "app" / "Src" / "runtime_config.c"
EEPROM = ROOT / "app" / "Mcu" / "8051u" / "Src" / "eeprom.c"
CONSOLE_UART_C = ROOT / "app" / "Mcu" / "8051u" / "Src" / "debug_uart.c"
MAIN_C = ROOT / "app" / "Src" / "main.c"


def require(text, needle, label):
    if needle not in text:
        raise AssertionError("missing %s: %s" % (label, needle))


def require_define(text, name, value):
    pattern = r"#define\s+%s\s+%s\b" % (re.escape(name), re.escape(value))
    if not re.search(pattern, text):
        raise AssertionError("missing define %s=%s" % (name, value))


def main():
    if not HEADER.exists() or not SOURCE.exists():
        raise AssertionError("runtime_config module is not present")

    header = HEADER.read_text()
    source = SOURCE.read_text()
    eeprom = EEPROM.read_text()

    require_define(header, "RUNTIME_CONFIG_MAGIC0", "0x52U")
    require_define(header, "RUNTIME_CONFIG_MAGIC1", "0x43U")
    require_define(header, "RUNTIME_CONFIG_VERSION", "1U")
    require(header, "RUNTIME_CONFIG_FLASH_ADDRESS", "flash address")
    require(header, "0xFFF800UL", "flash address value")
    require_define(header, "RUNTIME_CONFIG_NODE_MIN", "1U")
    require_define(header, "RUNTIME_CONFIG_NODE_MAX", "2U")
    for name in ("runtimeConfigLoad", "runtimeConfigSave", "runtimeConfigRestoreDefaults",
                 "runtimeConfigIsValid", "runtimeConfigNodeAddress",
                 "runtimeConfigSetNodeAddress", "runtimeConfigConsoleNode",
                 "runtimeConfigSetConsoleNode"):
        require(header, name, "public interface %s" % name)
    require(header, "RUNTIME_CONFIG_CONSOLE_BROADCAST",
            "console-node broadcast constant")

    require(source, "Crc16", "CRC16 implementation")
    require(source, "0xA001U", "CRC16 polynomial")
    require(source, "runtimeConfigLoad", "load implementation")
    require(source, "runtimeConfigSave", "save implementation")
    require(source, "IAP_ERASE", "page erase")
    require(source, "IAP_WRITE", "page write")
    require(source, "0xFFU", "erased-page fill")
    require(source, "memcmp", "write verification")
    require(header, "bytes[RUNTIME_CONFIG_RECORD_LEN]", "byte-stable record")
    require(eeprom, "default_settings[192]", "default settings length")

    # The console sole-talker node lives in the previously reserved byte 5.
    # It must stay byte 5: the CRC covers bytes 0..7, so reusing byte 5 keeps
    # RECORD_LEN and VERSION unchanged and old Flash records readable.
    require(header, "5 console node",
            "console node documented at record byte 5")
    require(source, "record.bytes[5] = runtime_config_console",
            "console node persisted to record byte 5")
    require(source, "runtimeConfigNormalizeConsole",
            "0xFF / out-of-range console byte normalised to broadcast")
    # The CRC must keep covering byte 5 (length 8), otherwise a corrupted
    # console byte would pass validation silently.
    require(source, "runtimeConfigCrc16((const uint8_t *)&record, 8U)",
            "CRC still covers bytes 0..7 including the console byte")

    # The console sole-talker latch is only real if the telemetry path actually
    # consults it. A substring check on esc_serial.c is worthless here: it used
    # to pass against a *comment* documenting the removal of the filter, which
    # is exactly the kind of assertion that cannot fail.
    main_c = MAIN_C.read_text()
    for marker in ("send_telemetry", "send_esc_info_flag"):
        if marker not in main_c:
            raise AssertionError(
                "expected the %s transmission path in main.c" % marker)
    if "runtimeConfigConsoleNode" not in main_c:
        raise AssertionError(
            "main.c never consults runtimeConfigConsoleNode(): the sole-talker "
            "latch is not wired to the only two unsolicited transmission "
            "paths, so the console= field in status is a lie")

    # The console's own beacon is the reply-only path that must stay gated.
    console = CONSOLE_UART_C.read_text()
    if console.count("runtimeConfigConsoleNode()") < 2:
        raise AssertionError(
            "debug_uart.c consults the latch fewer than twice - expected the "
            "beacon gate and the @* release handler")

    print("runtime-config static checks: PASS")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as exc:
        print("runtime-config static checks: FAIL: %s" % exc, file=sys.stderr)
        raise SystemExit(1)
