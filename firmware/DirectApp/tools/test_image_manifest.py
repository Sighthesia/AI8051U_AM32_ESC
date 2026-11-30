#!/usr/bin/env python3
"""Synthetic Intel HEX tests for image_manifest.validate_bootapp_hex.

Every fixture is generated here; no archived or hardware-produced image is read.
"""

from dataclasses import FrozenInstanceError
import hashlib
from pathlib import Path
import tempfile
import unittest

from image_manifest import (
    APP_BANK,
    APP_LIMIT,
    APP_ORIGIN,
    MAX_HEX_FILE_BYTES,
    BootAppImage,
    ImageValidationError,
    validate_bootapp_hex,
)


def hex_record(record_type, offset, data=b""):
    """Build one Intel HEX record with a correct checksum."""
    payload = bytes(
        [len(data), (offset >> 8) & 0xFF, offset & 0xFF, record_type]
    ) + bytes(data)
    checksum = (-sum(payload)) & 0xFF
    return ":" + (payload + bytes([checksum])).hex().upper()


BASE_RECORD = hex_record(0x04, 0, b"\x00\xFF")
EOF_RECORD = hex_record(0x01, 0, b"")


def at(address):
    """Bank offset of an absolute address, as a HEX data-record offset."""
    return address & 0xFFFF


def entry_record(target, extra=b""):
    """Reset-vector record at APP_ORIGIN containing LJMP ``target``."""
    target16 = target & 0xFFFF
    return hex_record(
        0x00,
        APP_ORIGIN & 0xFFFF,
        bytes([0x02, (target16 >> 8) & 0xFF, target16 & 0xFF]) + extra,
    )


def make_hex(*records, base=True, eof=True):
    lines = []
    if base:
        lines.append(BASE_RECORD)
    lines.extend(records)
    if eof:
        lines.append(EOF_RECORD)
    return "\n".join(lines) + "\n"


class ValidatorTestCase(unittest.TestCase):
    def setUp(self):
        self._directory = tempfile.TemporaryDirectory()
        self.addCleanup(self._directory.cleanup)

    def write_hex(self, text, name="image.hex"):
        path = Path(self._directory.name) / name
        path.write_bytes(text.encode("ascii"))
        return path

    def write_raw(self, data, name="image.hex"):
        path = Path(self._directory.name) / name
        path.write_bytes(data)
        return path

    def assert_rejected(self, text, pattern):
        path = self.write_hex(text)
        with self.assertRaisesRegex(ImageValidationError, pattern):
            validate_bootapp_hex(path)


class ValidImageTests(ValidatorTestCase):
    def test_sparse_out_of_order_image_is_normalized(self):
        path = self.write_hex(
            make_hex(
                hex_record(0x00, at(APP_ORIGIN + 0x10), b"\x22\x22"),
                entry_record(APP_ORIGIN + 0x10),
                hex_record(0x00, at(APP_ORIGIN + 0x20), b"\x33"),
            )
        )

        result = validate_bootapp_hex(path)

        self.assertIsInstance(result, BootAppImage)
        self.assertEqual(result.entry_address, APP_ORIGIN + 0x10)
        self.assertEqual(
            result.raw_sha256, hashlib.sha256(path.read_bytes()).hexdigest()
        )

        expected = bytearray(b"\xFF" * 0x21)
        expected[0:3] = bytes([0x02, ((APP_ORIGIN + 0x10) >> 8) & 0xFF,
                            (APP_ORIGIN + 0x10) & 0xFF])
        expected[0x10:0x12] = b"\x22\x22"
        expected[0x20] = 0x33
        self.assertEqual(result.image_bytes, bytes(expected))

    def test_result_is_immutable(self):
        result = validate_bootapp_hex(
            self.write_hex(make_hex(entry_record(APP_ORIGIN)))
        )

        self.assertIsInstance(result.image_bytes, bytes)
        with self.assertRaises(FrozenInstanceError):
            result.entry_address = APP_ORIGIN

    def test_lower_boundary_target_is_accepted(self):
        result = validate_bootapp_hex(
            self.write_hex(make_hex(entry_record(APP_ORIGIN, extra=b"\x22")))
        )

        self.assertEqual(result.entry_address, APP_ORIGIN)
        self.assertEqual(result.image_bytes[:4],
                         bytes([0x02, APP_ORIGIN >> 8 & 0xFF, APP_ORIGIN & 0xFF, 0x22]))

    def test_record_ending_exactly_at_upper_boundary_is_accepted(self):
        result = validate_bootapp_hex(
            self.write_hex(
                make_hex(
                    entry_record(APP_LIMIT - 0x10),
                    hex_record(0x00, at(APP_LIMIT - 0x10), b"\x22" * 16),
                )
            )
        )

        self.assertEqual(result.entry_address, APP_LIMIT - 0x10)
        self.assertEqual(len(result.image_bytes), APP_LIMIT - APP_ORIGIN)
        self.assertEqual(result.image_bytes[-1], 0x22)


class DigestTests(ValidatorTestCase):
    def test_expected_digest_matches_raw_file(self):
        path = self.write_hex(make_hex(entry_record(APP_ORIGIN)))
        digest = hashlib.sha256(path.read_bytes()).hexdigest()

        result = validate_bootapp_hex(path, expected_sha256=digest.upper())

        self.assertEqual(result.raw_sha256, digest)

    def test_expected_digest_mismatch_is_rejected(self):
        path = self.write_hex(make_hex(entry_record(APP_ORIGIN)))

        with self.assertRaisesRegex(ImageValidationError, "SHA-256"):
            validate_bootapp_hex(path, expected_sha256="f" * 64)

    def test_expected_digest_is_not_the_normalized_image_digest(self):
        path = self.write_hex(
            make_hex(
                entry_record(APP_ORIGIN + 0x10),
                hex_record(0x00, at(APP_ORIGIN + 0x10), b"\x22"),
            )
        )
        result = validate_bootapp_hex(path)
        normalized_digest = hashlib.sha256(result.image_bytes).hexdigest()

        self.assertNotEqual(normalized_digest, result.raw_sha256)
        with self.assertRaisesRegex(ImageValidationError, "SHA-256"):
            validate_bootapp_hex(path, expected_sha256=normalized_digest)

    def test_malformed_expected_digest_is_rejected(self):
        path = self.write_hex(make_hex(entry_record(APP_ORIGIN)))

        for value in ("abc", "g" * 64):
            with self.subTest(value=value):
                with self.assertRaisesRegex(ImageValidationError, "64 hexadecimal"):
                    validate_bootapp_hex(path, expected_sha256=value)

    def test_malformed_expected_digest_is_checked_before_file_read(self):
        missing = Path(self._directory.name) / "does-not-exist.hex"

        with self.assertRaisesRegex(ImageValidationError, "64 hexadecimal"):
            validate_bootapp_hex(missing, expected_sha256="abc")


class RecordStructureTests(ValidatorTestCase):
    def test_empty_file_is_rejected(self):
        with self.assertRaisesRegex(ImageValidationError, "empty"):
            validate_bootapp_hex(self.write_hex(""))

    def test_non_ascii_file_is_rejected(self):
        with self.assertRaisesRegex(ImageValidationError, "ASCII"):
            validate_bootapp_hex(self.write_raw(b"\xff\xfe"))

    def test_blank_line_is_rejected(self):
        lines = [BASE_RECORD, "", entry_record(APP_ORIGIN), EOF_RECORD]
        self.assert_rejected("\n".join(lines) + "\n", "blank line")

    def test_line_without_colon_is_rejected(self):
        self.assert_rejected(
            make_hex("00001000021010"), "start with ':'"
        )

    def test_odd_number_of_hex_digits_is_rejected(self):
        self.assert_rejected(
            make_hex(entry_record(APP_ORIGIN)[:-1]), "odd number"
        )

    def test_truncated_record_is_rejected(self):
        self.assert_rejected(
            make_hex(entry_record(APP_ORIGIN)[:-2]), "record length"
        )

    def test_non_hex_character_is_rejected(self):
        line = entry_record(APP_ORIGIN)
        self.assert_rejected(
            make_hex(line[:5] + "G" + line[6:]), "non-hexadecimal"
        )

    def test_bad_checksum_is_rejected(self):
        line = entry_record(APP_ORIGIN)
        replacement = "0" if line[-1] != "0" else "1"
        self.assert_rejected(
            make_hex(line[:-1] + replacement), "checksum"
        )

    def test_declared_record_length_mismatch_is_rejected(self):
        payload = bytes([5, 0x10, 0x00, 0x00, 0x02, 0x10])
        line = ":" + (
            payload + bytes([(-sum(payload)) & 0xFF])
        ).hex().upper()
        self.assert_rejected(make_hex(line), "declares 5 data bytes")

    def test_empty_data_record_is_rejected(self):
        self.assert_rejected(
            make_hex(hex_record(0x00, 0x5000)), "empty data record"
        )

    def test_unsupported_record_types_are_rejected(self):
        for record_type in (0x02, 0x03, 0x05, 0x06):
            with self.subTest(record_type=record_type):
                self.assert_rejected(
                    make_hex(hex_record(record_type, 0, b"\x00\x00")),
                    "unsupported record type",
                )


class FileBoundTests(ValidatorTestCase):
    def test_limit_admits_full_window_one_byte_record_encoding(self):
        one_byte_data_record = hex_record(0x00, 0x5000, b"\x00") + "\r\n"
        auxiliary_records = BASE_RECORD + "\r\n" + EOF_RECORD + "\r\n"
        maximum_encoding = (
            (APP_LIMIT - APP_ORIGIN) * len(one_byte_data_record)
            + len(auxiliary_records)
        )

        self.assertLessEqual(maximum_encoding, MAX_HEX_FILE_BYTES)

    def test_file_larger_than_limit_is_rejected(self):
        path = Path(self._directory.name) / "oversize.hex"
        with path.open("wb") as handle:
            handle.truncate(MAX_HEX_FILE_BYTES + 1)

        with self.assertRaisesRegex(ImageValidationError, "larger than"):
            validate_bootapp_hex(path)

    def test_file_at_limit_is_not_rejected_for_size(self):
        path = Path(self._directory.name) / "at-limit.hex"
        with path.open("wb") as handle:
            handle.truncate(MAX_HEX_FILE_BYTES)

        with self.assertRaisesRegex(ImageValidationError, "start with ':'"):
            validate_bootapp_hex(path)


class BaseRecordTests(ValidatorTestCase):
    def test_missing_base_record_is_rejected(self):
        self.assert_rejected(
            make_hex(entry_record(APP_ORIGIN), base=False),
            "extended linear address",
        )

    def test_data_before_base_record_is_rejected(self):
        lines = [
            entry_record(APP_ORIGIN),
            BASE_RECORD,
            EOF_RECORD,
        ]
        self.assert_rejected(
            "\n".join(lines) + "\n", "before any extended linear address"
        )

    def test_wrong_base_is_rejected(self):
        for base in (0x0000, 0x0100):
            with self.subTest(base=base):
                self.assert_rejected(
                    make_hex(
                        hex_record(0x04, 0, bytes([base >> 8, base & 0xFF])),
                        entry_record(APP_ORIGIN),
                    ),
                    "expected 0x00FF",
                )

    def test_malformed_base_record_is_rejected(self):
        cases = (
            hex_record(0x04, 0, b"\x00"),
            hex_record(0x04, 1, b"\x00\xFF"),
        )
        for line in cases:
            with self.subTest(line=line):
                self.assert_rejected(
                    make_hex(line, entry_record(APP_ORIGIN)),
                    "malformed extended linear address",
                )


class EofTests(ValidatorTestCase):
    def test_missing_eof_is_rejected(self):
        self.assert_rejected(
            make_hex(entry_record(APP_ORIGIN), eof=False), "no EOF"
        )

    def test_eof_with_data_is_rejected(self):
        self.assert_rejected(
            make_hex(hex_record(0x01, 0, b"\x00"), eof=False),
            "malformed EOF",
        )

    def test_eof_with_nonzero_offset_is_rejected(self):
        self.assert_rejected(
            make_hex(hex_record(0x01, 1), eof=False), "malformed EOF"
        )

    def test_record_after_eof_is_rejected(self):
        text = make_hex(entry_record(APP_ORIGIN)) + hex_record(
            0x00, 0x5010, b"\x22"
        ) + "\n"
        self.assert_rejected(text, "after EOF")

    def test_duplicate_eof_is_rejected(self):
        text = make_hex(entry_record(APP_ORIGIN)) + EOF_RECORD + "\n"
        self.assert_rejected(text, "after EOF")

    def test_blank_line_after_eof_is_rejected(self):
        lines = [BASE_RECORD, entry_record(APP_ORIGIN), EOF_RECORD, ""]
        self.assert_rejected("\n".join(lines) + "\n", "after EOF")

    def test_eof_before_data_is_rejected(self):
        lines = [
            BASE_RECORD,
            EOF_RECORD,
            entry_record(APP_ORIGIN),
        ]
        self.assert_rejected("\n".join(lines) + "\n", "after EOF")


class AddressRangeTests(ValidatorTestCase):
    def test_window_starts_at_the_code_bank_base(self):
        """No address below the window exists inside the bank, so the first
        byte of the code bank is the lowest address an image can carry."""
        self.assertEqual(APP_ORIGIN, APP_BANK)
        result = validate_bootapp_hex(
            self.write_hex(
                make_hex(
                    entry_record(APP_ORIGIN, extra=b"\x22"),
                    hex_record(0x00, at(APP_ORIGIN + 0x1000), b"\x00\x00"),
                )
            )
        )
        self.assertEqual(result.image_bytes[0], 0x02)
        self.assertEqual(result.image_bytes[0x1000], 0x00)

    def test_data_at_upper_limit_is_rejected(self):
        self.assert_rejected(
            make_hex(
                entry_record(APP_ORIGIN),
                hex_record(0x00, at(APP_LIMIT), b"\x00"),
            ),
            "outside the application window",
        )

    def test_old_relocated_origin_is_ordinary_code_space(self):
        """The retired 0xFF5000 app window is inside the standalone image."""
        result = validate_bootapp_hex(
            self.write_hex(
                make_hex(
                    entry_record(APP_ORIGIN),
                    hex_record(0x00, 0x5000, b"\x02\x10\x03"),
                    hex_record(0x00, 0x5010, b"\x22"),
                )
            )
        )
        self.assertEqual(result.image_bytes[0x5000:0x5003], b"\x02\x10\x03")

    def test_data_crossing_upper_limit_is_rejected(self):
        self.assert_rejected(
            make_hex(
                entry_record(APP_ORIGIN),
                hex_record(0x00, at(APP_LIMIT - 1), b"\x00\x00"),
            ),
            "outside the application window",
        )

    def test_16_bit_rollover_is_rejected(self):
        self.assert_rejected(
            make_hex(
                entry_record(APP_ORIGIN),
                hex_record(0x00, 0xFFFF, b"\x00\x00"),
            ),
            "64 KiB",
        )

    def test_overlapping_records_are_rejected(self):
        self.assert_rejected(
            make_hex(
                entry_record(APP_ORIGIN + 0x10),
                hex_record(0x00, at(APP_ORIGIN + 0x10), b"\x22"),
                hex_record(0x00, at(APP_ORIGIN + 0x10), b"\x22"),
            ),
            "overlaps",
        )

    def test_partially_overlapping_records_are_rejected(self):
        self.assert_rejected(
            make_hex(
                entry_record(APP_ORIGIN + 0x10),
                hex_record(0x00, at(APP_ORIGIN + 0x10), b"\x22\x22"),
                hex_record(0x00, at(APP_ORIGIN + 0x11), b"\x33"),
            ),
            "overlaps",
        )


class RequiredExplicitRegionTests(ValidatorTestCase):
    """A region the loader reads from flash must be present, not normalized."""

    def test_present_region_is_accepted(self):
        path = self.write_hex(
            make_hex(
                entry_record(APP_ORIGIN),
                hex_record(0x00, at(APP_ORIGIN + 0x200), b"\x41\x42\x49\x52"),
            )
        )

        result = validate_bootapp_hex(path, required_explicit=(APP_ORIGIN + 0x200, 4))

        self.assertEqual(result.image_bytes[-4:], b"\x41\x42\x49\x52")

    def test_missing_region_is_rejected(self):
        path = self.write_hex(make_hex(entry_record(APP_ORIGIN)))

        with self.assertRaisesRegex(ImageValidationError, "missing 4 byte"):
            validate_bootapp_hex(path, required_explicit=(APP_ORIGIN + 0x200, 4))

    def test_partially_present_region_is_rejected(self):
        path = self.write_hex(
            make_hex(
                entry_record(APP_ORIGIN),
                hex_record(0x00, at(APP_ORIGIN + 0x200), b"\x41\x42\x49\x52"),
            )
        )

        with self.assertRaisesRegex(ImageValidationError, "first 0x%06X"
                                    % (APP_ORIGIN + 0x204)):
            validate_bootapp_hex(path, required_explicit=(APP_ORIGIN + 0x200, 5))

    def test_region_outside_the_window_is_rejected(self):
        path = self.write_hex(
            make_hex(
                entry_record(APP_ORIGIN),
                hex_record(0x00, at(APP_ORIGIN + 0x200), b"\x41\x42\x49\x52"),
            )
        )

        with self.assertRaisesRegex(ImageValidationError, "outside the application window"):
            validate_bootapp_hex(path, required_explicit=(APP_LIMIT, 16))

    def test_malformed_region_is_rejected(self):
        path = self.write_hex(make_hex(entry_record(APP_ORIGIN)))

        for value in (0xFF5200, ("0x5000", 16), (APP_ORIGIN + 0x200, 0)):
            with self.subTest(value=value):
                with self.assertRaisesRegex(ImageValidationError,
                                            "required_explicit"):
                    validate_bootapp_hex(path, required_explicit=value)


class ResetVectorTests(ValidatorTestCase):
    def test_non_ljmp_opcode_is_rejected(self):
        self.assert_rejected(
            make_hex(
                hex_record(0x00, at(APP_ORIGIN), b"\x00\x10\x10"),
                hex_record(0x00, at(APP_ORIGIN + 0x10), b"\x22"),
            ),
            "LJMP",
        )

    def test_reset_vector_must_be_fully_explicit(self):
        self.assert_rejected(
            make_hex(
                hex_record(0x00, at(APP_ORIGIN), b"\x02\x10"),
                hex_record(0x00, at(APP_ORIGIN + 0x10), b"\x22"),
            ),
            "not fully present",
        )

    def test_reset_target_at_the_bank_base_is_accepted(self):
        result = validate_bootapp_hex(
            self.write_hex(make_hex(entry_record(APP_ORIGIN, extra=b"\x22")))
        )
        self.assertEqual(result.entry_address, APP_BANK)

    def test_reset_target_at_upper_limit_is_rejected(self):
        self.assert_rejected(
            make_hex(entry_record(APP_LIMIT)),
            "outside the application window",
        )

    def test_reset_target_byte_must_be_explicitly_populated(self):
        self.assert_rejected(
            make_hex(
                entry_record(APP_ORIGIN + 0x10),
                hex_record(0x00, at(APP_ORIGIN + 0x20), b"\x22"),
            ),
            "not explicitly populated",
        )


if __name__ == "__main__":
    unittest.main()
