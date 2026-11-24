#!/usr/bin/env python3
"""Host-only tests for the ESC update planner and typed SERIAL_CONTROL client.
AP_FLAKE8_CLEAN
"""

import binascii
import contextlib
import hashlib
import io
import json
import struct
import sys
import tempfile
import types
import unittest
from dataclasses import replace
from pathlib import Path
from unittest import mock

import upload_serial_control as uploader

try:
    from pymavlink import mavutil as pymavlink_mavutil
except ImportError:
    pymavlink_mavutil = None


UID = "11223344556677"
UID_BYTES = bytes.fromhex(UID)
OTHER_UID_BYTES = bytes.fromhex("AABBCCDDEEFF00")
FC_DEVICE = uploader.SERIAL_CONTROL_SERIAL3
FC_SOURCE = (1, 1)
GCS_SOURCE = (255, 190)

IMAGE_ORIGIN = uploader.IMAGE_ORIGIN
IMAGE_ABI = uploader.IMAGE_ABI
IMAGE_LENGTH = uploader.IMAGE_LENGTH_FLOOR
IDENTITY_OFFSET = uploader.IDENTITY_OFFSET


def identity_record(origin=IMAGE_ORIGIN, image_abi=IMAGE_ABI, record_format=1,
                    reserved=0, magic=uploader.IDENTITY_MAGIC, crc=None):
    body = struct.pack("<IBBHI", magic, record_format, reserved, image_abi, origin)
    if crc is None:
        crc = binascii.crc32(body) & 0xFFFFFFFF
    return body + struct.pack("<I", crc)


def image_bytes(length=IMAGE_LENGTH, record=None):
    data = bytearray(b"\xFF" * length)
    data[0:3] = b"\x02\x50\x00"  # LJMP APP_ORIGIN
    if length >= IDENTITY_OFFSET + uploader.IDENTITY_RECORD_LEN:
        data[IDENTITY_OFFSET:IDENTITY_OFFSET + uploader.IDENTITY_RECORD_LEN] = (
            identity_record() if record is None else record
        )
    return bytes(data)


def image_class(name, data=None, entry_address=IMAGE_ORIGIN):
    payload = image_bytes() if data is None else data
    return type(name, (), {
        "image_bytes": payload,
        "entry_address": entry_address,
        "raw_sha256": hashlib.sha256(payload).hexdigest(),
    })


Image = image_class("Image")
LiveImage = image_class("LiveImage")


def hex_record(record_type, offset, data=b""):
    payload = bytes([len(data), (offset >> 8) & 0xFF, offset & 0xFF,
                     record_type]) + bytes(data)
    checksum = (-sum(payload)) & 0xFF
    return ":" + (payload + bytes([checksum])).hex().upper()


def hex_image_text(record=None, extra=None):
    """A sparse BootApp HEX with an explicit reset LJMP and identity record."""
    lines = [
        hex_record(0x04, 0, b"\x00\xFF"),
        hex_record(0x00, IMAGE_ORIGIN & 0xFFFF, b"\x02\x50\x00"),
    ]
    if record is not False:
        lines.append(hex_record(0x00, 0x5200,
                                identity_record() if record is None else record))
    if extra is not None:
        lines.append(hex_record(0x00, extra[0], extra[1]))
    lines.append(hex_record(0x01, 0))
    return "\n".join(lines) + "\n"


def registry_entry(uid=UID, label=1, motor=1, node=1):
    return {
        "uid": uid,
        "service_label": label,
        "pictured_motor": motor,
        "node": node,
        "firmware_track": "bootapp-dev",
        "isp_provenance": "manual-record-2026-11-20",
    }


class FakeClock:
    def __init__(self):
        self.now = 0.0

    def __call__(self):
        return self.now

    def advance(self, seconds):
        self.now += seconds


class FakeLink:
    """Injected transport.  It never opens a port or imports pymavlink.

    Like ``MavlinkSerialControlLink``, the local source IDs are this GCS's own
    IDs and differ from the addressed FC target IDs that replies carry.
    """

    def __init__(self, clock, responder=None):
        self.clock = clock
        self.responder = responder
        self.attempts = []
        self.sent = []
        self.queue = []
        self.fail_send = None
        self.closed = False
        self.source_system = GCS_SOURCE[0]
        self.source_component = GCS_SOURCE[1]
        self.target_system = FC_SOURCE[0]
        self.target_component = FC_SOURCE[1]

    def send(self, device, payload):
        request = uploader.parse_typed_request(payload)
        if request is None:
            raise AssertionError("test link received a non-typed payload")
        self.attempts.append(request)
        if self.fail_send is not None and self.fail_send(request):
            raise OSError("injected send failure")
        self.sent.append((device, bytes(payload)))
        if self.responder is not None:
            produced = self.responder(request)
            if produced:
                self.queue.extend(produced)

    def receive(self, timeout_s):
        if self.queue:
            return self.queue.pop(0)
        if timeout_s > 0:
            self.clock.advance(timeout_s)
        return None

    def close(self):
        self.closed = True


class FakeMavlink:
    """The ``mavfile.mav`` MAVLink object used by the adapter and preflight."""

    def __init__(self):
        self.sent = []
        self.param_calls = []
        self.events = []
        self.on_serial_control = None

    def param_request_read_send(self, target_system, target_component, param_id, param_index):
        self.param_calls.append((target_system, target_component, param_id, param_index))
        self.events.append(("param_request", target_system, target_component, param_id))

    def serial_control_send(self, device, flags, timeout, baudrate, count, data):
        payload = bytes(data)
        self.sent.append((device, flags, timeout, baudrate, count, payload))
        self.events.append(("serial_control", device, payload[:count]))
        if self.on_serial_control is not None:
            self.on_serial_control(device, count, payload[:count])


class FakeHeartbeat:
    def __init__(self, source=FC_SOURCE):
        self._source = source

    def get_type(self):
        return "HEARTBEAT"

    def get_srcSystem(self):
        return self._source[0]

    def get_srcComponent(self):
        return self._source[1]


class FakeParamValue:
    def __init__(self, param_id, param_value, source=FC_SOURCE):
        self.param_id = param_id
        self.param_value = param_value
        self._source = source

    def get_type(self):
        return "PARAM_VALUE"

    def get_srcSystem(self):
        return self._source[0]

    def get_srcComponent(self):
        return self._source[1]


class PreflightMavfile:
    """Outer mavfile used by ``open_mavlink_link`` without a real socket."""

    def __init__(self, clock, heartbeat=None, param_reply=None):
        self.mav = FakeMavlink()
        self.clock = clock
        self.target_system = 0
        self.target_component = 0
        self.inbox = []
        self.closed = False
        if heartbeat is not None:
            self.inbox.append(heartbeat)
        if param_reply is not None:
            self.inbox.append(param_reply)

    def recv_match(self, **kwargs):
        wanted = kwargs.get("type")
        for index, message in enumerate(self.inbox):
            if wanted is None or message.get_type() == wanted:
                del self.inbox[index]
                return message
        if kwargs.get("blocking"):
            self.clock.advance(kwargs.get("timeout") or 0.0)
        return None

    def close(self):
        self.closed = True


class FakeMavfile:
    """Outer object returned by ``mavutil.mavlink_connection()``."""

    def __init__(self):
        self.mav = FakeMavlink()
        self.target_system = 0
        self.target_component = 0
        self.reply = None
        self.kwargs = None
        self.closed = False

    def recv_match(self, **kwargs):
        self.kwargs = kwargs
        return self.reply

    def close(self):
        self.closed = True


def make_result(request, status, *, esc_status=None, device=FC_DEVICE,
                flags=uploader.SERIAL_CONTROL_FLAG_REPLY,
                source=FC_SOURCE, command=None, node=None, uid=None,
                sequence=None, offset=None, length=None):
    shape_sequence, shape_offset, shape_length = uploader.result_shape_for_request(request)
    command = request.command if command is None else command
    node = request.node if node is None else node
    uid = request.uid if uid is None else uid
    sequence = shape_sequence if sequence is None else sequence
    offset = shape_offset if offset is None else offset
    length = shape_length if length is None else length
    if esc_status is None:
        if status == uploader.RESULT_COMPLETED:
            esc_status = uploader.EXPECTED_COMPLETION_ESC_STATUS.get(request.command, 0x00)
        else:
            esc_status = 0xFF
    data = bytearray(20)
    data[0] = 0xE2
    data[1] = uploader.UPDATE_ENVELOPE_VERSION
    data[2] = command
    data[3] = node
    data[4:11] = uid
    data[11] = status
    data[12:14] = sequence.to_bytes(2, "little")
    data[14:17] = offset.to_bytes(3, "little")
    data[17:19] = length.to_bytes(2, "little")
    data[19] = esc_status
    return uploader.SerialControlMessage(
        device=device,
        flags=flags,
        baudrate=0,
        timeout=0,
        count=20,
        data=bytes(data),
        source_system=source[0],
        source_component=source[1],
    )


def queued(request, **kwargs):
    return make_result(request, uploader.RESULT_QUEUED, **kwargs)


def completed(request, **kwargs):
    return make_result(request, uploader.RESULT_COMPLETED, **kwargs)


def complete_all(request):
    return [queued(request), completed(request)]


class FakeSerialControlReply:
    def __init__(self, message):
        self.device = message.device
        self.flags = message.flags
        self.baudrate = message.baudrate
        self.timeout = message.timeout
        self.count = message.count
        self.data = bytes(message.data)
        self._source = (message.source_system, message.source_component)

    def get_type(self):
        return "SERIAL_CONTROL"

    def get_srcSystem(self):
        return self._source[0]

    def get_srcComponent(self):
        return self._source[1]


def fake_mavutil(connection):
    """A ``pymavlink.mavutil`` module whose connection factory never opens a port."""
    module = types.ModuleType("pymavlink.mavutil")
    module.mavlink_connection = mock.Mock(return_value=connection)
    package = types.ModuleType("pymavlink")
    package.mavutil = module
    return package, module


def fail_at(label):
    def responder(request):
        if uploader.request_label(request) == label:
            return [queued(request)]
        return complete_all(request)
    return responder


def command_names(requests):
    return [uploader.request_label(request) for request in requests]


class UploaderTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.image = self.root / "image.hex"
        self.image.write_text(":00000001FF\n", encoding="ascii")
        self.registry = self.root / "registry.json"
        self.registry.write_text(json.dumps({"version": 1, "entries": [registry_entry()]}), encoding="utf-8")

    def tearDown(self):
        self.temp.cleanup()

    def test_empty_registry_has_no_fake_target(self):
        self.registry.write_text(json.dumps({"version": 1, "entries": []}), encoding="utf-8")
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.load_registry(self.registry)
            uploader.select_target({"version": 1, "entries": []}, UID)

    def test_duplicate_uid_and_node_rejected(self):
        data = {"version": 1, "entries": [registry_entry(), registry_entry(uid="AABBCCDDEEFF00")]}
        self.registry.write_text(json.dumps(data), encoding="utf-8")
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.load_registry(self.registry)

    def test_label_node_mismatch_rejected(self):
        self.registry.write_text(
            json.dumps({"version": 1, "entries": [registry_entry(label=2, motor=4, node=1)]}),
            encoding="utf-8",
        )
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.load_registry(self.registry)

    def test_bad_image_rejected_before_plan(self):
        with mock.patch.object(uploader, "_load_image_manifest", side_effect=ValueError("bad")):
            with self.assertRaises(ValueError):
                uploader.validate_image(self.image)

    def test_dry_run_is_no_port_and_deterministic(self):
        with mock.patch.object(uploader, "validate_image", return_value=Image()):
            result = uploader.make_dry_run(self.image, self.registry, UID)
        self.assertFalse(result["transport_opened"])
        self.assertFalse(result["isp_called"])
        self.assertEqual(result["result"], "PLAN_ONLY_NOT_FLASHABLE")
        self.assertEqual(result["actions"][0]["command"], "MAINT_LOCK")
        data_actions = [action for action in result["actions"] if action["command"] == "MAINT_DATA"]
        self.assertEqual(data_actions[0]["sequence"], 1)
        self.assertEqual(data_actions[0]["offset"], 0)
        self.assertEqual(data_actions[0]["attempts"], uploader.MAX_ATTEMPTS)
        self.assertEqual(result["actions"][-1]["command"], "MAINT_ABORT_ON_ANY_ERROR")
        self.assertEqual(result["actions"][-1]["output_policy"], "remain-zero-and-locked")

    def test_dry_run_reports_the_validated_declaration(self):
        self.image.write_text(hex_image_text(), encoding="ascii")
        result = uploader.make_dry_run(self.image, self.registry, UID)
        self.assertFalse(result["transport_opened"])
        self.assertEqual(result["image_origin"], 0xFF5000)
        self.assertEqual(result["image_abi"], 1)
        self.assertEqual(result["boot_abi"], 1)
        erase = next(action for action in result["actions"]
                     if action["command"] == "MAINT_ERASE")
        self.assertEqual(erase["image_origin"], 0xFF5000)
        self.assertEqual(erase["image_abi"], 1)
        self.assertEqual(erase["image_length"], IMAGE_LENGTH)

    def test_transport_fails_closed(self):
        with self.assertRaises(RuntimeError):
            uploader.run_transport("never-opened")

    def test_unknown_uid_rejected(self):
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.select_target(uploader.load_registry(self.registry), "AABBCCDDEEFF00")

    def test_repository_contains_no_uid_registry_entries(self):
        self.assertFalse((Path(__file__).resolve().parent / "uid_registry.json").exists())


class WireContractTests(unittest.TestCase):
    def test_session_request_is_v2_eleven_bytes(self):
        begin = uploader.SessionRequest(uploader.SESSION_BEGIN, 3, UID_BYTES)
        abort = uploader.SessionRequest(uploader.SESSION_ABORT, 3, UID_BYTES)
        self.assertEqual(
            begin.encode(),
            bytes.fromhex("E1 02 01 03 11 22 33 44 55 66 77"),
        )
        self.assertEqual(
            abort.encode(),
            bytes.fromhex("E1 02 02 03 11 22 33 44 55 66 77"),
        )
        for request in (begin, abort):
            self.assertEqual(len(request.encode()), 11)
            self.assertEqual(uploader.parse_typed_request(request.encode()), request)

    def test_exit_is_not_part_of_the_v2_contract(self):
        with self.assertRaises(uploader.RequestError):
            uploader.SessionRequest(3, 3, UID_BYTES)
        exit_payload = bytes.fromhex("E1 02 03 03 11 22 33 44 55 66 77")
        self.assertIsNone(uploader.parse_typed_request(exit_payload))

    def test_transfer_request_wire_lengths_and_fields(self):
        erase = uploader.TransferRequest(
            uploader.TRANSFER_ERASE, 3, UID_BYTES,
            image_length=0xA600, image_crc32=0xCBF43926,
            image_origin=IMAGE_ORIGIN, image_abi=IMAGE_ABI,
        )
        self.assertEqual(
            erase.encode(),
            bytes.fromhex(
                "E1 02 04 03 11 22 33 44 55 66 77 00 A6 26 39 F4 CB "
                "00 50 FF 00 01 00"
            ),
        )
        self.assertEqual(len(erase.encode()), 23)

        data = uploader.TransferRequest(
            uploader.TRANSFER_DATA, 3, UID_BYTES,
            sequence=1, offset=0, chunk=bytes.fromhex("DEADBEEF"),
        )
        self.assertEqual(
            data.encode(),
            bytes.fromhex("E1 02 05 03 11 22 33 44 55 66 77 01 00 00 00 00 04 DE AD BE EF"),
        )
        self.assertEqual(len(data.encode()), 21)

        verify = uploader.TransferRequest(uploader.TRANSFER_VERIFY, 3, UID_BYTES)
        run = uploader.TransferRequest(uploader.TRANSFER_RUN, 3, UID_BYTES)
        self.assertEqual(verify.encode(), bytes.fromhex("E1 02 06 03 11 22 33 44 55 66 77"))
        self.assertEqual(run.encode(), bytes.fromhex("E1 02 07 03 11 22 33 44 55 66 77"))
        self.assertEqual(len(verify.encode()), 11)
        self.assertEqual(len(run.encode()), 11)

    def test_transfer_data_wire_length_range_is_18_to_39(self):
        for chunk_len in (1, 22):
            request = uploader.TransferRequest(
                uploader.TRANSFER_DATA, 1, UID_BYTES, sequence=1, offset=0,
                chunk=b"\x5A" * chunk_len,
            )
            self.assertEqual(len(request.encode()), 17 + chunk_len)
        self.assertEqual(len(uploader.TransferRequest(
            uploader.TRANSFER_DATA, 1, UID_BYTES, sequence=1, offset=0, chunk=b"\x5A"
        ).encode()), 18)
        self.assertEqual(len(uploader.TransferRequest(
            uploader.TRANSFER_DATA, 1, UID_BYTES, sequence=1, offset=0, chunk=b"\x5A" * 22
        ).encode()), 39)

    def test_transfer_request_rejects_out_of_contract_fields(self):
        declaration = {"image_origin": IMAGE_ORIGIN, "image_abi": IMAGE_ABI}
        bad_requests = [
            lambda: uploader.TransferRequest(uploader.TRANSFER_ERASE, 1, UID_BYTES,
                                             image_length=0, **declaration),
            lambda: uploader.TransferRequest(uploader.TRANSFER_ERASE, 1, UID_BYTES,
                                             image_length=0x20F, **declaration),
            lambda: uploader.TransferRequest(uploader.TRANSFER_ERASE, 1, UID_BYTES,
                                             image_length=0xA601, **declaration),
            lambda: uploader.TransferRequest(uploader.TRANSFER_ERASE, 1, UID_BYTES,
                                             image_length=0x210, image_origin=0xFF1000,
                                             image_abi=IMAGE_ABI),
            lambda: uploader.TransferRequest(uploader.TRANSFER_ERASE, 1, UID_BYTES,
                                             image_length=0x210, image_origin=0xFF3800,
                                             image_abi=IMAGE_ABI),
            lambda: uploader.TransferRequest(uploader.TRANSFER_ERASE, 1, UID_BYTES,
                                             image_length=0x210, image_origin=IMAGE_ORIGIN,
                                             image_abi=2),
            lambda: uploader.TransferRequest(uploader.TRANSFER_ERASE, 1, UID_BYTES,
                                             image_length=0x210, image_origin=IMAGE_ORIGIN,
                                             image_abi=0),
            lambda: uploader.TransferRequest(uploader.TRANSFER_DATA, 1, UID_BYTES,
                                             sequence=0, offset=0, chunk=b"x"),
            lambda: uploader.TransferRequest(uploader.TRANSFER_DATA, 1, UID_BYTES,
                                             sequence=1, offset=0, chunk=b""),
            lambda: uploader.TransferRequest(uploader.TRANSFER_DATA, 1, UID_BYTES,
                                             sequence=1, offset=0, chunk=b"x" * 23),
            lambda: uploader.TransferRequest(uploader.TRANSFER_DATA, 1, UID_BYTES,
                                             sequence=1, offset=0xA5FF, chunk=b"xx"),
            lambda: uploader.TransferRequest(uploader.TRANSFER_DATA, 1, UID_BYTES,
                                             sequence=1, offset=0, chunk=b"x",
                                             **declaration),
            lambda: uploader.TransferRequest(uploader.TRANSFER_VERIFY, 1, UID_BYTES,
                                             sequence=1),
            lambda: uploader.TransferRequest(uploader.TRANSFER_VERIFY, 1, UID_BYTES,
                                             **declaration),
            lambda: uploader.TransferRequest(uploader.TRANSFER_RUN, 1, UID_BYTES,
                                             chunk=b"x"),
            lambda: uploader.TransferRequest(uploader.TRANSFER_ERASE, 0, UID_BYTES,
                                             image_length=0x210, **declaration),
            lambda: uploader.TransferRequest(uploader.TRANSFER_ERASE, 7, UID_BYTES,
                                             image_length=0x210, **declaration),
            lambda: uploader.SessionRequest(uploader.SESSION_BEGIN, 1, b"\x00" * 7),
            lambda: uploader.SessionRequest(0x55, 1, UID_BYTES),
        ]
        for factory in bad_requests:
            with self.subTest(factory=factory):
                with self.assertRaises(uploader.RequestError):
                    factory()

    def test_parse_typed_request_accepts_only_contract_shapes(self):
        self.assertIsNone(uploader.parse_typed_request(b"\x01" + b"\x00" * 8))
        self.assertIsNone(uploader.parse_typed_request(b"\x04" + b"\x00" * 8))
        self.assertIsNone(uploader.parse_typed_request(b"\xE1\x01"))
        self.assertIsNone(uploader.parse_typed_request(b"\xE1\x01" + b"\x01\x03" + UID_BYTES))
        self.assertIsNone(uploader.parse_typed_request(b"\xE1\x02" + b"\x01\x03" + UID_BYTES[:6]))
        self.assertIsNone(uploader.parse_typed_request(
            b"\xE1\x02" + b"\x01\x03" + UID_BYTES + b"x"))
        self.assertIsNone(uploader.parse_typed_request(
            b"\xE1\x02" + b"\x03\x03" + UID_BYTES))
        self.assertIsNone(uploader.parse_typed_request(
            b"\xE1\x02" + b"\x04\x01" + UID_BYTES + b"\x01\x00\x00\x00\x00\x00\x00"))
        self.assertIsNone(uploader.parse_typed_request(
            b"\xE1\x02" + b"\x04\x01" + UID_BYTES +
            b"\x00\x02\x00\x00\x00\x00\x00\x10\xFF\x00\x01\x00"))
        self.assertIsNone(uploader.parse_typed_request(
            b"\xE1\x02" + b"\x04\x01" + UID_BYTES +
            b"\x00\x02\x00\x00\x00\x00\x00\x10\xFF\x00\x02\x00"))
        self.assertIsNone(uploader.parse_typed_request(
            b"\xE1\x02" + b"\x05\x01" + UID_BYTES + b"\x01\x00\x00\x00\x00\x02x"))
        self.assertIsNone(uploader.parse_typed_request(
            b"\xE1\x02" + b"\x06\x01" + UID_BYTES + b"x"))
        self.assertIsNone(uploader.parse_typed_request(
            b"\xE1\x02" + b"\x04\x01" + UID_BYTES +
            b"\x00\x02\x00\x00\x00\x00\x00\x10\xFF\x00\x01\x00" + b"x" * 23))
        # A valid 39-byte DATA request is the largest accepted payload.
        largest = uploader.TransferRequest(
            uploader.TRANSFER_DATA, 1, UID_BYTES, sequence=1, offset=0,
            chunk=b"\x5A" * 22,
        )
        self.assertEqual(len(largest.encode()), 39)
        self.assertEqual(uploader.parse_typed_request(largest.encode()), largest)

    def test_result_payload_shape_and_status_semantics(self):
        request = uploader.TransferRequest(
            uploader.TRANSFER_DATA, 3, UID_BYTES, sequence=7, offset=22,
            chunk=b"abcdef",
        )
        message = make_result(request, uploader.RESULT_COMPLETED)
        self.assertEqual(len(message.data), 20)
        self.assertEqual(message.data[0:2], b"\xE2\x02")
        self.assertEqual(message.data[11], uploader.RESULT_COMPLETED)
        self.assertEqual(message.data[19], uploader.ESC_STATUS_ACCEPTED)
        result = uploader.parse_result_reply(message, FC_DEVICE, FC_SOURCE)
        self.assertIsNotNone(result)
        self.assertEqual(result.command, uploader.TRANSFER_DATA)
        self.assertEqual(result.node, 3)
        self.assertEqual(result.uid, UID_BYTES)
        self.assertEqual(result.status_name, "COMPLETED")
        self.assertTrue(result.is_terminal)
        self.assertEqual(result.sequence, 7)
        self.assertEqual(result.offset, 22)
        self.assertEqual(result.length, 6)
        self.assertTrue(result.matches(request))

        queued_result = uploader.parse_result_reply(
            make_result(request, uploader.RESULT_QUEUED), FC_DEVICE, FC_SOURCE
        )
        self.assertFalse(queued_result.is_terminal)
        self.assertEqual(queued_result.status_name, "QUEUED")

        verify = uploader.TransferRequest(uploader.TRANSFER_VERIFY, 3, UID_BYTES)
        verify_result = uploader.parse_result_reply(
            make_result(verify, uploader.RESULT_COMPLETED), FC_DEVICE, FC_SOURCE
        )
        self.assertEqual(verify_result.esc_status, uploader.ESC_STATUS_VERIFIED)

        run = uploader.TransferRequest(uploader.TRANSFER_RUN, 3, UID_BYTES)
        run_result = uploader.parse_result_reply(
            make_result(run, uploader.RESULT_COMPLETED), FC_DEVICE, FC_SOURCE
        )
        self.assertEqual(run_result.esc_status, uploader.ESC_STATUS_COMMITTED)

    def test_result_correlation_is_exact(self):
        request = uploader.TransferRequest(
            uploader.TRANSFER_DATA, 3, UID_BYTES, sequence=7, offset=22,
            chunk=b"abcdef",
        )
        self.assertTrue(uploader.parse_result_reply(
            make_result(request, uploader.RESULT_COMPLETED), FC_DEVICE, FC_SOURCE
        ).matches(request))
        mismatches = [
            make_result(request, uploader.RESULT_COMPLETED, command=uploader.TRANSFER_ERASE),
            make_result(request, uploader.RESULT_COMPLETED, node=4),
            make_result(request, uploader.RESULT_COMPLETED, uid=OTHER_UID_BYTES),
            make_result(request, uploader.RESULT_COMPLETED, sequence=8),
            make_result(request, uploader.RESULT_COMPLETED, offset=23),
            make_result(request, uploader.RESULT_COMPLETED, length=5),
        ]
        for message in mismatches:
            result = uploader.parse_result_reply(message, FC_DEVICE, FC_SOURCE)
            self.assertIsNotNone(result)
            self.assertFalse(result.matches(request))

    def test_result_carries_appended_esc_series(self):
        # The FC appends the MAINT_ACK series byte after the 20-byte v2 body.
        # It is the ESC's flash-failure step code on a refused ERASE and must
        # reach the JSON report without changing any other field.
        request = uploader.TransferRequest(
            uploader.TRANSFER_ERASE, 3, UID_BYTES, image_length=0x400,
            image_crc32=0x11223344, image_origin=uploader.IMAGE_ORIGIN,
            image_abi=uploader.IMAGE_ABI,
        )
        body = make_result(request, uploader.RESULT_FAILED, esc_status=0x1D)
        extended = replace(body, count=21, data=body.data + b"\x06")
        result = uploader.parse_result_reply(extended, FC_DEVICE, FC_SOURCE)
        self.assertIsNotNone(result)
        self.assertEqual(result.esc_series, 6)
        self.assertEqual(result.esc_status, 0x1D)
        self.assertEqual(result.to_dict()["esc_series"], 6)
        self.assertEqual(result.to_dict()["esc_status"], "0x1D")

        # A reply that stops at the body still parses and reports no series.
        self.assertEqual(
            uploader.parse_result_reply(body, FC_DEVICE, FC_SOURCE).esc_series, 0)

        # Any other length is still rejected outright.
        for count in (19, 22):
            with self.subTest(count=count):
                self.assertIsNone(uploader.parse_result_reply(
                    replace(body, count=count), FC_DEVICE, FC_SOURCE))

    def test_result_parser_rejects_foreign_and_malformed_messages(self):
        request = uploader.SessionRequest(uploader.SESSION_BEGIN, 1, UID_BYTES)
        good = make_result(request, uploader.RESULT_COMPLETED)
        self.assertIsNotNone(uploader.parse_result_reply(good, FC_DEVICE, FC_SOURCE))
        bad = [
            replace(good, device=101),
            replace(good, flags=2),
            replace(good, baudrate=115200),
            replace(good, timeout=1),
            replace(good, count=19),
            replace(good, data=good.data[:19]),
            replace(good, source_system=2, source_component=2),
            replace(good, source_system=None, source_component=None),
            replace(good, data=b"\xE3\x02" + good.data[2:]),
            replace(good, data=b"\xE2\x01" + good.data[2:]),
            replace(good, data=good.data[:2] + b"\x08" + good.data[3:]),
            replace(good, data=good.data[:3] + b"\x00" + good.data[4:]),
            replace(good, data=good.data[:4] + b"\x00" * 7 + good.data[11:]),
            replace(good, data=good.data[:11] + b"\x06" + good.data[12:]),
        ]
        for message in bad:
            with self.subTest(message=message):
                self.assertIsNone(uploader.parse_result_reply(message, FC_DEVICE, FC_SOURCE))
        self.assertEqual(uploader.result_envelope_version(good, FC_DEVICE, FC_SOURCE), 2)
        self.assertEqual(
            uploader.result_envelope_version(
                replace(good, data=b"\xE2\x01" + good.data[2:]), FC_DEVICE, FC_SOURCE),
            1,
        )
        self.assertIsNone(uploader.result_envelope_version(
            replace(good, device=101), FC_DEVICE, FC_SOURCE))

    def test_build_typed_plan_uses_wire_sequence_one_and_22_byte_chunks(self):
        data = image_bytes(IMAGE_LENGTH + 50)
        plan = uploader.build_typed_request_plan(data, 1, UID)
        expected_data_commands = ["DATA:%d" % sequence
                                  for sequence in range(1, 28)]
        self.assertEqual(command_names(plan),
                         ["BEGIN", "ERASE"] + expected_data_commands +
                         ["VERIFY", "RUN"])
        data_requests = [request for request in plan
                         if isinstance(request, uploader.TransferRequest) and
                         request.command == uploader.TRANSFER_DATA]
        self.assertEqual(data_requests[0].sequence, 1)
        self.assertEqual(data_requests[0].offset, 0)
        self.assertEqual(data_requests[1].offset, 22)
        self.assertEqual(data_requests[-1].offset, 26 * 22)
        self.assertEqual([len(request.chunk) for request in data_requests[:2]], [22, 22])
        self.assertEqual(len(data_requests[-1].chunk), 6)
        self.assertEqual(sum(len(request.chunk) for request in data_requests), len(data))
        erase = plan[1]
        self.assertEqual(erase.image_length, len(data))
        self.assertEqual(erase.image_crc32, binascii.crc32(data) & 0xFFFFFFFF)
        self.assertEqual(erase.image_origin, IMAGE_ORIGIN)
        self.assertEqual(erase.image_abi, IMAGE_ABI)
        self.assertEqual(len(plan[0].encode()), 11)
        for request in plan[1:]:
            self.assertIn(len(request.encode()), range(11, 40))

    def test_image_crc32_is_little_endian_in_erase(self):
        request = uploader.TransferRequest(
            uploader.TRANSFER_ERASE, 1, UID_BYTES,
            image_length=0x210, image_crc32=0xCBF43926,
            image_origin=IMAGE_ORIGIN, image_abi=IMAGE_ABI,
        )
        payload = request.encode()
        self.assertEqual(payload[11:13], b"\x10\x02")
        self.assertEqual(payload[13:17], b"\x26\x39\xF4\xCB")
        self.assertEqual(payload[17:21], b"\x00\x50\xFF\x00")
        self.assertEqual(payload[21:23], b"\x01\x00")

    def test_target_mapping_reused(self):
        with self.assertRaises(uploader.RequestError):
            uploader.validate_target_entry(registry_entry(label=2, motor=4, node=1))
        node, uid = uploader.validate_target_entry(registry_entry())
        self.assertEqual(node, 1)
        self.assertEqual(uid, UID_BYTES)


class ImageDeclarationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def write_hex(self, text):
        path = self.root / "image.hex"
        path.write_text(text, encoding="ascii")
        return path

    def test_declaration_comes_from_the_validated_bytes(self):
        declaration = uploader.image_declaration(image_bytes())
        self.assertEqual(declaration.origin, IMAGE_ORIGIN)
        self.assertEqual(declaration.image_abi, IMAGE_ABI)
        self.assertIsInstance(declaration, uploader.ImageDeclaration)

    def test_record_layout_matches_the_approved_vector(self):
        # G6_BYTE_CONTRACT_DRAFT.md §4 uses the 0xFF3800 synthetic origin.
        self.assertEqual(
            identity_record(origin=0xFF3800).hex(" "),
            "41 42 49 52 01 00 01 00 00 38 ff 00 25 42 96 de",
        )

    def test_short_and_oversize_images_are_rejected(self):
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.image_declaration(b"\xFF" * (IMAGE_LENGTH - 1))
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.image_declaration(image_bytes(uploader.UPDATE_MAX_IMAGE_LENGTH + 1))

    def test_record_fields_are_exact(self):
        cases = {
            "magic": (identity_record(magic=0x00000000), "magic"),
            "format": (identity_record(record_format=2), "format"),
            "reserved": (identity_record(reserved=1), "reserved"),
            "abi": (identity_record(image_abi=2), "image ABI"),
            "origin": (identity_record(origin=0xFF3800), "origin"),
            "crc": (identity_record(crc=0), "CRC32"),
        }
        for name, (record, message) in cases.items():
            with self.subTest(name=name):
                with self.assertRaisesRegex(uploader.UpdatePlanError, message):
                    uploader.image_declaration(image_bytes(record=record))

    def test_validate_image_accepts_an_explicit_record(self):
        image = uploader.validate_image(self.write_hex(hex_image_text()))
        self.assertEqual(len(image.image_bytes), IMAGE_LENGTH)
        declaration = uploader.image_declaration(image.image_bytes)
        self.assertEqual((declaration.origin, declaration.image_abi),
                         (IMAGE_ORIGIN, IMAGE_ABI))

    def test_validate_image_rejects_a_gap_filled_record(self):
        # The record bytes are holes while a later explicit byte keeps the
        # normalized image at 0x211, so only the explicit-presence check can
        # reject this fixture.
        path = self.write_hex(hex_image_text(record=False,
                                             extra=(0x5210, b"\x00")))
        with self.assertRaisesRegex(uploader.UpdatePlanError, "explicitly present"):
            uploader.validate_image(path)

    def test_validate_image_rejects_a_record_outside_the_declaration(self):
        cases = {
            "format": identity_record(record_format=2),
            "reserved": identity_record(reserved=1),
            "origin": identity_record(origin=0xFF1000),
            "abi": identity_record(image_abi=2),
            "crc": identity_record(crc=0),
        }
        for name, record in cases.items():
            with self.subTest(name=name):
                with self.assertRaises(uploader.UpdatePlanError):
                    uploader.validate_image(self.write_hex(hex_image_text(record=record)))

    def test_build_plan_rejects_incompatible_images(self):
        for record in (identity_record(origin=0xFF3800),
                       identity_record(image_abi=2),
                       identity_record(record_format=2),
                       identity_record(reserved=1),
                       identity_record(crc=0)):
            with self.subTest(record=record.hex()):
                with self.assertRaises(uploader.UpdatePlanError):
                    uploader.build_typed_request_plan(image_bytes(record=record), 1, UID)
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.build_typed_request_plan(b"\xFF" * (IMAGE_LENGTH - 1), 1, UID)


class UploaderFlowTests(unittest.TestCase):
    DATA_COMMANDS = ["DATA:%d" % sequence for sequence in range(1, 25)]
    COMMANDS = ["BEGIN", "ERASE"] + DATA_COMMANDS + ["VERIFY", "RUN"]

    def make_uploader(self, link, clock, **kwargs):
        return uploader.UpdateUploader(
            link, FC_DEVICE, clock=clock, expected_source=FC_SOURCE,
            transport_mode="fake", **kwargs,
        )

    def test_happy_path_sends_typed_order_and_no_abort(self):
        clock = FakeClock()
        link = FakeLink(clock, complete_all)
        client = self.make_uploader(link, clock)
        report = client.upload(LiveImage(), registry_entry())
        self.assertEqual(command_names(link.attempts), self.COMMANDS)
        self.assertEqual([len(payload) for _, payload in link.sent],
                         [11, 23] + [39] * 24 + [11, 11])
        self.assertEqual([device for device, _ in link.sent],
                         [FC_DEVICE] * len(self.COMMANDS))
        self.assertEqual(report.completed_commands, tuple(self.COMMANDS))
        self.assertEqual(report.image_length, len(LiveImage.image_bytes))
        self.assertEqual(report.image_crc32,
                         binascii.crc32(LiveImage.image_bytes) & 0xFFFFFFFF)
        self.assertEqual(report.image_origin, IMAGE_ORIGIN)
        self.assertEqual(report.image_abi, IMAGE_ABI)
        result = report.to_dict()
        self.assertEqual(result["result"],
                         "FC_REPORTED_RUN_COMPLETED_NOT_HARDWARE_VALIDATED")
        self.assertEqual(result["image_origin"], 0xFF5000)
        self.assertEqual(result["image_abi"], 1)
        self.assertEqual(result["boot_abi"], 1)
        self.assertFalse(result["hardware_validated"])
        self.assertFalse(result["esc_bus_validated"])
        self.assertFalse(result["fc_transfer_validated"])
        self.assertFalse(result["fc_session_exit_supported"])
        self.assertFalse(result["normal_output_restored"])
        self.assertFalse(result["six_lock_acknowledgements_observed"])
        self.assertFalse(result["hello_enter_observed"])
        self.assertTrue(any("Software-only" in note for note in result["limitations"]))
        self.assertTrue(any("refuses EXIT" in note for note in result["limitations"]))

    def test_erase_carries_the_declaration_from_the_image_bytes(self):
        clock = FakeClock()
        link = FakeLink(clock, complete_all)
        client = self.make_uploader(link, clock)
        client.upload(LiveImage(), registry_entry())
        erase = link.attempts[1]
        self.assertIsInstance(erase, uploader.TransferRequest)
        self.assertEqual(erase.image_origin, IMAGE_ORIGIN)
        self.assertEqual(erase.image_abi, IMAGE_ABI)
        self.assertEqual(
            link.sent[1][1][-12:],
            struct.pack("<HIIH", len(LiveImage.image_bytes),
                        binascii.crc32(LiveImage.image_bytes) & 0xFFFFFFFF,
                        IMAGE_ORIGIN, IMAGE_ABI),
        )

    def test_mismatched_begin_reply_sends_no_erase(self):
        clock = FakeClock()

        def responder(request):
            if request.command == uploader.SESSION_BEGIN:
                return [queued(request, node=2), completed(request, node=2)]
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertEqual(caught.exception.stage, "BEGIN")
        self.assertTrue(caught.exception.uncertain)
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ABORT"])
        self.assertFalse(any(request.command == uploader.TRANSFER_ERASE
                             for request in link.attempts))

    def test_queued_begin_is_not_completion_and_sends_no_erase(self):
        clock = FakeClock()
        link = FakeLink(clock, fail_at("BEGIN"))
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertEqual(caught.exception.stage, "BEGIN")
        self.assertTrue(caught.exception.uncertain)
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ABORT"])
        self.assertFalse(any(request.command == uploader.TRANSFER_ERASE
                             for request in link.attempts))

    def test_v1_result_version_stops_before_erase(self):
        clock = FakeClock()

        def responder(request):
            if request.command == uploader.SESSION_BEGIN:
                message = queued(request)
                return [replace(message, data=b"\xE2\x01" + message.data[2:])]
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertEqual(caught.exception.stage, "BEGIN")
        self.assertIn("protocol version 0x01", str(caught.exception))
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ABORT"])
        self.assertFalse(any(request.command == uploader.TRANSFER_ERASE
                             for request in link.attempts))

    def test_queued_only_is_not_completion_and_never_replays(self):
        clock = FakeClock()
        link = FakeLink(clock, fail_at("ERASE"))
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        error = caught.exception
        self.assertEqual(error.stage, "ERASE")
        self.assertTrue(error.uncertain)
        self.assertIsNone(error.result)
        self.assertEqual(error.cleanup.status_name, "COMPLETED")
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ERASE", "ABORT"])
        self.assertEqual(sum(1 for request in link.attempts
                             if request.command == uploader.TRANSFER_ERASE), 1)
        self.assertLessEqual(clock.now, uploader.DEFAULT_ERASE_TIMEOUT_S +
                             uploader.DEFAULT_ABORT_TIMEOUT_S + 0.001)

    def test_destructive_timeout_never_replays(self):
        for label in ("ERASE", "DATA:1", "DATA:2", "VERIFY", "RUN"):
            expected = self.COMMANDS[:self.COMMANDS.index(label) + 1] + ["ABORT"]
            with self.subTest(label=label):
                clock = FakeClock()
                link = FakeLink(clock, fail_at(label))
                client = self.make_uploader(link, clock)
                with self.assertRaises(uploader.UploadError) as caught:
                    client.upload(LiveImage(), registry_entry())
                self.assertEqual(caught.exception.stage, label)
                self.assertEqual(command_names(link.attempts), expected)
                self.assertEqual(sum(1 for request in link.attempts
                                     if uploader.request_label(request) == label), 1)

    def test_send_failure_never_replays_destructive_request(self):
        clock = FakeClock()
        link = FakeLink(clock, complete_all)
        link.fail_send = lambda request: request.command == uploader.TRANSFER_ERASE
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        error = caught.exception
        self.assertEqual(error.stage, "ERASE")
        self.assertTrue(error.uncertain)
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ERASE", "ABORT"])
        self.assertEqual(sum(1 for request in link.attempts
                             if request.command == uploader.TRANSFER_ERASE), 1)
        self.assertTrue(error.cleanup is not None)

    def test_foreign_and_mismatched_replies_are_ignored(self):
        clock = FakeClock()
        begin_probe = uploader.build_typed_request_plan(LiveImage.image_bytes, 1, UID)[0]
        foreign = [
            make_result(begin_probe, uploader.RESULT_COMPLETED, device=101),
            make_result(begin_probe, uploader.RESULT_COMPLETED, flags=2),
            make_result(begin_probe, uploader.RESULT_COMPLETED, source=(2, 2)),
            make_result(begin_probe, uploader.RESULT_COMPLETED,
                        command=uploader.TRANSFER_ERASE),
            make_result(begin_probe, uploader.RESULT_COMPLETED, node=2),
            make_result(begin_probe, uploader.RESULT_COMPLETED, uid=OTHER_UID_BYTES),
            make_result(begin_probe, uploader.RESULT_COMPLETED, sequence=1),
            make_result(begin_probe, uploader.RESULT_COMPLETED, offset=1),
            make_result(begin_probe, uploader.RESULT_COMPLETED, length=1),
            replace(make_result(begin_probe, uploader.RESULT_COMPLETED),
                    data=b"\xE3\x02" + make_result(begin_probe, uploader.RESULT_COMPLETED).data[2:]),
        ]

        def responder(request):
            if request.command == uploader.SESSION_BEGIN:
                return foreign + complete_all(request)
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        report = client.upload(LiveImage(), registry_entry())
        self.assertEqual(report.completed_commands, tuple(self.COMMANDS))
        self.assertEqual(report.ignored_replies, len(foreign))
        self.assertEqual(command_names(link.attempts), self.COMMANDS)

    def test_stale_queue_is_drained_before_begin(self):
        clock = FakeClock()
        begin_probe = uploader.build_typed_request_plan(LiveImage.image_bytes, 1, UID)[0]
        link = FakeLink(clock, complete_all)
        link.queue.extend([queued(begin_probe), completed(begin_probe)])
        client = self.make_uploader(link, clock)
        report = client.upload(LiveImage(), registry_entry())
        self.assertEqual(report.ignored_replies, 2)
        self.assertEqual(command_names(link.attempts), self.COMMANDS)

    def test_terminal_without_queued_is_not_trusted(self):
        clock = FakeClock()

        def responder(request):
            if request.command == uploader.SESSION_BEGIN:
                return [completed(request), queued(request), completed(request)]
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        report = client.upload(LiveImage(), registry_entry())
        self.assertEqual(report.ignored_replies, 1)
        self.assertEqual(report.completed_commands[0], "BEGIN")

    def test_completed_without_queued_is_not_trusted_for_each_step(self):
        for label in ("ERASE", "DATA:1", "VERIFY", "RUN"):
            expected = self.COMMANDS[:self.COMMANDS.index(label) + 1] + ["ABORT"]
            with self.subTest(label=label):
                clock = FakeClock()

                def responder(request, label=label):
                    if uploader.request_label(request) == label:
                        return [completed(request)]
                    return complete_all(request)

                link = FakeLink(clock, responder)
                client = self.make_uploader(link, clock)
                with self.assertRaises(uploader.UploadError) as caught:
                    client.upload(LiveImage(), registry_entry())
                self.assertEqual(caught.exception.stage, label)
                self.assertTrue(caught.exception.uncertain)
                self.assertEqual(command_names(link.attempts), expected)
                self.assertEqual(sum(1 for request in link.attempts
                                     if uploader.request_label(request) == label), 1)

    def test_rejected_begin_is_terminal_and_attempts_one_abort(self):
        clock = FakeClock()

        def responder(request):
            if request.command == uploader.SESSION_BEGIN:
                return [make_result(request, uploader.RESULT_REJECTED)]
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertEqual(caught.exception.stage, "BEGIN")
        self.assertEqual(caught.exception.result.status_name, "REJECTED")
        self.assertEqual(caught.exception.cleanup.status_name, "COMPLETED")
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ABORT"])

    def test_failed_begin_is_terminal_without_host_abort(self):
        clock = FakeClock()

        def responder(request):
            if request.command == uploader.SESSION_BEGIN:
                return [queued(request), make_result(
                    request, uploader.RESULT_FAILED, esc_status=0x13)]
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertEqual(caught.exception.stage, "BEGIN")
        self.assertEqual(caught.exception.result.status_name, "FAILED")
        self.assertIsNone(caught.exception.cleanup)
        self.assertEqual(command_names(link.attempts), ["BEGIN"])

    def test_failed_transfer_is_terminal_without_host_abort(self):
        clock = FakeClock()

        def responder(request):
            if request.command == uploader.TRANSFER_ERASE:
                return [queued(request), make_result(
                    request, uploader.RESULT_FAILED, esc_status=0x19)]
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertEqual(caught.exception.stage, "ERASE")
        self.assertEqual(caught.exception.result.status_name, "FAILED")
        self.assertIsNone(caught.exception.cleanup)
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ERASE"])

    def test_fc_timeout_and_aborted_are_distinguished_without_host_abort(self):
        for status, name in ((uploader.RESULT_TIMEOUT, "TIMEOUT"),
                             (uploader.RESULT_ABORTED, "ABORTED")):
            with self.subTest(status=name):
                clock = FakeClock()

                def responder(request, status=status):
                    if request.command == uploader.TRANSFER_ERASE:
                        return [queued(request), make_result(request, status)]
                    return complete_all(request)

                link = FakeLink(clock, responder)
                client = self.make_uploader(link, clock)
                with self.assertRaises(uploader.UploadError) as caught:
                    client.upload(LiveImage(), registry_entry())
                self.assertEqual(caught.exception.stage, "ERASE")
                self.assertEqual(caught.exception.result.status_name, name)
                self.assertIsNone(caught.exception.cleanup)
                self.assertEqual(command_names(link.attempts), ["BEGIN", "ERASE"])

    def test_late_terminal_after_timeout_is_not_acted_on(self):
        clock = FakeClock()

        def responder(request):
            if request.command == uploader.TRANSFER_ERASE:
                return [queued(request)]
            if request.command == uploader.SESSION_ABORT:
                erase_probe = uploader.TransferRequest(
                    uploader.TRANSFER_ERASE, 1, UID_BYTES,
                    image_length=len(LiveImage.image_bytes),
                    image_crc32=binascii.crc32(LiveImage.image_bytes) & 0xFFFFFFFF,
                    image_origin=IMAGE_ORIGIN, image_abi=IMAGE_ABI,
                )
                return [completed(erase_probe), queued(request), completed(request)]
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertEqual(caught.exception.stage, "ERASE")
        self.assertEqual(caught.exception.cleanup.status_name, "COMPLETED")
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ERASE", "ABORT"])

    def test_abort_cleanup_is_one_bounded_attempt(self):
        clock = FakeClock()

        def responder(request):
            if request.command in (uploader.TRANSFER_ERASE, uploader.SESSION_ABORT):
                return [queued(request)]
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ERASE", "ABORT"])
        self.assertIsNotNone(caught.exception.cleanup_error)
        self.assertLessEqual(clock.now, uploader.DEFAULT_ERASE_TIMEOUT_S +
                             uploader.DEFAULT_ABORT_TIMEOUT_S + 0.001)

    def test_completed_with_wrong_esc_status_is_not_success(self):
        clock = FakeClock()

        def responder(request):
            if request.command == uploader.TRANSFER_VERIFY:
                return [queued(request), completed(request, esc_status=0x01)]
            return complete_all(request)

        link = FakeLink(clock, responder)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertEqual(caught.exception.stage, "VERIFY")
        self.assertTrue(caught.exception.uncertain)
        expected = ["BEGIN", "ERASE"] + self.DATA_COMMANDS + ["VERIFY", "ABORT"]
        self.assertEqual(command_names(link.attempts), expected)

    def test_progress_callback_reports_each_completed_command(self):
        clock = FakeClock()
        lines = []
        client = self.make_uploader(FakeLink(clock, complete_all), clock,
                                    progress=lines.append)
        client.upload(LiveImage(), registry_entry())
        self.assertEqual(lines, ["completed %s" % label for label in self.COMMANDS])

    def test_upload_validates_target_before_any_send(self):
        clock = FakeClock()
        link = FakeLink(clock, complete_all)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.RequestError):
            client.upload(LiveImage(), registry_entry(label=2, motor=4, node=1))
        self.assertEqual(link.attempts, [])

    def test_upload_rejects_a_bad_declaration_before_any_send(self):
        clock = FakeClock()
        bad_images = [
            image_class("Short", b"\xFF" * (IMAGE_LENGTH - 1)),
            image_class("BadOrigin", image_bytes(record=identity_record(origin=0xFF3800))),
            image_class("BadAbi", image_bytes(record=identity_record(image_abi=2))),
            image_class("BadFormat", image_bytes(record=identity_record(record_format=2))),
            image_class("BadReserved", image_bytes(record=identity_record(reserved=1))),
            image_class("BadCrc", image_bytes(record=identity_record(crc=0))),
        ]
        for image in bad_images:
            with self.subTest(image=image.__name__):
                link = FakeLink(clock, complete_all)
                client = self.make_uploader(link, clock)
                with self.assertRaises(uploader.UpdatePlanError):
                    client.upload(image(), registry_entry())
                self.assertEqual(link.attempts, [])

    def test_receive_that_never_advances_time_is_bounded(self):
        class StalledLink(FakeLink):
            def receive(self, timeout_s):
                return None

        clock = FakeClock()
        link = StalledLink(clock, complete_all)
        client = self.make_uploader(link, clock)
        with self.assertRaises(uploader.UploadError) as caught:
            client.upload(LiveImage(), registry_entry())
        self.assertTrue(caught.exception.uncertain)
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ABORT"])

    def test_transport_mode_is_reported_without_hardware_claim(self):
        clock = FakeClock()
        client = self.make_uploader(FakeLink(clock, complete_all), clock)
        report = client.upload(LiveImage(), registry_entry()).to_dict()
        self.assertEqual(report["transport_mode"], "fake")
        self.assertFalse(report["hardware_validated"])


class LiveEntryPointTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.image = self.root / "image.hex"
        self.image.write_text(":00000001FF\n", encoding="ascii")
        self.registry = self.root / "registry.json"
        self.registry.write_text(json.dumps({"version": 1, "entries": [registry_entry()]}), encoding="utf-8")

    def tearDown(self):
        self.temp.cleanup()

    def test_dry_run_cli_never_calls_live_entry_point(self):
        opener = mock.Mock(side_effect=AssertionError("must not open a transport"))
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                mock.patch.object(uploader, "validate_image", return_value=Image()):
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                status = uploader.main([
                    "--dry-run", "--image", str(self.image),
                    "--registry", str(self.registry), "--uid", UID,
                ])
        self.assertEqual(status, 0)
        opener.assert_not_called()
        self.assertIn("PLAN_ONLY_NOT_FLASHABLE", output.getvalue())

    def test_dry_run_cli_can_select_the_target_by_node(self):
        opener = mock.Mock(side_effect=AssertionError("must not open a transport"))
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                mock.patch.object(uploader, "validate_image", return_value=Image()):
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                status = uploader.main([
                    "--dry-run", "--image", str(self.image),
                    "--registry", str(self.registry), "--node", "1",
                ])
        self.assertEqual(status, 0)
        opener.assert_not_called()
        plan = json.loads(output.getvalue())
        self.assertEqual(plan["uid"], UID)
        self.assertEqual(plan["node"], 1)
        self.assertEqual(plan["service_label"], 1)
        self.assertEqual(plan["pictured_motor"], 1)

    def test_uid_and_node_selector_are_mutually_exclusive_and_required(self):
        for argv in ([], ["--uid", UID, "--node", "1"]):
            with self.subTest(argv=argv):
                with contextlib.redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit):
                        uploader.main(["--dry-run", "--image", str(self.image),
                                       "--registry", str(self.registry)] + argv)

    def test_an_unknown_or_ambiguous_selector_is_rejected_in_planning(self):
        for kwargs in ({"node": 2}, {"node": 0}, {"node": 7},
                       {"uid": UID, "node": 1}, {}):
            with self.subTest(kwargs=kwargs):
                with self.assertRaises(uploader.UpdatePlanError):
                    uploader.make_dry_run(self.image, self.registry, **kwargs)
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                uploader.main(["--dry-run", "--image", str(self.image),
                               "--registry", str(self.registry), "--node", "2"])

    def test_select_target_node_uses_the_registry_mapping(self):
        registry = uploader.load_registry(self.registry)
        self.assertEqual(uploader.select_target_node(registry, 1)["uid"], UID)
        self.assertEqual(uploader.select_target_entry(registry, node=1)["uid"], UID)
        self.assertEqual(uploader.select_target_entry(registry, uid=UID)["node"], 1)
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.select_target_node(registry, 2)
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.select_target_entry(registry)
        duplicated = {"version": 1, "entries": [registry_entry(),
                                                 registry_entry(uid="AABBCCDDEEFF00")]}
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.select_target_node(duplicated, 1)

    def test_live_upload_resolves_the_target_by_node(self):
        clock = FakeClock()
        fake_link = FakeLink(clock, complete_all)
        opener = mock.Mock(return_value=fake_link)
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                mock.patch.object(uploader, "validate_image", return_value=LiveImage()), \
                mock.patch.object(uploader.time, "monotonic", clock):
            report = uploader.run_live_upload(
                image_path=self.image, registry_path=self.registry,
                node=1, connect="udp:127.0.0.1:14550", device=FC_DEVICE)
        opener.assert_called_once()
        self.assertEqual((report.uid, report.node), (UID, 1))
        self.assertEqual([request.node for request in fake_link.attempts],
                         [1] * len(fake_link.attempts))
        self.assertEqual(report.completed_commands[0], "BEGIN")

    def test_live_upload_with_an_unknown_node_sends_nothing(self):
        opener = mock.Mock(side_effect=AssertionError("must not open a transport"))
        with mock.patch.object(uploader, "open_mavlink_link", opener):
            for kwargs in ({"node": 2}, {"node": 7}, {}):
                with self.subTest(kwargs=kwargs):
                    with self.assertRaises(uploader.UpdatePlanError):
                        uploader.run_live_upload(
                            image_path=self.image, registry_path=self.registry,
                            connect="udp:127.0.0.1:14550", device=FC_DEVICE,
                            **kwargs)
        opener.assert_not_called()

    def test_cli_without_explicit_mode_is_rejected(self):
        opener = mock.Mock(side_effect=AssertionError("must not open a transport"))
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                uploader.main([
                    "--image", str(self.image), "--registry", str(self.registry),
                    "--uid", UID,
                ])
        opener.assert_not_called()

    def test_live_cli_requires_connect_and_device(self):
        opener = mock.Mock(side_effect=AssertionError("must not open a transport"))
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                uploader.main([
                    "--live", "--image", str(self.image),
                    "--registry", str(self.registry), "--uid", UID,
                ])
            with self.assertRaises(SystemExit):
                uploader.main([
                    "--live", "--connect", "udp:127.0.0.1:14550",
                    "--image", str(self.image), "--registry", str(self.registry),
                    "--uid", UID,
                ])
        opener.assert_not_called()

    def test_live_cli_rejects_non_serial3_device_before_open(self):
        opener = mock.Mock(side_effect=AssertionError("must not open a transport"))
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                contextlib.redirect_stderr(io.StringIO()):
            for device in (0, 1, 2, 3, 100, 102, 104, 109):
                with self.subTest(device=device):
                    with self.assertRaises(SystemExit):
                        uploader.main([
                            "--live", "--connect", "udp:127.0.0.1:14550",
                            "--device", str(device), "--image", str(self.image),
                            "--registry", str(self.registry), "--uid", UID,
                        ])
        opener.assert_not_called()

    def test_live_cli_uses_injected_link_and_reports_software_only(self):
        clock = FakeClock()
        fake_link = FakeLink(clock, complete_all)
        opener = mock.Mock(return_value=fake_link)
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                mock.patch.object(uploader, "validate_image", return_value=LiveImage()), \
                mock.patch.object(uploader.time, "monotonic", clock):
            output = io.StringIO()
            errors = io.StringIO()
            with contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
                status = uploader.main([
                    "--live", "--connect", "udp:127.0.0.1:14550",
                    "--device", "103", "--image", str(self.image),
                    "--registry", str(self.registry), "--uid", UID,
                ])
        self.assertEqual(status, 0)
        opener.assert_called_once()
        self.assertTrue(fake_link.closed)
        self.assertIn("completed RUN", errors.getvalue())
        report = json.loads(output.getvalue())
        self.assertEqual(report["mode"], "live-typed-serial-control")
        self.assertEqual(report["transport_mode"], "mavlink-live")
        self.assertEqual(report["completed_commands"],
                         ["BEGIN", "ERASE"] +
                         ["DATA:%d" % sequence for sequence in range(1, 25)] +
                         ["VERIFY", "RUN"])
        self.assertFalse(report["hardware_validated"])
        self.assertFalse(report["esc_bus_validated"])
        self.assertFalse(report["fc_transfer_validated"])
        self.assertFalse(report["six_lock_acknowledgements_observed"])
        self.assertFalse(report["hello_enter_observed"])
        self.assertEqual(command_names(fake_link.attempts),
                         ["BEGIN", "ERASE"] +
                         ["DATA:%d" % sequence for sequence in range(1, 25)] +
                         ["VERIFY", "RUN"])

    def run_live_upload_with_link(self, link):
        opener = mock.Mock(return_value=link)
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                mock.patch.object(uploader, "validate_image", return_value=LiveImage()), \
                mock.patch.object(uploader.time, "monotonic", link.clock):
            report = uploader.run_live_upload(
                image_path=self.image,
                registry_path=self.registry,
                uid=UID,
                connect="udp:127.0.0.1:14550",
                device=FC_DEVICE,
            )
        opener.assert_called_once()
        return report

    def test_live_upload_accepts_fc_target_replies_over_gcs_source_forgeries(self):
        clock = FakeClock()

        def responder(request):
            # Same shape as the FC answer, but sent with this GCS's own IDs.
            return [completed(request, source=GCS_SOURCE)] + complete_all(request)

        link = FakeLink(clock, responder)
        report = self.run_live_upload_with_link(link)
        self.assertEqual(report.transport_mode, "mavlink-live")
        self.assertEqual(report.completed_commands,
                         ("BEGIN", "ERASE") +
                         tuple("DATA:%d" % sequence for sequence in range(1, 25)) +
                         ("VERIFY", "RUN"))
        self.assertEqual(report.ignored_replies, len(link.attempts))
        self.assertTrue(link.closed)

    def test_live_upload_rejects_a_full_reply_pair_from_gcs_source_ids(self):
        clock = FakeClock()

        def responder(request):
            return [queued(request, source=GCS_SOURCE),
                    completed(request, source=GCS_SOURCE)]

        link = FakeLink(clock, responder)
        with self.assertRaises(uploader.UploadError) as caught:
            self.run_live_upload_with_link(link)
        self.assertEqual(caught.exception.stage, "BEGIN")
        self.assertTrue(caught.exception.uncertain)
        self.assertEqual(command_names(link.attempts), ["BEGIN", "ABORT"])
        self.assertTrue(link.closed)

    def test_live_cli_reports_uncertain_failure_without_success_claim(self):
        clock = FakeClock()
        fake_link = FakeLink(clock, fail_at("ERASE"))
        opener = mock.Mock(return_value=fake_link)
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                mock.patch.object(uploader, "validate_image", return_value=LiveImage()), \
                mock.patch.object(uploader.time, "monotonic", clock):
            output = io.StringIO()
            errors = io.StringIO()
            with contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
                status = uploader.main([
                    "--live", "--connect", "udp:127.0.0.1:14550",
                    "--device", "103", "--image", str(self.image),
                    "--registry", str(self.registry), "--uid", UID,
                ])
        self.assertEqual(status, 1)
        payload = json.loads(output.getvalue())
        self.assertEqual(payload["stage"], "ERASE")
        self.assertTrue(payload["uncertain"])
        self.assertEqual(payload["cleanup"]["status"], "COMPLETED")
        self.assertFalse(payload["hardware_validated"])
        self.assertFalse(payload["esc_bus_validated"])
        self.assertFalse(payload["fc_transfer_validated"])
        self.assertFalse(payload["six_lock_acknowledgements_observed"])
        self.assertFalse(payload["hello_enter_observed"])
        self.assertTrue(fake_link.closed)

    def test_mavlink_adapter_sends_zero_flags_baudrate_and_timeout(self):
        mavfile = FakeMavfile()
        link = uploader.MavlinkSerialControlLink(mavfile, 255, 190, 1, 1)
        self.assertEqual(mavfile.target_system, 1)
        self.assertEqual(mavfile.target_component, 1)

        begin = uploader.SessionRequest(uploader.SESSION_BEGIN, 1, UID_BYTES)
        payload = begin.encode()
        link.send(FC_DEVICE, payload)
        self.assertEqual(
            mavfile.mav.sent,
            [(FC_DEVICE, 0, 0, 0, len(payload),
              payload + bytes(uploader.SERIAL_CONTROL_MAX_DATA - len(payload)))],
        )
        with self.assertRaises(ValueError):
            link.send(FC_DEVICE, b"\x00" * 9)
        self.assertEqual(len(mavfile.mav.sent), 1)

        reply_data = make_result(begin, uploader.RESULT_COMPLETED).data

        class FakeMessage:
            device = FC_DEVICE
            flags = uploader.SERIAL_CONTROL_FLAG_REPLY
            baudrate = 0
            timeout = 0
            count = 20
            data = list(reply_data) + [0] * (uploader.SERIAL_CONTROL_MAX_DATA - len(reply_data))

            def get_srcSystem(self):
                return 1

            def get_srcComponent(self):
                return 1

        mavfile.reply = FakeMessage()
        message = link.receive(0.5)
        self.assertEqual(message.device, FC_DEVICE)
        self.assertEqual(message.flags, uploader.SERIAL_CONTROL_FLAG_REPLY)
        self.assertEqual(message.count, 20)
        self.assertEqual(message.data, bytes(reply_data))
        self.assertEqual(message.source_system, 1)
        self.assertEqual(message.source_component, 1)
        self.assertTrue(uploader.parse_result_reply(
            message, FC_DEVICE, FC_SOURCE).matches(begin))
        self.assertEqual(mavfile.kwargs["type"], "SERIAL_CONTROL")
        self.assertTrue(mavfile.kwargs["blocking"])
        self.assertEqual(mavfile.kwargs["timeout"], 0.5)

        mavfile.reply = None
        self.assertIsNone(link.receive(0.0))
        self.assertFalse(mavfile.kwargs["blocking"])
        self.assertIsNone(mavfile.kwargs["timeout"])

        link.close()
        self.assertTrue(mavfile.closed)

    @unittest.skipIf(pymavlink_mavutil is None, "pymavlink is not installed")
    def test_mavlink_adapter_uses_real_pymavlink_objects_without_a_port(self):
        mavutil = pymavlink_mavutil

        class MemoryMavfile(mavutil.mavfile):
            def __init__(self, source_system, source_component):
                self.written = bytearray()
                self.incoming = bytearray()
                self.was_closed = False
                super().__init__(None, "memory:",
                                 source_system=source_system,
                                 source_component=source_component)

            def write(self, buf):
                self.written.extend(buf)

            def recv(self, n=None):
                if not self.incoming:
                    return b""
                if n is None or n > len(self.incoming):
                    n = len(self.incoming)
                chunk = bytes(self.incoming[:n])
                del self.incoming[:n]
                return chunk

            def close(self):
                self.was_closed = True

        mavfile = MemoryMavfile(*GCS_SOURCE)
        link = uploader.MavlinkSerialControlLink(mavfile, *GCS_SOURCE, *FC_SOURCE)
        self.assertEqual((mavfile.target_system, mavfile.target_component), FC_SOURCE)

        erase = uploader.TransferRequest(
            uploader.TRANSFER_ERASE, 3, UID_BYTES,
            image_length=IMAGE_LENGTH, image_crc32=0xCBF43926,
            image_origin=IMAGE_ORIGIN, image_abi=IMAGE_ABI,
        )
        link.send(FC_DEVICE, erase.encode())

        parser = mavutil.mavlink.MAVLink(None)
        parser.robust_parsing = True
        sent = parser.parse_buffer(bytes(mavfile.written))
        self.assertEqual(len(sent), 1)
        message = sent[0]
        self.assertEqual(message.get_type(), "SERIAL_CONTROL")
        self.assertEqual(
            (message.device, message.flags, message.timeout,
             message.baudrate, message.count),
            (FC_DEVICE, 0, 0, 0, len(erase.encode())),
        )
        self.assertEqual(bytes(message.data[:message.count]), erase.encode())
        self.assertEqual(len(message.data), uploader.SERIAL_CONTROL_MAX_DATA)
        self.assertEqual(
            (message.get_srcSystem(), message.get_srcComponent()), GCS_SOURCE)

        class Sink:
            def __init__(self):
                self.buf = bytearray()

            def write(self, buf):
                self.buf.extend(buf)

            def flush(self):
                pass

        begin = uploader.SessionRequest(uploader.SESSION_BEGIN, 1, UID_BYTES)
        reply = make_result(begin, uploader.RESULT_COMPLETED)
        sink = Sink()
        fc_mav = mavutil.mavlink.MAVLink(sink, srcSystem=FC_SOURCE[0],
                                        srcComponent=FC_SOURCE[1])
        fc_mav.serial_control_send(
            FC_DEVICE, uploader.SERIAL_CONTROL_FLAG_REPLY, 0, 0,
            len(reply.data),
            list(reply.data) + [0] * (uploader.SERIAL_CONTROL_MAX_DATA - len(reply.data)),
        )
        mavfile.incoming.extend(sink.buf)

        converted = link.receive(0.5)
        self.assertEqual(converted.device, FC_DEVICE)
        self.assertEqual(converted.flags, uploader.SERIAL_CONTROL_FLAG_REPLY)
        self.assertEqual(converted.count, len(reply.data))
        self.assertEqual(converted.data, reply.data)
        self.assertEqual((converted.source_system, converted.source_component),
                         FC_SOURCE)
        self.assertTrue(uploader.parse_result_reply(
            converted, FC_DEVICE, FC_SOURCE).matches(begin))

        link.close()
        self.assertTrue(mavfile.was_closed)

    def test_missing_pymavlink_fails_before_opening_anything(self):
        with mock.patch.dict(sys.modules, {"pymavlink": None}):
            with self.assertRaises(uploader.UploadTransportError):
                uploader.open_mavlink_link("udp:127.0.0.1:14550")


class ParameterPreflightTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.image = self.root / "image.hex"
        self.image.write_text(":00000001FF\n", encoding="ascii")
        self.registry = self.root / "registry.json"
        self.registry.write_text(json.dumps({"version": 1, "entries": [registry_entry()]}), encoding="utf-8")

    def tearDown(self):
        self.temp.cleanup()

    def run_live(self, mavfile, device=FC_DEVICE):
        package, mavutil = fake_mavutil(mavfile)
        with mock.patch.dict(sys.modules, {"pymavlink": package,
                                           "pymavlink.mavutil": mavutil}), \
                mock.patch.object(uploader, "validate_image", return_value=LiveImage()), \
                mock.patch.object(uploader.time, "monotonic", mavfile.clock):
            return uploader.run_live_upload(
                image_path=self.image,
                registry_path=self.registry,
                uid=UID,
                connect="udp:127.0.0.1:14550",
                device=device,
            )

    @staticmethod
    def respond_with_results(mavfile):
        def respond(device, count, payload):
            request = uploader.parse_typed_request(payload)
            if request is None:
                return
            for message in complete_all(request):
                mavfile.inbox.append(FakeSerialControlReply(message))
        mavfile.mav.on_serial_control = respond

    def assert_preflight_fails(self, param_reply):
        clock = FakeClock()
        mavfile = PreflightMavfile(clock, FakeHeartbeat(), param_reply)
        with self.assertRaises(uploader.UploadTransportError) as caught:
            self.run_live(mavfile)
        self.assertEqual(caught.exception.stage, "PARAM_PREFLIGHT")
        self.assertEqual(mavfile.mav.param_calls,
                         [(1, 1, b"SERIAL3_PROTOCOL", -1)])
        self.assertEqual(mavfile.mav.sent, [])
        self.assertTrue(mavfile.closed)
        return caught.exception

    def test_non_serial3_device_is_rejected_before_open(self):
        opener = mock.Mock(side_effect=AssertionError("must not open a transport"))
        with mock.patch.object(uploader, "open_mavlink_link", opener):
            for device in (0, 1, 2, 3, 100, 102, 104, 109):
                with self.subTest(device=device):
                    with self.assertRaises(uploader.RequestError):
                        uploader.run_live_upload(
                            image_path=self.image,
                            registry_path=self.registry,
                            uid=UID,
                            connect="udp:127.0.0.1:14550",
                            device=device,
                        )
        opener.assert_not_called()

    def test_live_device_and_parameter_constants_are_pinned(self):
        self.assertEqual(uploader.SERIAL_CONTROL_SERIAL3, 103)
        self.assertEqual(uploader.LIVE_CONTROL_DEVICE, 103)
        self.assertEqual(uploader.validate_fc_device(103), 103)
        self.assertEqual(uploader.SERIAL3_PROTOCOL_PARAM_ID,
                         b"SERIAL3_PROTOCOL")
        self.assertEqual(len(uploader.SERIAL3_PROTOCOL_PARAM_ID), 16)
        self.assertEqual(uploader.SERIAL_PROTOCOL_ESCBASE, 52)

    def test_serial3_protocol_52_is_requested_as_bytes_before_typed_begin(self):
        clock = FakeClock()
        mavfile = PreflightMavfile(
            clock, FakeHeartbeat(), FakeParamValue(b"SERIAL3_PROTOCOL", 52.0))
        self.respond_with_results(mavfile)

        report = self.run_live(mavfile)

        self.assertEqual(mavfile.mav.param_calls,
                         [(1, 1, b"SERIAL3_PROTOCOL", -1)])
        param_id = mavfile.mav.param_calls[0][2]
        self.assertIsInstance(param_id, bytes)
        self.assertEqual(len(param_id), 16)
        self.assertEqual([event[0] for event in mavfile.mav.events[:2]],
                         ["param_request", "serial_control"])
        first_request = uploader.parse_typed_request(mavfile.mav.events[1][2])
        self.assertIsInstance(first_request, uploader.SessionRequest)
        self.assertEqual(first_request.command, uploader.SESSION_BEGIN)
        self.assertEqual(mavfile.mav.events[1][1], FC_DEVICE)
        self.assertEqual(report.completed_commands[0], "BEGIN")
        self.assertTrue(mavfile.closed)

    def test_non_52_protocol_fails_closed_without_serial_control(self):
        for value in (51, 53, 52.0001, "52", None, True):
            with self.subTest(value=value):
                self.assert_preflight_fails(
                    FakeParamValue(b"SERIAL3_PROTOCOL", value))

    def test_parameter_from_non_target_fc_fails_closed(self):
        for source in ((2, 1), (1, 2), (2, 2)):
            with self.subTest(source=source):
                self.assert_preflight_fails(
                    FakeParamValue(b"SERIAL3_PROTOCOL", 52.0, source=source))

    def test_parameter_timeout_fails_closed_without_serial_control(self):
        self.assert_preflight_fails(None)

    def test_other_parameter_then_timeout_fails_closed(self):
        self.assert_preflight_fails(FakeParamValue(b"OTHER_PARAM", 52.0))

    def test_param_id_text_trims_nul_and_decodes_ascii(self):
        self.assertEqual(uploader.param_id_text(b"SERIAL3_PROTOCOL"),
                         "SERIAL3_PROTOCOL")
        self.assertEqual(uploader.param_id_text(b"SERIAL3_PROTOCOL\x00\x00"),
                         "SERIAL3_PROTOCOL")
        self.assertEqual(uploader.param_id_text(list(b"SERIAL3_PROTOCOL\x00")),
                         "SERIAL3_PROTOCOL")
        self.assertEqual(uploader.param_id_text("SERIAL3_PROTOCOL\x00"),
                         "SERIAL3_PROTOCOL")
        self.assertEqual(uploader.param_id_text(b"\xffSERIAL3_PROTOCOL"), "")
        self.assertEqual(uploader.param_id_text(None), "")

    @unittest.skipIf(pymavlink_mavutil is None, "pymavlink is not installed")
    def test_real_pymavlink_param_request_and_value_preflight_without_a_port(self):
        mavutil = pymavlink_mavutil

        class MemoryMavfile(mavutil.mavfile):
            def __init__(self, source_system, source_component):
                self.written = bytearray()
                self.incoming = bytearray()
                self.was_closed = False
                super().__init__(None, "memory:",
                                 source_system=source_system,
                                 source_component=source_component)

            def write(self, buf):
                self.written.extend(buf)

            def recv(self, n=None):
                if not self.incoming:
                    return b""
                if n is None or n > len(self.incoming):
                    n = len(self.incoming)
                chunk = bytes(self.incoming[:n])
                del self.incoming[:n]
                return chunk

            def close(self):
                self.was_closed = True

        class Sink:
            def __init__(self):
                self.buf = bytearray()

            def write(self, buf):
                self.buf.extend(buf)

            def flush(self):
                pass

        mavfile = MemoryMavfile(*GCS_SOURCE)
        sink = Sink()
        fc_mav = mavutil.mavlink.MAVLink(sink, srcSystem=FC_SOURCE[0],
                                        srcComponent=FC_SOURCE[1])
        fc_mav.heartbeat_send(
            mavutil.mavlink.MAV_TYPE_QUADROTOR,
            mavutil.mavlink.MAV_AUTOPILOT_ARDUPILOTMEGA,
            0, 0, mavutil.mavlink.MAV_STATE_STANDBY)
        fc_mav.param_value_send(
            b"SERIAL3_PROTOCOL", 52.0,
            mavutil.mavlink.MAV_PARAM_TYPE_REAL32, 1, 0)
        mavfile.incoming.extend(sink.buf)

        with mock.patch.object(mavutil, "mavlink_connection",
                               return_value=mavfile) as opener, \
                mock.patch.object(uploader.time, "monotonic", FakeClock()):
            link = uploader.open_mavlink_link("memory:",
                                              heartbeat_timeout_s=1.0)
        opener.assert_called_once()
        self.assertEqual((link.target_system, link.target_component), FC_SOURCE)

        parser = mavutil.mavlink.MAVLink(None)
        parser.robust_parsing = True
        sent = parser.parse_buffer(bytes(mavfile.written))
        self.assertEqual(len(sent), 1)
        request = sent[0]
        self.assertEqual(request.get_type(), "PARAM_REQUEST_READ")
        self.assertEqual((request.target_system, request.target_component),
                         FC_SOURCE)
        self.assertEqual(request.param_id, "SERIAL3_PROTOCOL")
        self.assertEqual(request._param_id_raw, b"SERIAL3_PROTOCOL")
        self.assertEqual(request.param_index, -1)

        link.close()
        self.assertTrue(mavfile.was_closed)


if __name__ == "__main__":
    unittest.main()
