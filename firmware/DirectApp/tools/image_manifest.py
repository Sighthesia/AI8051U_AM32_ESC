#!/usr/bin/env python3
"""Offline validation of the application Intel HEX image.

This module is host-only. It checks the container structure that must hold
before a later manifest/upload step may trust an image, but it is not an
authorization check: it does not prove the complete C251 interrupt-vector
layout or ABI, and a linker-map review is still required.  The optional
``expected_sha256`` identifies the exact raw file bytes; it is not a signature.

The deployed floor is one self-contained application image, so the whole 64 KiB
code flash is laid out as:

    Application  [0xFF0000, 0xFFF800)
    Settings     [0xFFF800, 0xFFFA00)

Only that application window is accepted here.  Sparse records are allowed: the
normalized image starts at ``APP_ORIGIN`` and ends at the highest address that
was explicitly written, and holes inside that span are filled with 0xFF.

The raw file is bounded before parsing: at most ``MAX_HEX_FILE_BYTES + 1``
bytes are read, so decoding and line splitting cannot grow with an untrusted
file size.
"""

from dataclasses import dataclass
import hashlib
from pathlib import Path

APP_BANK = 0x00FF0000
"""Upper 16 address bits carried by the accepted type-04 record."""

APP_ORIGIN = APP_BANK
"""Reset-vector address of the application image: the code bank itself."""

APP_LIMIT = APP_BANK + 0xF800
"""Exclusive upper bound: the AM32 settings page (``EEPROM_START_ADD``)."""

RESET_OPCODE = 0x02
"""LJMP opcode required at APP_ORIGIN."""

_APP_WINDOW_BYTES = APP_LIMIT - APP_ORIGIN

# One data byte in its own record needs 13 characters plus CRLF.  The 64-byte
# allowance covers a type-04 base record (17), EOF (13), one redundant base
# record (17), and 17 bytes of slack.  For the current 0xF800-byte window this
# yields MAX_HEX_FILE_BYTES == 952384.
_MAX_ONE_BYTE_DATA_RECORD_BYTES = 15
MAX_HEX_FILE_BYTES = (
    _APP_WINDOW_BYTES * _MAX_ONE_BYTE_DATA_RECORD_BYTES + 64
)
"""Largest raw HEX file accepted; at most MAX_HEX_FILE_BYTES + 1 bytes are read."""

_HEX_DIGITS = frozenset("0123456789abcdefABCDEF")
_EOF_RECORD = 0x01
_DATA_RECORD = 0x00
_EXTENDED_LINEAR_ADDRESS_RECORD = 0x04


class ImageValidationError(ValueError):
    """Raised when a candidate application HEX file is not acceptable."""


@dataclass(frozen=True)
class BootAppImage:
    """Immutable result of a successful validation.

    ``image_bytes`` is normalized to ``APP_ORIGIN`` through the highest
    explicitly written byte, with unwritten holes set to 0xFF.
    ``raw_sha256`` is the digest of the file exactly as read from disk, not of
    ``image_bytes``; the HEX encoding and gap filling make them different
    identities.  ``entry_address`` is the absolute target of the reset LJMP at
    ``APP_ORIGIN``; it has already been checked to be an explicitly populated
    byte inside the application window.
    """

    image_bytes: bytes
    raw_sha256: str
    entry_address: int


def _checked_expected_digest(expected_sha256):
    if expected_sha256 is None:
        return None
    if not isinstance(expected_sha256, str):
        raise ImageValidationError("expected_sha256 must be a hexadecimal string")
    digest = expected_sha256.strip().lower()
    if len(digest) != 64 or any(
        character not in _HEX_DIGITS for character in digest
    ):
        raise ImageValidationError(
            "expected_sha256 must contain exactly 64 hexadecimal characters"
        )
    return digest


def _parse_record(line, line_number):
    """Return ``(offset, record_type, data)`` for one checked Intel HEX line."""
    if not line:
        raise ImageValidationError(
            "line %d: blank line in Intel HEX file" % line_number
        )
    if not line.startswith(":"):
        raise ImageValidationError(
            "line %d: Intel HEX record must start with ':'" % line_number
        )

    body = line[1:]
    if len(body) % 2:
        raise ImageValidationError(
            "line %d: record has an odd number of hexadecimal digits" % line_number
        )
    if any(character not in _HEX_DIGITS for character in body):
        raise ImageValidationError(
            "line %d: record contains a non-hexadecimal character" % line_number
        )

    encoded = bytes.fromhex(body)
    if len(encoded) < 5:
        raise ImageValidationError(
            "line %d: truncated Intel HEX record" % line_number
        )

    byte_count = encoded[0]
    if len(encoded) != byte_count + 5:
        raise ImageValidationError(
            "line %d: record length byte declares %d data bytes but the line carries %d"
            % (line_number, byte_count, len(encoded) - 5)
        )
    if sum(encoded) & 0xFF:
        raise ImageValidationError(
            "line %d: Intel HEX checksum mismatch" % line_number
        )

    offset = (encoded[1] << 8) | encoded[2]
    record_type = encoded[3]
    return offset, record_type, encoded[4:-1]


def validate_bootapp_hex(path, *, expected_sha256=None, required_explicit=None):
    """Validate an application Intel HEX file and return an immutable image record.

    Structural checks are strict: every record length and checksum must be
    correct, exactly one EOF record must terminate the file, the type-04 base
    must be ``0x00FF``, data must stay inside ``[APP_ORIGIN, APP_LIMIT)``, and
    records must neither overlap nor cross a 64 KiB offset boundary.  Record
    order is irrelevant for data records; sparse holes are normalized to 0xFF.

    The reset vector must be an explicit three-byte LJMP at ``APP_ORIGIN`` whose
    same-bank target is inside the application window and is itself an explicitly
    populated byte.  This does not validate the rest of the C251 vector table,
    the ABI, or whether the image should be installed.

    The raw file is read with a hard ``MAX_HEX_FILE_BYTES`` limit; oversized
    input is rejected before decoding or line splitting.  ``expected_sha256``
    is checked before the file is opened and must equal the SHA-256 of the raw
    file bytes, not of the normalized ``image_bytes``.  It is an identity check
    only, not an authorization or signature.

    ``required_explicit`` is an optional ``(absolute_address, length)`` region
    that must lie inside the window and be carried explicitly by the HEX, byte
    for byte.  It exists for records the loader reads out of flash and must
    never synthesize -- the 16-byte identity record at
    ``APP_ORIGIN + 0x200`` is the one caller today.  A hole there is a rejected
    image, not a normalization candidate.
    """
    expected = _checked_expected_digest(expected_sha256)
    with Path(path).open("rb") as handle:
        raw = handle.read(MAX_HEX_FILE_BYTES + 1)
    if len(raw) > MAX_HEX_FILE_BYTES:
        raise ImageValidationError(
            "Intel HEX file is larger than the %d-byte limit"
            % MAX_HEX_FILE_BYTES
        )
    raw_sha256 = hashlib.sha256(raw).hexdigest()
    if expected is not None and raw_sha256 != expected:
        raise ImageValidationError(
            "raw file SHA-256 %s does not match expected %s"
            % (raw_sha256, expected)
        )

    try:
        text = raw.decode("ascii")
    except UnicodeDecodeError as error:
        raise ImageValidationError("Intel HEX file is not ASCII") from error

    lines = text.splitlines()
    if not lines:
        raise ImageValidationError("Intel HEX file is empty")

    explicit = {}
    base = None
    saw_data = False
    saw_eof = False

    for line_number, line in enumerate(lines, 1):
        if saw_eof:
            raise ImageValidationError(
                "line %d: record after EOF" % line_number
            )

        offset, record_type, data = _parse_record(line, line_number)

        if record_type == _DATA_RECORD:
            if base is None:
                raise ImageValidationError(
                    "line %d: data record appears before any extended linear "
                    "address (type 04) base record" % line_number
                )
            if not data:
                raise ImageValidationError(
                    "line %d: empty data record" % line_number
                )

            count = len(data)
            if offset + count > 0x10000:
                raise ImageValidationError(
                    "line %d: data record crosses the 64 KiB offset boundary"
                    % line_number
                )

            start = base + offset
            end = start + count
            if start < APP_ORIGIN or end > APP_LIMIT:
                raise ImageValidationError(
                    "line %d: data range [0x%06X, 0x%06X) is outside the "
                    "application window [0x%06X, 0x%06X)"
                    % (line_number, start, end, APP_ORIGIN, APP_LIMIT)
                )

            for index, value in enumerate(data):
                address = start + index
                if address in explicit:
                    raise ImageValidationError(
                        "line %d: data at 0x%06X overlaps an earlier record"
                        % (line_number, address)
                    )
                explicit[address] = value
            saw_data = True

        elif record_type == _EOF_RECORD:
            if offset != 0 or data:
                raise ImageValidationError(
                    "line %d: malformed EOF record" % line_number
                )
            saw_eof = True

        elif record_type == _EXTENDED_LINEAR_ADDRESS_RECORD:
            if offset != 0 or len(data) != 2:
                raise ImageValidationError(
                    "line %d: malformed extended linear address base record"
                    % line_number
                )
            record_base = ((data[0] << 8) | data[1]) << 16
            if record_base != APP_BANK:
                raise ImageValidationError(
                    "line %d: extended linear address base is 0x%04X, expected 0x%04X"
                    % (line_number, record_base >> 16, APP_BANK >> 16)
                )
            base = record_base

        else:
            raise ImageValidationError(
                "line %d: unsupported record type 0x%02X"
                % (line_number, record_type)
            )

    if not saw_eof:
        raise ImageValidationError("Intel HEX file has no EOF record")
    if base is None:
        raise ImageValidationError(
            "Intel HEX file has no extended linear address (type 04) base record"
        )
    if not saw_data:
        raise ImageValidationError("Intel HEX file has no application data records")

    reset_bytes = []
    for delta in range(3):
        address = APP_ORIGIN + delta
        if address not in explicit:
            raise ImageValidationError(
                "reset vector at 0x%06X is not fully present in the HEX file"
                % APP_ORIGIN
            )
        reset_bytes.append(explicit[address])

    if reset_bytes[0] != RESET_OPCODE:
        raise ImageValidationError(
            "reset vector opcode is 0x%02X, expected LJMP 0x%02X"
            % (reset_bytes[0], RESET_OPCODE)
        )

    target = APP_BANK | (reset_bytes[1] << 8) | reset_bytes[2]
    if target < APP_ORIGIN or target >= APP_LIMIT:
        raise ImageValidationError(
            "reset LJMP target 0x%06X is outside the application window "
            "[0x%06X, 0x%06X)" % (target, APP_ORIGIN, APP_LIMIT)
        )
    if target not in explicit:
        raise ImageValidationError(
            "reset LJMP target 0x%06X is not explicitly populated" % target
        )

    if required_explicit is not None:
        try:
            required_address, required_length = required_explicit
        except (TypeError, ValueError) as error:
            raise ImageValidationError(
                "required_explicit must be an (address, length) pair"
            ) from error
        if (not isinstance(required_address, int)
                or not isinstance(required_length, int)
                or isinstance(required_address, bool)
                or isinstance(required_length, bool)
                or required_length <= 0):
            raise ImageValidationError(
                "required_explicit must be an (address, length) pair of "
                "positive integers"
            )
        required_end = required_address + required_length
        if required_address < APP_ORIGIN or required_end > APP_LIMIT:
            raise ImageValidationError(
                "required_explicit region [0x%06X, 0x%06X) is outside the "
                "application window [0x%06X, 0x%06X)"
                % (required_address, required_end, APP_ORIGIN, APP_LIMIT)
            )
        absent = [address for address in range(required_address, required_end)
                  if address not in explicit]
        if absent:
            raise ImageValidationError(
                "required_explicit region [0x%06X, 0x%06X) is missing %d "
                "byte(s) from the HEX file, first 0x%06X"
                % (required_address, required_end, len(absent), absent[0])
            )

    last_address = max(explicit)
    image = bytearray(b"\xFF" * (last_address - APP_ORIGIN + 1))
    for address, value in explicit.items():
        image[address - APP_ORIGIN] = value

    return BootAppImage(
        image_bytes=bytes(image),
        raw_sha256=raw_sha256,
        entry_address=target,
    )
