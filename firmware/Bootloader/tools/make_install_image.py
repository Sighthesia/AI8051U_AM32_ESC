#!/usr/bin/env python3
"""ARCHIVED: merge a loader, a BootApp image and a manifest into one HEX.

Nothing calls this any more.  The 0xFF5000 layout it produces needs a 44 K
EEPROM region, which leaves a 20 KiB code area, and the deployed firmware is
now one standalone image at 0xFF0000 with the chip's EEPROM region set to 0 K
(see docs/FLASHING.md §1.1).  The tool is kept, together with the complete
loader, as archive material under tag ``archive/bootloader-2026-11``; do not
wire it back into ``build_release_images.py``.

STC-ISP writes the code area sequentially and cannot run the ESC Bus update
protocol, so a board that has to *start* with a runnable application needs
a single image that already contains everything the loader checks at boot:

    [0xFF0000, 0xFF5000)  loader
    [0xFF5000, 0xFFF600)  application image
    [0xFFF600, 0xFFF800)  manifest record, committed

Without the manifest record the loader treats the application as absent and
stays in its window, which is the state a board flashed with the loader alone
boots into.  See firmware/Inc/escupdate_protocol.h for the record layout: it is
little-endian, 24 bytes, and the CRC32 covers the application image from its
origin to its highest byte inclusive (unprogrammed gaps read 0xFF).

    python3 firmware/Bootloader/tools/make_install_image.py \\
        --loader firmware/Bootloader/release/bootloader.hex \\
        --app <a BootApp HEX linked at 0xFF5000> \\
        --out /tmp/install_flight.hex

The output is written only after every check passes; an existing file is never
replaced unless --force is given.  This tool is host-only: it flashes nothing.
"""

from __future__ import annotations

import argparse
import os
import sys
import zlib

APP_ORIGIN = 0xFF5000
APP_LIMIT = 0xFFF600
MANIFEST_ADDRESS = 0xFFF600
LOADER_LIMIT = APP_ORIGIN
CODE_END = 0x01000000

MANIFEST_MAGIC = 0x314D4241
MANIFEST_ABI = 2
MANIFEST_LEN = 24
IMAGE_ABI = 1
IDENTITY_OFFSET = 0x200
IDENTITY_LEN = 16
IMAGE_MIN_BYTES = IDENTITY_OFFSET + IDENTITY_LEN


def parse_hex(path: str) -> dict[int, int]:
    """Return {address: byte} for one Intel HEX file."""
    memory: dict[int, int] = {}
    base = 0
    with open(path, "r", encoding="ascii") as handle:
        for number, line in enumerate(handle, 1):
            line = line.strip()
            if not line:
                continue
            if not line.startswith(":"):
                raise SystemExit("%s:%d: not an Intel HEX record" % (path, number))
            raw = bytes.fromhex(line[1:])
            if len(raw) < 5 or raw[0] != len(raw) - 5:
                raise SystemExit("%s:%d: bad record length" % (path, number))
            if (sum(raw) & 0xFF) != 0:
                raise SystemExit("%s:%d: bad record checksum" % (path, number))
            kind = raw[3]
            payload = raw[4:-1]
            if kind == 0x00:
                for offset, value in enumerate(payload):
                    address = base + (raw[1] << 8 | raw[2]) + offset
                    if address in memory:
                        raise SystemExit("%s:%d: duplicate byte at 0x%06X"
                                         % (path, number, address))
                    memory[address] = value
            elif kind == 0x01:
                break
            elif kind == 0x02:
                base = int.from_bytes(payload, "big") << 4
            elif kind == 0x04:
                base = int.from_bytes(payload, "big") << 16
            elif kind in (0x03, 0x05):
                continue
            else:
                raise SystemExit("%s:%d: unsupported record type 0x%02X"
                                 % (path, number, kind))
    return memory


def emit_hex(memory: dict[int, int]) -> str:
    lines: list[str] = []

    def record(kind: int, address: int, payload: bytes) -> None:
        body = bytes((len(payload), (address >> 8) & 0xFF, address & 0xFF,
                      kind)) + payload
        checksum = (-sum(body)) & 0xFF
        lines.append(":" + (body + bytes((checksum,))).hex().upper())

    upper = None
    addresses = sorted(memory)
    index = 0
    while index < len(addresses):
        address = addresses[index]
        chunk = bytes((memory[address],))
        index += 1
        while (index < len(addresses) and len(chunk) < 16
               and addresses[index] == address + len(chunk)):
            chunk += bytes((memory[addresses[index]],))
            index += 1
        high = address >> 16
        if high != upper:
            record(0x04, 0, high.to_bytes(2, "big"))
            upper = high
        record(0x00, address & 0xFFFF, chunk)
    lines.append(":00000001FF")
    return "\n".join(lines) + "\n"


def app_span(app: dict[int, int]) -> tuple[int, bytes]:
    """Return (length, bytes) of the image the manifest describes."""
    if not app:
        raise SystemExit("application HEX is empty")
    low = min(app)
    high = max(app)
    if low != APP_ORIGIN:
        raise SystemExit("application starts at 0x%06X, expected 0x%06X"
                         % (low, APP_ORIGIN))
    if high >= APP_LIMIT:
        raise SystemExit("application ends at 0x%06X, limit 0x%06X"
                         % (high, APP_LIMIT))
    length = high - low + 1
    if length < IMAGE_MIN_BYTES:
        raise SystemExit("application is %d bytes, below the %d byte minimum"
                         % (length, IMAGE_MIN_BYTES))
    # Unprogrammed bytes read back as 0xFF on this part.
    image = bytearray(b"\xFF" * length)
    for address, value in app.items():
        image[address - low] = value
    return length, bytes(image)


def manifest_record(length: int, crc32: int, generation: int) -> bytes:
    record = bytearray(MANIFEST_LEN)
    record[0:4] = MANIFEST_MAGIC.to_bytes(4, "little")
    record[4:6] = MANIFEST_ABI.to_bytes(2, "little")
    record[6:8] = length.to_bytes(2, "little")
    record[8:12] = crc32.to_bytes(4, "little")
    record[12:14] = generation.to_bytes(2, "little")
    record[14:18] = APP_ORIGIN.to_bytes(4, "little")
    record[18:20] = IMAGE_ABI.to_bytes(2, "little")
    # Bytes 20..23 must be zero: decode rejects anything else.
    return bytes(record)


def verify_manifest(record: bytes, image: bytes) -> None:
    if int.from_bytes(record[0:4], "little") != MANIFEST_MAGIC:
        raise SystemExit("manifest magic mismatch")
    if int.from_bytes(record[4:6], "little") != MANIFEST_ABI:
        raise SystemExit("manifest ABI mismatch")
    length = int.from_bytes(record[6:8], "little")
    if length != len(image):
        raise SystemExit("manifest length %d != image length %d"
                         % (length, len(image)))
    crc = int.from_bytes(record[8:12], "little")
    if crc != (zlib.crc32(image) & 0xFFFFFFFF):
        raise SystemExit("manifest CRC does not cover the image")
    if int.from_bytes(record[14:18], "little") != APP_ORIGIN:
        raise SystemExit("manifest origin mismatch")
    if int.from_bytes(record[18:20], "little") != IMAGE_ABI:
        raise SystemExit("manifest image ABI mismatch")
    if record[20:24] != b"\x00\x00\x00\x00":
        raise SystemExit("manifest reserved bytes are not zero")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--loader", required=True)
    parser.add_argument("--app", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--generation", type=int, default=1)
    parser.add_argument("--force", action="store_true")
    args = parser.parse_args(argv)

    if os.path.exists(args.out) and not args.force:
        raise SystemExit("%s already exists; pass --force to replace it" % args.out)
    if not 1 <= args.generation <= 0xFFFF:
        raise SystemExit("generation must be 1..65535")

    loader = parse_hex(args.loader)
    app = parse_hex(args.app)
    if not loader:
        raise SystemExit("loader HEX is empty")
    loader_high = max(loader)
    if loader_high >= LOADER_LIMIT:
        raise SystemExit("loader ends at 0x%06X, must stay below 0x%06X"
                         % (loader_high, LOADER_LIMIT))
    loader_low = min(loader)
    if loader_low < 0xFF0000:
        raise SystemExit("loader starts at 0x%06X, below 0xFF0000" % loader_low)

    length, image = app_span(app)
    crc = zlib.crc32(image) & 0xFFFFFFFF
    record = manifest_record(length, crc, args.generation)
    verify_manifest(record, image)

    merged = dict(loader)
    for address, value in app.items():
        if address in merged:
            raise SystemExit("application byte 0x%06X collides with the loader"
                             % address)
        merged[address] = value
    for offset, value in enumerate(record):
        address = MANIFEST_ADDRESS + offset
        if address in merged:
            raise SystemExit("manifest byte 0x%06X collides with the image"
                             % address)
        merged[address] = value

    text = emit_hex(merged)
    with open(args.out, "w", encoding="ascii") as handle:
        handle.write(text)

    print("loader  : 0x%06X..0x%06X (%d bytes)"
          % (loader_low, loader_high, len(loader)))
    print("app     : 0x%06X..0x%06X (%d bytes, crc32 0x%08X)"
          % (APP_ORIGIN, APP_ORIGIN + length - 1, length, crc))
    print("manifest: 0x%06X (%s) generation %d"
          % (MANIFEST_ADDRESS, record.hex(), args.generation))
    print("merged  : 0x%06X..0x%06X (%d bytes) -> %s"
          % (min(merged), max(merged), len(merged), args.out))
    print("highest 0x%06X below code end 0x%06X" % (max(merged), CODE_END))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
