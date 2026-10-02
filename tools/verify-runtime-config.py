#!/usr/bin/env python3
"""Static checks for the persistent runtime-node configuration contract."""

from pathlib import Path
import sys
import re


ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "app" / "Inc" / "runtime_config.h"
SOURCE = ROOT / "app" / "Src" / "runtime_config.c"
EEPROM = ROOT / "app" / "Mcu" / "8051u" / "Src" / "eeprom.c"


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
                 "runtimeConfigSetNodeAddress"):
        require(header, name, "public interface %s" % name)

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

    print("runtime-config static checks: PASS")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as exc:
        print("runtime-config static checks: FAIL: %s" % exc, file=sys.stderr)
        raise SystemExit(1)
