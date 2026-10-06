#!/usr/bin/env python3
"""Host negative tests for strict HEX parsing and address-exact MAP pairing."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "verify_esc_image", ROOT / "tools" / "verify-esc-image.py")
IMAGE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(IMAGE)


def record(kind, address=0, data=b""):
    body = bytes((len(data), address >> 8, address & 0xFF, kind)) + data
    checksum = (-sum(body)) & 0xFF
    return ":" + (body + bytes((checksum,))).hex().upper()


def rejected(label, action):
    try:
        action()
    except IMAGE.ImageError:
        return
    raise AssertionError("accepted invalid image case: " + label)


def read_records(label, lines):
    with tempfile.TemporaryDirectory(prefix="am32-image-test-") as tmp:
        path = Path(tmp) / (label + ".hex")
        path.write_text("\n".join(lines) + "\n", encoding="ascii")
        IMAGE.read_hex(path)


def test_hex_negative_cases():
    data = record(0, 0, b"\x02\x00\x10")
    eof = record(1)
    rejected("duplicate address", lambda: read_records(
        "duplicate", [record(0, 0, b"\x02"), record(0, 0, b"\x02"), eof]))
    rejected("zero-length data", lambda: read_records(
        "zero", [record(0), data, eof]))
    rejected("duplicate EOF", lambda: read_records(
        "eof-twice", [data, eof, eof]))
    rejected("record after EOF", lambda: read_records(
        "after-eof", [data, eof, record(0, 3, b"\x55")]))
    rejected("malformed checksum", lambda: read_records(
        "checksum", [data[:-2] + "00", eof]))
    rejected("nonzero EOF address", lambda: read_records(
        "eof-address", [data, record(1, 1)]))
    rejected("missing EOF", lambda: read_records("missing-eof", [data]))


def test_pairing_rejects_same_size_wrong_address():
    with tempfile.TemporaryDirectory(prefix="am32-image-map-test-") as tmp:
        root = Path(tmp)
        map_path = root / "synthetic.map"
        map_path.write_text(
            "FF0000H FF0001H 000002H BYTE UNIT CODE ?PR?RESET\n"
            "FF0100H FF0101H 000002H BYTE UNIT HCONST ?HC?DATA\n"
            "Program Size: data=0 edata+hdata=0 xdata=0 const=2 code=2\n",
            encoding="ascii")
        good = {0: 0x02, 1: 0x10, 0x100: 0xA5, 0x101: 0x5A}
        IMAGE.check_hex_map_pairing(good, root / "good.hex", map_path)
        wrong_address_same_count = {0: 0x02, 1: 0x10, 0x102: 0xA5, 0x103: 0x5A}
        rejected("same byte count but wrong HEX/MAP addresses",
                 lambda: IMAGE.check_hex_map_pairing(
                     wrong_address_same_count, root / "wrong.hex", map_path))


def test_map_overlap_and_bad_ranges():
    with tempfile.TemporaryDirectory(prefix="am32-image-map-bad-") as tmp:
        path = Path(tmp) / "bad.map"
        path.write_text(
            "FF0000H FF0001H 000002H BYTE UNIT CODE ?PR?A\n"
            "FF0001H FF0002H 000002H BYTE UNIT HCONST ?HC?B\n"
            "Program Size: data=0 edata+hdata=0 xdata=0 const=2 code=2\n",
            encoding="ascii")
        rejected("overlapping MAP load segments",
                  lambda: IMAGE.parse_map_load_segments(path))


def test_target_cli_is_required_and_enforced():
    script = ROOT / "tools" / "verify-esc-image.py"
    hex_path = ROOT / "app" / "Objects" / "AM32_AI8051U.hex"
    map_path = ROOT / "app" / "Listings" / "AM32_AI8051U.map"
    missing_target = subprocess.run(
        [sys.executable, str(script), str(hex_path), str(map_path)],
        capture_output=True, text=True)
    if missing_target.returncode == 0 or "--target" not in missing_target.stderr:
        raise AssertionError("CLI accepted invocation without required --target")

    wrong_pair = subprocess.run(
        [sys.executable, str(script), "--target", "AM32_B",
         str(hex_path), str(map_path)], capture_output=True, text=True)
    if wrong_pair.returncode == 0 or "requires" not in wrong_pair.stderr:
        raise AssertionError("CLI accepted AM32 MAP with AM32_B canonical files")

    with tempfile.TemporaryDirectory(prefix="am32-image-target-test-") as tmp:
        wrong_output_map = Path(tmp) / "AM32_AI8051U_b.map"
        wrong_output_map.write_text(map_path.read_text(encoding="ascii"),
                                    encoding="ascii")
        wrong_linker_output = subprocess.run(
            [sys.executable, str(script), "--target", "AM32_B",
             str(ROOT / "app" / "Objects" / "AM32_AI8051U_b.hex"),
             str(wrong_output_map)], capture_output=True, text=True)
        if wrong_linker_output.returncode == 0 or "linker output target" not in wrong_linker_output.stderr:
            raise AssertionError("CLI accepted MAP with wrong linker output target")


if __name__ == "__main__":
    test_hex_negative_cases()
    test_pairing_rejects_same_size_wrong_address()
    test_map_overlap_and_bad_ranges()
    test_target_cli_is_required_and_enforced()
    print("image verifier host tests: PASS (13 negative/positive cases)")
