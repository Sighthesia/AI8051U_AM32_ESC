#!/usr/bin/env python3
"""Validate, plan, and optionally upload an AI8051U update through the FC.

The default planner is a dry run.  It validates an Intel HEX BootApp image and
an operator-maintained UID registry and prints a deterministic plan; it never
opens a port, calls ISP, resets a device, or writes Flash.

The optional ``--live`` entry point speaks only the flight controller's typed
MAVLink SERIAL_CONTROL update contract.  It accepts only the product
SERIAL3 device (103), and before the first request it requires numeric
SERIAL3_PROTOCOL=52 (SerialProtocol_ESCBase) from the target FC on the same
link; any missing or mismatched reply closes the link without sending a
SERIAL_CONTROL packet.  It can never act as a raw serial tunnel: every
request uses the versioned 0x02E1 envelope, BEGIN/ABORT are 11 bytes,
ERASE carries the image length, CRC32, origin and image ABI, and DATA/
VERIFY/RUN follow the same header.  EXIT is refused.  Every destructive request
is sent at most once; an uncertain result fails closed and stops.  Replies are
correlated by exact command, node, UID, sequence, offset and length, and QUEUED
is never treated as completion.

Before planning, the shared BootApp HEX validator must accept the image and its
explicit 16-byte ABIR identity record.  The application origin and image ABI
sent in ERASE come from that validated record, never from a CLI flag.

This is software only.  No physical ESC Bus, flight-controller SERIAL_CONTROL
transfer, reset, or ESC-side update path has been validated here.

The target is selected by UID or by ESC Bus Node (``--uid`` or ``--node``,
mutually exclusive); a Node resolves the unique matching registry entry and
then follows exactly the same validation.
"""

from __future__ import annotations

import argparse
import binascii
import hashlib
import importlib.util
import json
import struct
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Protocol

IMAGE_ORIGIN = 0xFF5000
IMAGE_ABI = 1
IMAGE_LENGTH_FLOOR = 0x210
IDENTITY_OFFSET = 0x200
IDENTITY_RECORD_LEN = 16
IDENTITY_MAGIC = 0x52494241
IDENTITY_FORMAT = 1
IDENTITY_CRC_END = 12
UPDATE_MAX_IMAGE_LENGTH = 0xA600
MAX_ATTEMPTS = 3
REPLY_TIMEOUT_MS = 250
# A DATA chunk is answered only after the node has programmed the chunk, so the
# wait must cover the flight controller's own transfer window instead of the
# control-frame one; giving up first turns a slow chunk into a failed update.
DATA_REPLY_TIMEOUT_MS = 6000
# A DATA chunk may be retried: the flight controller re-sends an identical
# request while it is still outstanding, and refuses anything else, so a retry
# can never advance the session twice.
DATA_ATTEMPTS = 3
NODE_COUNT = 6
LABEL_TO_MOTOR = {1: 1, 2: 4, 3: 6, 4: 2, 5: 3, 6: 5}

# The product wires ESCBus to SERIAL3 and sets SERIAL3_PROTOCOL=52.  Any
# other SERIAL_CONTROL device would bypass the FC's typed AP_ESCBase handler
# and fall through to the generic raw-write path, so the live client accepts
# only this device and verifies the port protocol before sending anything.
SERIAL_CONTROL_SERIAL3 = 103
LIVE_CONTROL_DEVICE = SERIAL_CONTROL_SERIAL3
# MAVLink parameter ids are char[16].  SERIAL3_PROTOCOL is exactly 16 bytes,
# so the request carries no NUL terminator; pymavlink must receive bytes.
SERIAL3_PROTOCOL_PARAM_ID = b"SERIAL3_PROTOCOL"
SERIAL_PROTOCOL_ESCBASE = 52
DEFAULT_PARAM_TIMEOUT_S = 5.0
SERIAL_CONTROL_FLAG_REPLY = 1
SERIAL_CONTROL_MAX_DATA = 70

SESSION_BEGIN = 1
SESSION_ABORT = 2
TRANSFER_ERASE = 4
TRANSFER_DATA = 5
TRANSFER_VERIFY = 6
TRANSFER_RUN = 7
SESSION_COMMANDS = frozenset((SESSION_BEGIN, SESSION_ABORT))
TRANSFER_COMMANDS = frozenset((TRANSFER_ERASE, TRANSFER_DATA,
                               TRANSFER_VERIFY, TRANSFER_RUN))
COMMAND_NAMES = {
    SESSION_BEGIN: "BEGIN",
    SESSION_ABORT: "ABORT",
    TRANSFER_ERASE: "ERASE",
    TRANSFER_DATA: "DATA",
    TRANSFER_VERIFY: "VERIFY",
    TRANSFER_RUN: "RUN",
}

# Every v2 typed request starts with the little-endian word 0x02E1 (wire
# bytes 0xE1 0x02), then command, node and UID.  BEGIN/ABORT, VERIFY and RUN
# end there (11 bytes); ERASE appends length, CRC32, origin and image ABI;
# DATA appends sequence, offset, chunk length and chunk.
UPDATE_ENVELOPE_MAGIC = 0xE1
UPDATE_ENVELOPE_VERSION = 0x02
UPDATE_REQUEST_WORD = UPDATE_ENVELOPE_MAGIC | (UPDATE_ENVELOPE_VERSION << 8)
UPDATE_REQUEST_HEADER_LEN = 11
UPDATE_TRANSFER_ERASE_LEN = 23
UPDATE_TRANSFER_DATA_FIXED_LEN = 17
UPDATE_TRANSFER_MAX_LEN = 39
UPDATE_MAX_CHUNK = 22

# EXIT is not part of the v2 wire contract: the current FC refuses it after
# ABORT (request_exit() currently ends in FAULT), so this client never sends
# it and never claims a recovery path.  ABORT is the only cleanup it sends.

UPDATE_RESULT_WORD = 0x02E2
UPDATE_RESULT_MAGIC = 0xE2
# The v2 body ends at esc_status; the current FC appends the MAINT_ACK series
# byte after it.  Both lengths are accepted: a body-only reply carries no
# series, and the older client's exact-length check rejects the longer reply
# instead of misreading it.
UPDATE_RESULT_BODY_LEN = 20
UPDATE_RESULT_LEN = 21
RESULT_QUEUED = 0
RESULT_COMPLETED = 1
RESULT_REJECTED = 2
RESULT_FAILED = 3
RESULT_TIMEOUT = 4
RESULT_ABORTED = 5
RESULT_STATUS_NAMES = {
    RESULT_QUEUED: "QUEUED",
    RESULT_COMPLETED: "COMPLETED",
    RESULT_REJECTED: "REJECTED",
    RESULT_FAILED: "FAILED",
    RESULT_TIMEOUT: "TIMEOUT",
    RESULT_ABORTED: "ABORTED",
}
RESULT_TERMINAL_STATUSES = frozenset(
    (RESULT_COMPLETED, RESULT_REJECTED, RESULT_FAILED,
     RESULT_TIMEOUT, RESULT_ABORTED)
)
ESC_STATUS_ACCEPTED = 0x00
ESC_STATUS_VERIFIED = 0x02
ESC_STATUS_COMMITTED = 0x03
EXPECTED_COMPLETION_ESC_STATUS = {
    SESSION_BEGIN: ESC_STATUS_ACCEPTED,
    TRANSFER_ERASE: ESC_STATUS_ACCEPTED,
    TRANSFER_DATA: ESC_STATUS_ACCEPTED,
    TRANSFER_VERIFY: ESC_STATUS_VERIFIED,
    TRANSFER_RUN: ESC_STATUS_COMMITTED,
}

# The FC enforces a 3000 ms admission window and a 5000 ms ERASE/VERIFY
# transfer window.  Client deadlines are deliberately larger but bounded, so
# the host sees the FC's own terminal result first when the FC is reachable.
DEFAULT_BEGIN_TIMEOUT_S = 5.0
DEFAULT_ERASE_TIMEOUT_S = 25.0
DEFAULT_DATA_TIMEOUT_S = 10.0
DEFAULT_VERIFY_TIMEOUT_S = 25.0
DEFAULT_RUN_TIMEOUT_S = 2.0
DEFAULT_ABORT_TIMEOUT_S = 2.0
MAX_DRAIN_MESSAGES = 64


class UpdatePlanError(ValueError):
    """Input cannot safely produce an update plan."""


class RequestError(ValueError):
    """A typed request is outside the flight-controller contract."""


class UploadError(RuntimeError):
    """A typed upload stopped fail-closed."""

    def __init__(self, message: str, *, stage: str = "", request: Any = None,
                 result: UpdateResult | None = None, uncertain: bool = False,
                 cleanup: UpdateResult | None = None,
                 cleanup_error: UploadError | None = None):
        super().__init__(message)
        self.stage = stage
        self.request = request
        self.result = result
        self.uncertain = uncertain
        self.cleanup = cleanup
        self.cleanup_error = cleanup_error

    def to_dict(self) -> dict[str, Any]:
        data: dict[str, Any] = {
            "error": str(self),
            "stage": self.stage,
            "uncertain": self.uncertain,
            "hardware_validated": False,
            "esc_bus_validated": False,
            "fc_transfer_validated": False,
            "fc_session_exit_supported": False,
            "normal_output_restored": False,
            "six_lock_acknowledgements_observed": False,
            "hello_enter_observed": False,
        }
        if self.result is not None:
            data["result"] = self.result.to_dict()
        if self.cleanup is not None:
            data["cleanup"] = self.cleanup.to_dict()
        if self.cleanup_error is not None:
            data["cleanup_error"] = str(self.cleanup_error)
        return data


class UploadTransportError(UploadError):
    """The MAVLink transport could not be opened or used."""


def command_name(command: int) -> str:
    return COMMAND_NAMES.get(command, "0x%02X" % command)


def request_label(request: SessionRequest | TransferRequest) -> str:
    if isinstance(request, TransferRequest) and request.command == TRANSFER_DATA:
        return "DATA:%d" % request.sequence
    return command_name(request.command)


def uid_to_bytes(uid: str | bytes) -> bytes:
    if isinstance(uid, (bytes, bytearray)):
        value = bytes(uid)
        if len(value) != 7 or not any(value):
            raise RequestError("UID must be seven nonzero bytes")
        return value
    if not isinstance(uid, str):
        raise RequestError("UID must be seven bytes of hexadecimal text")
    normalized = uid.replace(":", "").replace("-", "").upper()
    if len(normalized) != 14 or any(c not in "0123456789ABCDEF" for c in normalized):
        raise RequestError("UID must contain exactly seven bytes of hexadecimal text")
    value = bytes.fromhex(normalized)
    if not any(value):
        raise RequestError("UID must not be all zero")
    return value


def _require_int(name: str, value: Any, low: int, high: int) -> int:
    if not isinstance(value, int) or isinstance(value, bool) or not low <= value <= high:
        raise RequestError("%s must be an integer in %d..%d" % (name, low, high))
    return value


def validate_fc_device(device: int) -> int:
    if (not isinstance(device, int) or isinstance(device, bool) or
            device != LIVE_CONTROL_DEVICE):
        raise RequestError(
            "device must be SERIAL_CONTROL_SERIAL3 (%d), the product port "
            "configured with SerialProtocol_ESCBase; no other device enters "
            "the typed update path" % LIVE_CONTROL_DEVICE
        )
    return device


@dataclass(frozen=True)
class SessionRequest:
    """An 11-byte v2 BEGIN/ABORT session request."""

    command: int
    node: int
    uid: bytes

    def __post_init__(self) -> None:
        _require_int("command", self.command, 1, 7)
        if self.command not in SESSION_COMMANDS:
            raise RequestError(
                "session command must be BEGIN or ABORT; EXIT is refused by "
                "the v2 contract"
            )
        _require_int("node", self.node, 1, NODE_COUNT)
        object.__setattr__(self, "uid", uid_to_bytes(self.uid))

    def encode(self) -> bytes:
        return bytes((UPDATE_ENVELOPE_MAGIC, UPDATE_ENVELOPE_VERSION,
                      self.command, self.node)) + self.uid


@dataclass(frozen=True)
class TransferRequest:
    """A v2 ERASE/DATA/VERIFY/RUN typed request."""

    command: int
    node: int
    uid: bytes
    image_length: int = 0
    image_crc32: int = 0
    image_origin: int = 0
    image_abi: int = 0
    sequence: int = 0
    offset: int = 0
    chunk: bytes = b""

    def __post_init__(self) -> None:
        _require_int("command", self.command, 1, 7)
        if self.command not in TRANSFER_COMMANDS:
            raise RequestError("transfer command must be ERASE, DATA, VERIFY or RUN")
        _require_int("node", self.node, 1, NODE_COUNT)
        object.__setattr__(self, "uid", uid_to_bytes(self.uid))
        if not isinstance(self.chunk, (bytes, bytearray)):
            raise RequestError("chunk must be bytes")
        object.__setattr__(self, "chunk", bytes(self.chunk))

        if self.command == TRANSFER_ERASE:
            if self.sequence != 0 or self.offset != 0 or self.chunk:
                raise RequestError("ERASE carries only the image declaration")
            _require_int("image_length", self.image_length,
                         IMAGE_LENGTH_FLOOR, UPDATE_MAX_IMAGE_LENGTH)
            _require_int("image_crc32", self.image_crc32, 0, 0xFFFFFFFF)
            _require_int("image_origin", self.image_origin, 0, 0xFFFFFFFF)
            _require_int("image_abi", self.image_abi, 0, 0xFFFF)
            if self.image_origin != IMAGE_ORIGIN:
                raise RequestError(
                    "ERASE image origin must be the approved application "
                    "origin 0x%06X" % IMAGE_ORIGIN
                )
            if self.image_abi != IMAGE_ABI:
                raise RequestError(
                    "ERASE image ABI must be %d" % IMAGE_ABI
                )
        elif self.command == TRANSFER_DATA:
            if (self.image_length != 0 or self.image_crc32 != 0 or
                    self.image_origin != 0 or self.image_abi != 0):
                raise RequestError("DATA carries no image declaration")
            _require_int("sequence", self.sequence, 1, 0xFFFF)
            _require_int("offset", self.offset, 0, UPDATE_MAX_IMAGE_LENGTH - 1)
            _require_int("chunk_length", len(self.chunk), 1, UPDATE_MAX_CHUNK)
            if self.offset + len(self.chunk) > UPDATE_MAX_IMAGE_LENGTH:
                raise RequestError("DATA range exceeds the app image window")
        else:
            if (self.image_length != 0 or self.image_crc32 != 0 or
                    self.image_origin != 0 or self.image_abi != 0 or
                    self.sequence != 0 or self.offset != 0 or self.chunk):
                raise RequestError("%s carries no body" % command_name(self.command))

    def encode(self) -> bytes:
        payload = (bytes((UPDATE_ENVELOPE_MAGIC, UPDATE_ENVELOPE_VERSION,
                          self.command, self.node)) + self.uid)
        if self.command == TRANSFER_ERASE:
            return payload + struct.pack("<HIIH", self.image_length,
                                          self.image_crc32, self.image_origin,
                                          self.image_abi)
        if self.command == TRANSFER_DATA:
            return (payload + struct.pack("<H", self.sequence) +
                    self.offset.to_bytes(3, "little") +
                    bytes((len(self.chunk),)) + self.chunk)
        return payload


def parse_typed_request(payload: bytes) -> SessionRequest | TransferRequest | None:
    """Decode only the v2 request layouts, or return None."""
    data = bytes(payload)
    if (not UPDATE_REQUEST_HEADER_LEN <= len(data) <= UPDATE_TRANSFER_MAX_LEN or
            (data[0] | (data[1] << 8)) != UPDATE_REQUEST_WORD):
        return None
    command = data[2]
    node = data[3]
    uid = data[4:UPDATE_REQUEST_HEADER_LEN]
    body = data[UPDATE_REQUEST_HEADER_LEN:]
    try:
        if command in SESSION_COMMANDS:
            if body:
                return None
            return SessionRequest(command, node, uid)
        if command not in TRANSFER_COMMANDS:
            return None
        if command == TRANSFER_ERASE:
            if len(body) != UPDATE_TRANSFER_ERASE_LEN - UPDATE_REQUEST_HEADER_LEN:
                return None
            image_length, image_crc32, image_origin, image_abi = struct.unpack(
                "<HIIH", body)
            return TransferRequest(command, node, uid,
                                   image_length=image_length,
                                   image_crc32=image_crc32,
                                   image_origin=image_origin,
                                   image_abi=image_abi)
        if command == TRANSFER_DATA:
            if len(data) < UPDATE_TRANSFER_DATA_FIXED_LEN + 1:
                return None
            sequence = int.from_bytes(body[0:2], "little")
            offset = int.from_bytes(body[2:5], "little")
            chunk_len = body[5]
            chunk = body[6:]
            if chunk_len != len(chunk):
                return None
            return TransferRequest(command, node, uid, sequence=sequence,
                                   offset=offset, chunk=chunk)
        if body:
            return None
        return TransferRequest(command, node, uid)
    except (RequestError, struct.error):
        return None


def result_shape_for_request(request: SessionRequest | TransferRequest) -> tuple[int, int, int]:
    """Return the exact (sequence, offset, length) a result must echo."""
    if isinstance(request, SessionRequest):
        return 0, 0, 0
    if request.command == TRANSFER_ERASE:
        return 0, 0, request.image_length
    if request.command == TRANSFER_DATA:
        return request.sequence, request.offset, len(request.chunk)
    return 0, 0, 0


@dataclass(frozen=True)
class UpdateResult:
    """A decoded 0x02E2 FC result: the 20-byte v2 body plus esc_series."""

    command: int
    node: int
    uid: bytes
    status: int
    sequence: int
    offset: int
    length: int
    esc_status: int
    esc_series: int

    @property
    def status_name(self) -> str:
        return RESULT_STATUS_NAMES.get(self.status, "0x%02X" % self.status)

    @property
    def is_terminal(self) -> bool:
        return self.status in RESULT_TERMINAL_STATUSES

    def matches(self, request: SessionRequest | TransferRequest) -> bool:
        sequence, offset, length = result_shape_for_request(request)
        return (self.command == request.command and
                self.node == request.node and
                self.uid == request.uid and
                self.sequence == sequence and
                self.offset == offset and
                self.length == length)

    def to_dict(self) -> dict[str, Any]:
        return {
            "command": command_name(self.command),
            "node": self.node,
            "uid": self.uid.hex().upper(),
            "status": self.status_name,
            "sequence": self.sequence,
            "offset": self.offset,
            "length": self.length,
            "esc_status": "0x%02X" % self.esc_status,
            "esc_series": self.esc_series,
        }


@dataclass(frozen=True)
class SerialControlMessage:
    """A received MAVLink SERIAL_CONTROL message, without transport state."""

    device: int
    flags: int
    baudrate: int
    timeout: int
    count: int
    data: bytes
    source_system: int | None = None
    source_component: int | None = None


class SerialControlTransport(Protocol):
    """The only transport seam.  Tests inject a fake; nothing here opens a port."""

    def send(self, device: int, payload: bytes) -> None:
        ...

    def receive(self, timeout_s: float) -> SerialControlMessage | None:
        ...

    def close(self) -> None:
        ...


def parse_result_reply(message: SerialControlMessage, device: int,
                       expected_source: tuple[int, int] | None = None) -> UpdateResult | None:
    """Accept only a v2 reply-flagged, echoed-device, exact-length result."""
    data = result_envelope_body(message, device, expected_source)
    if data is None or (data[0] | (data[1] << 8)) != UPDATE_RESULT_WORD:
        return None
    command = data[2]
    node = data[3]
    uid = data[4:11]
    status = data[11]
    if command not in COMMAND_NAMES or not 1 <= node <= NODE_COUNT or not any(uid):
        return None
    if status not in RESULT_STATUS_NAMES:
        return None
    return UpdateResult(
        command=command,
        node=node,
        uid=uid,
        status=status,
        sequence=int.from_bytes(data[12:14], "little"),
        offset=int.from_bytes(data[14:17], "little"),
        length=int.from_bytes(data[17:19], "little"),
        esc_status=data[19],
        esc_series=data[UPDATE_RESULT_BODY_LEN] if len(data) > UPDATE_RESULT_BODY_LEN else 0,
    )


def result_envelope_body(message: SerialControlMessage, device: int,
                          expected_source: tuple[int, int] | None = None) -> bytes | None:
    """Return the result body for a matching reply envelope."""
    if not isinstance(message, SerialControlMessage):
        return None
    if message.device != device or message.flags != SERIAL_CONTROL_FLAG_REPLY:
        return None
    if message.baudrate != 0 or message.timeout != 0:
        return None
    if message.count not in (UPDATE_RESULT_BODY_LEN, UPDATE_RESULT_LEN):
        return None
    if expected_source is not None:
        if message.source_system is None or message.source_component is None:
            return None
        if (message.source_system, message.source_component) != expected_source:
            return None
    data = bytes(message.data)
    if (len(data) not in (UPDATE_RESULT_BODY_LEN, UPDATE_RESULT_LEN) or
            data[0] != UPDATE_RESULT_MAGIC):
        return None
    return data


def result_envelope_version(message: SerialControlMessage, device: int,
                            expected_source: tuple[int, int] | None = None) -> int | None:
    """Return a matching reply's protocol version, or None if the envelope is foreign."""
    data = result_envelope_body(message, device, expected_source)
    return None if data is None else data[1]


@dataclass(frozen=True)
class ResultTimeouts:
    begin: float = DEFAULT_BEGIN_TIMEOUT_S
    erase: float = DEFAULT_ERASE_TIMEOUT_S
    data: float = DEFAULT_DATA_TIMEOUT_S
    verify: float = DEFAULT_VERIFY_TIMEOUT_S
    run: float = DEFAULT_RUN_TIMEOUT_S
    abort: float = DEFAULT_ABORT_TIMEOUT_S

    def for_request(self, request: SessionRequest | TransferRequest) -> float:
        if isinstance(request, SessionRequest):
            return self.begin if request.command == SESSION_BEGIN else self.abort
        return {
            TRANSFER_ERASE: self.erase,
            TRANSFER_DATA: self.data,
            TRANSFER_VERIFY: self.verify,
            TRANSFER_RUN: self.run,
        }[request.command]


def validate_target_entry(target: dict[str, Any]) -> tuple[int, bytes]:
    """Reuse the registry's label/motor/node mapping for a direct upload call."""
    try:
        label = target["service_label"]
        motor = target["pictured_motor"]
        node = target["node"]
        uid = target["uid"]
        firmware_track = target["firmware_track"]
    except (KeyError, TypeError) as exc:
        raise RequestError("target entry lacks identity or Node mapping") from exc
    _require_int("service_label", label, 1, NODE_COUNT)
    _require_int("pictured_motor", motor, 1, NODE_COUNT)
    _require_int("node", node, 1, NODE_COUNT)
    if LABEL_TO_MOTOR[label] != motor:
        raise RequestError("service label does not match pictured-motor order")
    if node != motor:
        raise RequestError("ESC Bus Node must remain the pictured motor number")
    if not isinstance(firmware_track, str) or not firmware_track.strip():
        raise RequestError("firmware_track must be non-empty")
    return node, uid_to_bytes(uid)


@dataclass(frozen=True)
class ImageDeclaration:
    """The origin and image ABI read from a validated ABIR identity record."""

    origin: int
    image_abi: int


def image_declaration(image_bytes: bytes) -> ImageDeclaration:
    """Read the 16-byte ABIR format-1 record at image offset 0x200.

    The record is part of the validated image bytes, never a CLI value or a
    host constant: ``origin`` and ``image_abi`` are returned from it and are
    then passed to ERASE unchanged.  The record magic, format, reserved byte,
    origin, image ABI and CRC32 are all exact; any mismatch is refused rather
    than reinterpreted.
    """
    data = bytes(image_bytes)
    if len(data) < IMAGE_LENGTH_FLOOR:
        raise UpdatePlanError(
            "image length %d is below the 0x%X identity floor"
            % (len(data), IMAGE_LENGTH_FLOOR)
        )
    if len(data) > UPDATE_MAX_IMAGE_LENGTH:
        raise UpdatePlanError(
            "image length %d exceeds 0x%X" % (len(data), UPDATE_MAX_IMAGE_LENGTH)
        )
    record = data[IDENTITY_OFFSET:IDENTITY_OFFSET + IDENTITY_RECORD_LEN]
    magic, record_format, reserved, image_abi, origin = struct.unpack(
        "<IBBHI", record[:IDENTITY_CRC_END])
    record_crc = int.from_bytes(record[IDENTITY_CRC_END:IDENTITY_RECORD_LEN],
                                "little")
    if magic != IDENTITY_MAGIC:
        raise UpdatePlanError(
            "identity record magic is 0x%08X, expected 0x%08X (ABIR)"
            % (magic, IDENTITY_MAGIC)
        )
    if record_format != IDENTITY_FORMAT:
        raise UpdatePlanError(
            "identity record format is %d, expected %d"
            % (record_format, IDENTITY_FORMAT)
        )
    if reserved != 0:
        raise UpdatePlanError(
            "identity record reserved byte is 0x%02X, expected zero" % reserved
        )
    if image_abi != IMAGE_ABI:
        raise UpdatePlanError(
            "identity record image ABI is %d, expected %d" % (image_abi, IMAGE_ABI)
        )
    if origin != IMAGE_ORIGIN:
        raise UpdatePlanError(
            "identity record origin is 0x%06X, expected 0x%06X"
            % (origin, IMAGE_ORIGIN)
        )
    expected_crc = binascii.crc32(record[:IDENTITY_CRC_END]) & 0xFFFFFFFF
    if record_crc != expected_crc:
        raise UpdatePlanError(
            "identity record CRC32 is 0x%08X, expected 0x%08X"
            % (record_crc, expected_crc)
        )
    return ImageDeclaration(origin=origin, image_abi=image_abi)


def build_typed_request_plan(image_bytes: bytes, node: int, uid: str | bytes) -> tuple[SessionRequest | TransferRequest, ...]:
    """The complete v2 typed request order; no LOCK/HELLO/ENTER is sent by the host."""
    data = bytes(image_bytes)
    declaration = image_declaration(data)
    node = _require_int("node", node, 1, NODE_COUNT)
    uid_bytes = uid_to_bytes(uid)
    crc32 = binascii.crc32(data) & 0xFFFFFFFF
    requests: list[SessionRequest | TransferRequest] = [
        SessionRequest(SESSION_BEGIN, node, uid_bytes),
        TransferRequest(TRANSFER_ERASE, node, uid_bytes,
                        image_length=len(data), image_crc32=crc32,
                        image_origin=declaration.origin,
                        image_abi=declaration.image_abi),
    ]
    for sequence, offset in enumerate(range(0, len(data), UPDATE_MAX_CHUNK), start=1):
        requests.append(TransferRequest(
            TRANSFER_DATA, node, uid_bytes, sequence=sequence,
            offset=offset, chunk=data[offset:offset + UPDATE_MAX_CHUNK],
        ))
    requests.extend((
        TransferRequest(TRANSFER_VERIFY, node, uid_bytes),
        TransferRequest(TRANSFER_RUN, node, uid_bytes),
    ))
    return tuple(requests)


def _request_report_row(request: SessionRequest | TransferRequest) -> dict[str, Any]:
    if isinstance(request, SessionRequest):
        return {"command": command_name(request.command),
                "wire_length": len(request.encode())}
    if request.command == TRANSFER_ERASE:
        length = request.image_length
    elif request.command == TRANSFER_DATA:
        length = len(request.chunk)
    else:
        length = 0
    return {
        "command": command_name(request.command),
        "wire_length": len(request.encode()),
        "sequence": request.sequence,
        "offset": request.offset,
        "length": length,
    }


@dataclass(frozen=True)
class UploadReport:
    uid: str
    node: int
    service_label: int
    pictured_motor: int
    firmware_track: str
    image_sha256: str
    image_length: int
    image_crc32: int
    image_origin: int
    image_abi: int
    entry_address: int
    sent_requests: tuple[dict[str, Any], ...]
    completed_commands: tuple[str, ...]
    ignored_replies: int
    transport_mode: str

    def to_dict(self) -> dict[str, Any]:
        return {
            "mode": "live-typed-serial-control",
            "transport_mode": self.transport_mode,
            "hardware_validated": False,
            "esc_bus_validated": False,
            "fc_transfer_validated": False,
            "uid": self.uid,
            "service_label": self.service_label,
            "pictured_motor": self.pictured_motor,
            "node": self.node,
            "firmware_track": self.firmware_track,
            "image_sha256": self.image_sha256,
            "image_length": self.image_length,
            "image_crc32": "%08X" % self.image_crc32,
            "image_origin": self.image_origin,
            "image_abi": self.image_abi,
            # Kept for existing dry-run/report consumers; same validated value.
            "boot_abi": self.image_abi,
            "reset_entry": self.entry_address,
            "sent_requests": list(self.sent_requests),
            "completed_commands": list(self.completed_commands),
            "ignored_replies": self.ignored_replies,
            "result": "FC_REPORTED_RUN_COMPLETED_NOT_HARDWARE_VALIDATED",
            "fc_session_exit_supported": False,
            "normal_output_restored": False,
            "six_lock_acknowledgements_observed": False,
            "hello_enter_observed": False,
            "limitations": [
                "Software-only: no physical ESC Bus, flight-controller "
                "SERIAL_CONTROL transfer, or ESC-side update path has been validated.",
                "The flight controller locks all six nodes and then performs HELLO "
                "and ENTER for the target node internally after BEGIN is admitted; "
                "this client only observes the bounded BEGIN result and cannot "
                "verify those individual acknowledgements.",
                "The v2 update path refuses EXIT pending proven all-node recovery; "
                "after RUN COMPLETED, output remains blocked until an external "
                "restart/recovery.",
                "The result contract carries no host request nonce; matching uses exact "
                "command/node/UID/sequence/offset/length and requires QUEUED before a "
                "terminal accepted result. Stale same-shape events remain a bounded "
                "residual risk.",
                "MAVLink SERIAL_CONTROL is not cryptographic authentication; use a "
                "trusted GCS link.",
            ],
        }


class UpdateUploader:
    """Send one typed update plan and never replay a destructive request."""

    def __init__(self, transport: SerialControlTransport, device: int, *,
                 timeouts: ResultTimeouts | None = None,
                 clock: Callable[[], float] | None = None,
                 expected_source: tuple[int, int] | None = None,
                 transport_mode: str = "injected",
                 progress: Callable[[str], None] | None = None):
        self._transport = transport
        self._device = validate_fc_device(device)
        self._timeouts = timeouts or ResultTimeouts()
        self._clock = clock if clock is not None else time.monotonic
        self._expected_source = expected_source
        self._transport_mode = transport_mode
        self._progress = progress
        self._node = 0
        self._uid = b""
        self._attempted = False
        self._sent: list[SessionRequest | TransferRequest] = []
        self._completed: list[str] = []
        self._ignored_replies = 0

    def upload(self, image: Any, target: dict[str, Any]) -> UploadReport:
        node, uid = validate_target_entry(target)
        data = bytes(image.image_bytes)
        raw_sha256 = getattr(image, "raw_sha256", None)
        if (not isinstance(raw_sha256, str) or len(raw_sha256) != 64 or
                any(c not in "0123456789abcdefABCDEF" for c in raw_sha256)):
            raise RequestError("validated image must carry a 64-character raw_sha256")
        entry_address = getattr(image, "entry_address", None)
        if not isinstance(entry_address, int) or isinstance(entry_address, bool):
            raise RequestError("validated image must carry an entry_address")

        plan = build_typed_request_plan(data, node, uid)
        erase = plan[1]
        self._node = node
        self._uid = uid
        self._attempted = False
        self._sent = []
        self._completed = []
        self._ignored_replies = 0

        try:
            begin = plan[0]
            self._require_completed(begin, self._send_typed(begin, self._timeouts.for_request(begin)))
            for request in plan[1:]:
                result = self._send_typed(request, self._timeouts.for_request(request))
                self._require_completed(request, result)
        except UploadError as error:
            self._abort_after_failure(error)
            raise

        return UploadReport(
            uid=uid.hex().upper(),
            node=node,
            service_label=int(target["service_label"]),
            pictured_motor=int(target["pictured_motor"]),
            firmware_track=str(target["firmware_track"]),
            image_sha256=raw_sha256,
            image_length=len(data),
            image_crc32=binascii.crc32(data) & 0xFFFFFFFF,
            image_origin=erase.image_origin,
            image_abi=erase.image_abi,
            entry_address=entry_address,
            sent_requests=tuple(_request_report_row(request) for request in self._sent),
            completed_commands=tuple(self._completed),
            ignored_replies=self._ignored_replies,
            transport_mode=self._transport_mode,
        )

    def _require_completed(self, request: SessionRequest | TransferRequest,
                           result: UpdateResult) -> None:
        label = request_label(request)
        if result.status != RESULT_COMPLETED:
            raise UploadError(
                "%s returned %s" % (label, result.status_name),
                stage=label, request=request, result=result,
            )
        self._completed.append(label)
        if self._progress is not None:
            self._progress("completed %s" % label)

    def _send_typed(self, request: SessionRequest | TransferRequest,
                    timeout_s: float) -> UpdateResult:
        label = request_label(request)
        self._drain_stale()
        payload = request.encode()
        if parse_typed_request(payload) != request:
            raise UploadError("request is not the typed FC SERIAL_CONTROL contract",
                              stage=label, request=request)
        self._attempted = True
        try:
            self._transport.send(self._device, payload)
        except Exception as exc:
            raise UploadError(
                "transport send failed for %s: %s" % (label, exc),
                stage=label, request=request, uncertain=True,
            ) from exc
        self._sent.append(request)
        return self._wait_terminal(request, timeout_s)

    def _wait_terminal(self, request: SessionRequest | TransferRequest,
                       timeout_s: float) -> UpdateResult:
        label = request_label(request)
        deadline = self._clock() + timeout_s
        seen_queued = False
        while True:
            remaining = deadline - self._clock()
            if remaining <= 0:
                raise UploadError(
                    "no terminal %s result within %.3fs" % (label, timeout_s),
                    stage=label, request=request, uncertain=True,
                )
            try:
                before_receive = self._clock()
                message = self._transport.receive(remaining)
            except Exception as exc:
                raise UploadError(
                    "transport receive failed for %s: %s" % (label, exc),
                    stage=label, request=request, uncertain=True,
                ) from exc
            if message is None:
                if self._clock() == before_receive:
                    raise UploadError(
                        "transport receive returned without waiting; "
                        "the %s deadline cannot advance" % label,
                        stage=label, request=request, uncertain=True,
                    )
                continue
            result = parse_result_reply(message, self._device, self._expected_source)
            if result is None or not result.matches(request):
                version = result_envelope_version(
                    message, self._device, self._expected_source)
                if version is not None and version != UPDATE_ENVELOPE_VERSION:
                    # A v1 result is not an answer to any v2 request.  Stop
                    # before ERASE; never downgrade, ignore, or replay.
                    raise UploadError(
                        "%s result uses protocol version 0x%02X, expected 0x%02X"
                        % (label, version, UPDATE_ENVELOPE_VERSION),
                        stage=label, request=request, uncertain=True,
                    )
                # Foreign, malformed, stale or mismatched: never an answer to
                # this request.  It is ignored, not converted into success.
                self._ignored_replies += 1
                continue
            if result.status == RESULT_QUEUED:
                # An admitted request, never durable completion.
                seen_queued = True
                continue
            if result.status == RESULT_REJECTED:
                return result
            if not seen_queued:
                # The FC emits QUEUED before the terminal event for an accepted
                # request.  A terminal without that precursor can only be a
                # stale event from an earlier queue, so it is not trusted.
                self._ignored_replies += 1
                continue
            if result.status == RESULT_COMPLETED:
                expected_esc_status = EXPECTED_COMPLETION_ESC_STATUS.get(request.command)
                if (expected_esc_status is not None and
                        result.esc_status != expected_esc_status):
                    raise UploadError(
                        "%s COMPLETED with ESC status 0x%02X, expected 0x%02X"
                        % (label, result.esc_status, expected_esc_status),
                        stage=label, request=request, result=result, uncertain=True,
                    )
            return result

    def _drain_stale(self) -> None:
        for _ in range(MAX_DRAIN_MESSAGES):
            try:
                message = self._transport.receive(0.0)
            except Exception as exc:
                raise UploadError("transport receive failed while draining replies: %s" % exc,
                                  stage="DRAIN") from exc
            if message is None:
                return
            self._ignored_replies += 1

    def _abort_after_failure(self, error: UploadError) -> None:
        if not self._attempted:
            return
        if (error.result is not None and
                error.result.status in (RESULT_FAILED, RESULT_TIMEOUT, RESULT_ABORTED)):
            # The FC already starts its bounded ABORT on those terminal results.
            return
        request = SessionRequest(SESSION_ABORT, self._node, self._uid)
        try:
            error.cleanup = self._send_typed(request, self._timeouts.abort)
        except UploadError as cleanup_error:
            error.cleanup_error = cleanup_error


class MavlinkSerialControlLink:
    """MAVLink adapter used only by the explicit live entry point.

    ``mav`` is the ``mavfile`` returned by ``mavutil.mavlink_connection()``.
    Its ``recv_match()`` and ``target_system``/``target_component`` live on the
    mavfile, while outgoing messages are built by ``mavfile.mav``.
    """

    def __init__(self, mav: Any, source_system: int, source_component: int,
                 target_system: int, target_component: int,
                 request_parser: Callable[[bytes], Any] | None = None):
        self._mav = mav
        # The declared v2 request contract this link may carry.  The update
        # client keeps the update parser; the provisioning CLI injects its own
        # so every payload still parses as one exact typed request.
        self._request_parser = request_parser or parse_typed_request
        self.source_system = source_system
        self.source_component = source_component
        self.target_system = target_system
        self.target_component = target_component
        self._mav.target_system = target_system
        self._mav.target_component = target_component

    def send(self, device: int, payload: bytes) -> None:
        validate_fc_device(device)
        data = bytes(payload)
        if not 1 <= len(data) <= SERIAL_CONTROL_MAX_DATA:
            raise ValueError("SERIAL_CONTROL payload length must be 1..70")
        if self._request_parser(data) is None:
            raise ValueError("only a typed FC SERIAL_CONTROL request contract may be sent")
        # SERIAL_CONTROL.data is a fixed 70-byte MAVLink array; pymavlink's
        # encoder indexes all 70 entries even when count is smaller.
        wire_data = data + bytes(SERIAL_CONTROL_MAX_DATA - len(data))
        self._mav.mav.serial_control_send(
            int(device), 0, 0, 0, len(data), list(wire_data))

    def receive(self, timeout_s: float) -> SerialControlMessage | None:
        blocking = timeout_s > 0
        message = self._mav.recv_match(
            type="SERIAL_CONTROL",
            blocking=blocking,
            timeout=timeout_s if blocking else None,
        )
        if message is None:
            return None
        count = int(message.count)
        raw = bytes(message.data)
        data = raw[:count] if 0 <= count <= len(raw) else raw
        source_system = (message.get_srcSystem()
                         if hasattr(message, "get_srcSystem") else None)
        source_component = (message.get_srcComponent()
                            if hasattr(message, "get_srcComponent") else None)
        return SerialControlMessage(
            device=int(message.device),
            flags=int(message.flags),
            baudrate=int(message.baudrate),
            timeout=int(message.timeout),
            count=count,
            data=data,
            source_system=source_system,
            source_component=source_component,
        )

    def close(self) -> None:
        try:
            self._mav.close()
        except Exception:
            pass


def param_id_text(value: Any) -> str:
    """Decode a MAVLink char[16] parameter id, trimming at the first NUL.

    pymavlink normally exposes ``PARAM_VALUE.param_id`` as ``str``; injected
    transports and older decoders may hand back the raw bytes or a byte list.
    A non-ASCII id cannot name an ArduPilot parameter, so it decodes to ``""``.
    """
    if isinstance(value, str):
        text = value
    elif isinstance(value, (bytes, bytearray, list, tuple)):
        try:
            text = bytes(value).split(b"\x00", 1)[0].decode("ascii")
        except (TypeError, ValueError, UnicodeDecodeError):
            return ""
    else:
        return ""
    return text.split("\x00", 1)[0]


def param_value_is_escbase_protocol(value: Any) -> bool:
    """True only for the numeric value 52 (SerialProtocol_ESCBase)."""
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return False
    return value == SERIAL_PROTOCOL_ESCBASE


def _require_serial3_protocol(connection: Any, target_system: int,
                              target_component: int,
                              timeout_s: float = DEFAULT_PARAM_TIMEOUT_S) -> None:
    """Read SERIAL3_PROTOCOL on the live link and require value 52.

    This runs after the FC heartbeat resolves the target and before the first
    SERIAL_CONTROL request.  A missing, foreign, non-numeric or non-52
    PARAM_VALUE fails closed; the caller closes the link and sends nothing.
    """
    if timeout_s <= 0:
        raise UploadTransportError("parameter preflight timeout must be positive")
    try:
        connection.mav.param_request_read_send(
            target_system, target_component, SERIAL3_PROTOCOL_PARAM_ID, -1)
    except Exception as exc:
        raise UploadTransportError(
            "cannot request SERIAL3_PROTOCOL: %s" % exc,
            stage="PARAM_PREFLIGHT") from exc

    param_name = SERIAL3_PROTOCOL_PARAM_ID.decode("ascii")
    deadline = time.monotonic() + timeout_s
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise UploadTransportError(
                "%s was not confirmed as %d (%s) within %.1fs"
                % (param_name, SERIAL_PROTOCOL_ESCBASE, "SerialProtocol_ESCBase",
                   timeout_s),
                stage="PARAM_PREFLIGHT")
        message = connection.recv_match(
            type="PARAM_VALUE", blocking=True, timeout=remaining)
        if message is None:
            raise UploadTransportError(
                "no %s PARAM_VALUE from the target FC within %.1fs"
                % (param_name, timeout_s),
                stage="PARAM_PREFLIGHT")
        source_system = (message.get_srcSystem()
                         if hasattr(message, "get_srcSystem") else None)
        source_component = (message.get_srcComponent()
                            if hasattr(message, "get_srcComponent") else None)
        if (source_system, source_component) != (target_system, target_component):
            raise UploadTransportError(
                "%s PARAM_VALUE came from %s/%s, expected target FC %d/%d"
                % (param_name, source_system, source_component,
                   target_system, target_component),
                stage="PARAM_PREFLIGHT")
        if param_id_text(getattr(message, "param_id", None)) != param_name:
            continue
        value = getattr(message, "param_value", None)
        if not param_value_is_escbase_protocol(value):
            raise UploadTransportError(
                "%s is %r, expected the numeric value %d (SerialProtocol_ESCBase)"
                % (param_name, value, SERIAL_PROTOCOL_ESCBASE),
                stage="PARAM_PREFLIGHT")
        return


def open_mavlink_link(connect: str, *, source_system: int = 255,
                      source_component: int = 190,
                      target_system: int | None = None,
                      target_component: int = 1,
                      heartbeat_timeout_s: float = 10.0,
                      request_parser: Callable[[bytes], Any] | None = None) -> MavlinkSerialControlLink:
    """Open a real MAVLink connection.  Only the explicit live entry points call this.

    ``request_parser`` selects the typed request contract the returned link
    will accept; it defaults to the update contract.
    """
    try:
        from pymavlink import mavutil
    except ImportError as exc:
        raise UploadTransportError(
            "pymavlink is required for --live; install "
            "tools/escupdate/requirements-live.txt"
        ) from exc

    if heartbeat_timeout_s <= 0:
        raise UploadTransportError("heartbeat timeout must be positive")
    try:
        connection = mavutil.mavlink_connection(
            connect,
            source_system=source_system,
            source_component=source_component,
        )
    except Exception as exc:
        raise UploadTransportError("cannot open MAVLink connection: %s" % exc) from exc
    try:
        deadline = time.monotonic() + heartbeat_timeout_s
        heartbeat = None
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise UploadTransportError(
                    "no matching FC heartbeat within %.1fs" % heartbeat_timeout_s
                )
            # The console behind this link is sparse (about one frame per
            # second, and the first seconds after the port opens often carry
            # nothing at all), so a single bounded recv that comes back empty is
            # not evidence that no flight controller is there.  Keep asking until
            # the caller's own deadline expires.
            candidate = connection.recv_match(type="HEARTBEAT", blocking=True,
                                              timeout=min(remaining, 2.0))
            if candidate is None:
                continue
            if target_system is not None and candidate.get_srcSystem() != target_system:
                continue
            if target_component is not None and candidate.get_srcComponent() != target_component:
                continue
            heartbeat = candidate
            break
        if target_system is None:
            target_system = heartbeat.get_srcSystem()
        if target_system == 0 or target_component == 0:
            raise UploadTransportError("FC target system/component must be nonzero")
        connection.target_system = target_system
        connection.target_component = target_component
        _require_serial3_protocol(connection, target_system, target_component)
        return MavlinkSerialControlLink(
            connection, source_system, source_component,
            int(target_system), int(target_component),
            request_parser=request_parser,
        )
    except UploadTransportError:
        try:
            connection.close()
        except Exception:
            pass
        raise
    except Exception as exc:
        try:
            connection.close()
        except Exception:
            pass
        raise UploadTransportError("MAVLink link failed: %s" % exc) from exc


def run_live_upload(*, image_path: str | Path, registry_path: str | Path,
                    connect: str, device: int,
                    uid: str | None = None, node: int | None = None,
                    expected_sha256: str | None = None,
                    source_system: int = 255, source_component: int = 190,
                    target_system: int | None = None, target_component: int = 1,
                    heartbeat_timeout_s: float = 10.0,
                    timeouts: ResultTimeouts | None = None,
                    progress: Callable[[str], None] | None = None) -> UploadReport:
    """Validate inputs before opening the explicit live MAVLink transport."""
    validate_fc_device(device)
    registry = load_registry(registry_path)
    target = select_target_entry(registry, uid=uid, node=node)
    image = validate_image(image_path, expected_sha256)
    link = open_mavlink_link(
        connect,
        source_system=source_system,
        source_component=source_component,
        target_system=target_system,
        target_component=target_component,
        heartbeat_timeout_s=heartbeat_timeout_s,
    )
    try:
        # Replies come from the addressed FC, so they carry the target
        # system/component.  ``link.source_system``/``link.source_component``
        # are this GCS's own local IDs and never match a reply.
        client = UpdateUploader(
            link, device,
            timeouts=timeouts or ResultTimeouts(),
            expected_source=(link.target_system, link.target_component),
            transport_mode="mavlink-live",
            progress=progress,
        )
        return client.upload(image, target)
    finally:
        link.close()


def _load_image_manifest():
    module_path = Path(__file__).resolve().parents[2] / "firmware/DirectApp/tools/image_manifest.py"
    spec = importlib.util.spec_from_file_location("image_manifest", module_path)
    if spec is None or spec.loader is None:
        raise UpdatePlanError("cannot load the shared BootApp HEX validator")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def load_registry(path: str | Path) -> dict[str, Any]:
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise UpdatePlanError("cannot read UID registry: %s" % exc) from exc
    if not isinstance(data, dict) or data.get("version") != 1 or not isinstance(data.get("entries"), list):
        raise UpdatePlanError("registry must contain version=1 and an entries array")

    seen_uid: set[str] = set()
    seen_node: set[int] = set()
    for index, entry in enumerate(data["entries"]):
        if not isinstance(entry, dict):
            raise UpdatePlanError("registry entry %d must be an object" % index)
        required = {"uid", "service_label", "pictured_motor", "node", "firmware_track", "isp_provenance"}
        if not required.issubset(entry):
            raise UpdatePlanError("registry entry %d is missing required identity/provenance fields" % index)
        uid = entry["uid"]
        if not isinstance(uid, str) or len(uid) != 14 or any(c not in "0123456789abcdefABCDEF" for c in uid):
            raise UpdatePlanError("registry entry %d UID must be exactly seven bytes of hex" % index)
        uid = uid.upper()
        if uid in seen_uid:
            raise UpdatePlanError("duplicate UID in registry")
        seen_uid.add(uid)
        label, motor, node = (entry["service_label"], entry["pictured_motor"], entry["node"])
        if not all(isinstance(v, int) and not isinstance(v, bool) and 1 <= v <= NODE_COUNT for v in (label, motor, node)):
            raise UpdatePlanError("label, pictured motor, and Node must be integers 1..6")
        if LABEL_TO_MOTOR[label] != motor:
            raise UpdatePlanError("service label does not match pictured-motor order")
        if node != motor:
            raise UpdatePlanError("ESC Bus Node must remain the pictured motor number")
        if node in seen_node:
            raise UpdatePlanError("duplicate Node in registry")
        seen_node.add(node)
        if not isinstance(entry["firmware_track"], str) or not entry["firmware_track"].strip():
            raise UpdatePlanError("firmware_track must be non-empty")
        if not isinstance(entry["isp_provenance"], str) or not entry["isp_provenance"].strip():
            raise UpdatePlanError("manual ISP provenance must be recorded")
        entry["uid"] = uid
    return data


def select_target(registry: dict[str, Any], uid: str) -> dict[str, Any]:
    normalized = uid.replace(":", "").replace("-", "").upper()
    if len(normalized) != 14 or any(c not in "0123456789ABCDEF" for c in normalized):
        raise UpdatePlanError("target UID must contain exactly seven bytes")
    matches = [entry for entry in registry["entries"] if entry["uid"] == normalized]
    if len(matches) != 1:
        raise UpdatePlanError("UID must identify exactly one registry entry")
    return matches[0]


def select_target_node(registry: dict[str, Any], node: int) -> dict[str, Any]:
    """Resolve the one registry entry that already carries this ESC Bus Node."""
    if not isinstance(node, int) or isinstance(node, bool) or not 1 <= node <= NODE_COUNT:
        raise UpdatePlanError("target Node must be an integer in 1..%d" % NODE_COUNT)
    matches = [entry for entry in registry["entries"] if entry["node"] == node]
    if len(matches) != 1:
        raise UpdatePlanError("Node must identify exactly one registry entry")
    return matches[0]


def select_target_entry(registry: dict[str, Any], *, uid: str | None = None,
                        node: int | None = None) -> dict[str, Any]:
    """Exactly one of UID or Node selects the registry target."""
    if (uid is None) == (node is None):
        raise UpdatePlanError("exactly one of UID or Node must select the target")
    if uid is not None:
        return select_target(registry, uid)
    return select_target_node(registry, node)


def validate_image(path: str | Path, expected_sha256: str | None = None):
    manifest = _load_image_manifest()
    try:
        image = manifest.validate_bootapp_hex(
            path,
            expected_sha256=expected_sha256,
            required_explicit=(manifest.APP_ORIGIN + IDENTITY_OFFSET,
                               IDENTITY_RECORD_LEN),
        )
    except (OSError, ValueError) as exc:
        raise UpdatePlanError("BootApp HEX rejected: %s" % exc) from exc
    if not IMAGE_LENGTH_FLOOR <= len(image.image_bytes) <= UPDATE_MAX_IMAGE_LENGTH:
        raise UpdatePlanError(
            "BootApp image length %d is outside 0x%X..0x%X"
            % (len(image.image_bytes), IMAGE_LENGTH_FLOOR, UPDATE_MAX_IMAGE_LENGTH)
        )
    declaration = image_declaration(image.image_bytes)
    if declaration.origin != manifest.APP_ORIGIN:
        raise UpdatePlanError(
            "identity record origin 0x%06X does not match the BootApp window "
            "origin 0x%06X" % (declaration.origin, manifest.APP_ORIGIN)
        )
    return image


def make_dry_run(image_path: str | Path, registry_path: str | Path,
                 uid: str | None = None,
                 expected_sha256: str | None = None,
                 node: int | None = None) -> dict[str, Any]:
    registry = load_registry(registry_path)
    target = select_target_entry(registry, uid=uid, node=node)
    image = validate_image(image_path, expected_sha256)
    declaration = image_declaration(image.image_bytes)
    image_hash = hashlib.sha256(Path(image_path).read_bytes()).hexdigest()
    actions = []
    for node in range(1, NODE_COUNT + 1):
        actions.append({"command": "MAINT_LOCK", "node": node, "attempts": MAX_ATTEMPTS,
                        "timeout_ms": REPLY_TIMEOUT_MS})
    actions.extend([
        {"command": "MAINT_HELLO", "node": target["node"], "uid": target["uid"],
         "attempts": MAX_ATTEMPTS, "timeout_ms": REPLY_TIMEOUT_MS},
        {"command": "MAINT_ENTER", "node": target["node"], "uid": target["uid"],
         "nonce": "generated-by-authorized-FC-session", "attempts": MAX_ATTEMPTS,
         "timeout_ms": REPLY_TIMEOUT_MS},
        {"command": "MAINT_ERASE", "node": target["node"],
         "image_length": len(image.image_bytes),
         "image_crc32": "%08X" % (binascii.crc32(image.image_bytes) & 0xFFFFFFFF),
         "image_origin": declaration.origin,
         "image_abi": declaration.image_abi,
         "attempts": MAX_ATTEMPTS, "timeout_ms": REPLY_TIMEOUT_MS},
    ])
    for sequence, offset in enumerate(range(0, len(image.image_bytes), UPDATE_MAX_CHUNK), start=1):
        chunk = image.image_bytes[offset:offset + UPDATE_MAX_CHUNK]
        actions.append({"command": "MAINT_DATA", "node": target["node"],
                        "sequence": sequence, "offset": offset,
                        "chunk_length": len(chunk),
                        "attempts": DATA_ATTEMPTS,
                        "timeout_ms": DATA_REPLY_TIMEOUT_MS})
    actions.extend([
        {"command": "MAINT_VERIFY", "node": target["node"],
         "success_status": "VERIFIED", "attempts": MAX_ATTEMPTS,
         "timeout_ms": REPLY_TIMEOUT_MS},
        {"command": "MAINT_RUN", "node": target["node"],
         "success_status": "COMMITTED", "attempts": MAX_ATTEMPTS,
         "timeout_ms": REPLY_TIMEOUT_MS},
        {"command": "MAINT_ABORT_ON_ANY_ERROR", "node": target["node"],
         "output_policy": "remain-zero-and-locked"},
    ])
    return {
        "mode": "dry-run",
        "transport_opened": False,
        "isp_called": False,
        "uid": target["uid"],
        "service_label": target["service_label"],
        "pictured_motor": target["pictured_motor"],
        "node": target["node"],
        "firmware_track": target["firmware_track"],
        "image_sha256": image_hash,
        "image_length": len(image.image_bytes),
        "image_origin": declaration.origin,
        "image_abi": declaration.image_abi,
        # Kept for existing dry-run consumers; same validated value.
        "boot_abi": declaration.image_abi,
        "reset_entry": image.entry_address,
        "max_attempts": MAX_ATTEMPTS,
        "reply_timeout_ms": REPLY_TIMEOUT_MS,
        "actions": actions,
        "result": "PLAN_ONLY_NOT_FLASHABLE",
    }


def run_transport(*_args, **_kwargs):
    raise RuntimeError(
        "fail closed: raw SERIAL_CONTROL transport is unavailable; "
        "use the typed UpdateUploader only through an explicit live entry point"
    )


def _validate_byte(name: str, value: int | None, *, allow_none: bool = False) -> None:
    if value is None and allow_none:
        return
    if value is None or not isinstance(value, int) or isinstance(value, bool) or not 1 <= value <= 255:
        raise ValueError("%s must be an integer in 1..255" % name)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", required=True)
    parser.add_argument("--registry", required=True)
    selector = parser.add_mutually_exclusive_group(required=True)
    selector.add_argument("--uid",
                         help="seven-byte MCU UID of the target ESC")
    selector.add_argument("--node", type=int,
                         help="ESC Bus Node 1..%d; resolves the unique matching "
                              "registry entry" % NODE_COUNT)
    parser.add_argument("--sha256")
    parser.add_argument("--dry-run", action="store_true",
                        help="required unless --live; never opens a transport")
    parser.add_argument("--live", action="store_true",
                        help="explicitly open MAVLink and send typed SERIAL_CONTROL requests")
    parser.add_argument("--connect", help="pymavlink connection string, for --live only")
    parser.add_argument("--device", type=int,
                        help="must be SERIAL_CONTROL_SERIAL3 (103), for --live only")
    parser.add_argument("--source-system", type=int, default=255)
    parser.add_argument("--source-component", type=int, default=190)
    parser.add_argument("--target-system", type=int)
    parser.add_argument("--target-component", type=int, default=1)
    parser.add_argument("--heartbeat-timeout", type=float, default=10.0)
    args = parser.parse_args(argv)

    if args.live and args.dry_run:
        parser.error("--dry-run and --live are mutually exclusive")
    if args.live:
        if not args.connect:
            parser.error("--live requires --connect")
        if args.device is None:
            parser.error("--live requires --device")
        try:
            validate_fc_device(args.device)
            _validate_byte("source_system", args.source_system)
            _validate_byte("source_component", args.source_component)
            _validate_byte("target_system", args.target_system, allow_none=True)
            _validate_byte("target_component", args.target_component)
            if args.heartbeat_timeout <= 0:
                raise ValueError("heartbeat_timeout must be positive")
        except ValueError as exc:
            parser.error(str(exc))
        try:
            report = run_live_upload(
                image_path=args.image,
                registry_path=args.registry,
                uid=args.uid,
                node=args.node,
                connect=args.connect,
                device=args.device,
                expected_sha256=args.sha256,
                source_system=args.source_system,
                source_component=args.source_component,
                target_system=args.target_system,
                target_component=args.target_component,
                heartbeat_timeout_s=args.heartbeat_timeout,
                progress=lambda line: print(line, file=sys.stderr),
            )
        except (UpdatePlanError, UploadError, ValueError, OSError) as exc:
            payload = (exc.to_dict() if isinstance(exc, UploadError)
                       else {"error": str(exc)})
            payload["mode"] = "live-typed-serial-control"
            payload["hardware_validated"] = False
            payload["esc_bus_validated"] = False
            payload["fc_transfer_validated"] = False
            payload["fc_session_exit_supported"] = False
            payload["normal_output_restored"] = False
            payload["six_lock_acknowledgements_observed"] = False
            payload["hello_enter_observed"] = False
            print(json.dumps(payload, sort_keys=True, indent=2))
            return 1
        print(json.dumps(report.to_dict(), sort_keys=True, indent=2))
        return 0

    if not args.dry_run:
        parser.error("only --dry-run or --live is supported; serial transport is opt-in")
    try:
        print(json.dumps(make_dry_run(args.image, args.registry, args.uid,
                                      args.sha256, node=args.node),
                         sort_keys=True, indent=2))
    except UpdatePlanError as exc:
        parser.error(str(exc))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
