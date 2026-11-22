#!/usr/bin/env python3
"""Host-only tests for the ESC provisioning CLI.
AP_FLAKE8_CLEAN

Every transport here is injected: no port, no MAVLink socket, no hardware.
The tests pin the provisioning wire bytes, the 20-byte ``0x02E2`` reply
handling, multi-round discovery merge/duplicate rules, IDENTIFY/ASSIGN
completion rules, the interactive wizard's registry output (validated against
``uid_registry.schema.json`` and re-read by the uploader's own loader), and
that ``--dry-run`` never opens a transport.
"""

import contextlib
import io
import json
import re
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import provision_esc as provision
import upload_serial_control as uploader

UID_A = "01020304050607"
UID_B = "11121314151617"
UID_C = "21222324252627"
UID_A_BYTES = bytes.fromhex(UID_A)
UID_B_BYTES = bytes.fromhex(UID_B)
UID_C_BYTES = bytes.fromhex(UID_C)
FC_DEVICE = uploader.SERIAL_CONTROL_SERIAL3
FC_SOURCE = (1, 1)
GCS_SOURCE = (255, 190)
SCHEMA_PATH = Path(__file__).with_name("uid_registry.schema.json")

DISCOVER = provision.PROV_DISCOVER
IDENTIFY = provision.PROV_IDENTIFY
ASSIGN = provision.PROV_ASSIGN
QUEUED = uploader.RESULT_QUEUED
COMPLETED = uploader.RESULT_COMPLETED
REJECTED = uploader.RESULT_REJECTED
FAILED = uploader.RESULT_FAILED
TIMEOUT = uploader.RESULT_TIMEOUT
DISCOVERED = provision.RESULT_DISCOVERED
MODE_BOOTLOADER = 1
MODE_BOOTAPP = 2


# --- schema validation (no jsonschema dependency in this tree) -------------

_JSON_TYPES = {"object": dict, "array": list, "string": str, "integer": int}


def _check_schema(schema, value, path="$"):
    errors = []
    expected = schema.get("type")
    if expected is not None:
        if expected == "integer" and isinstance(value, bool):
            return ["%s must be an integer" % path]
        if not isinstance(value, _JSON_TYPES[expected]):
            return ["%s must be a %s" % (path, expected)]
    if "const" in schema and value != schema["const"]:
        errors.append("%s must equal %r" % (path, schema["const"]))
    if "minimum" in schema and value < schema["minimum"]:
        errors.append("%s must be >= %d" % (path, schema["minimum"]))
    if "maximum" in schema and value > schema["maximum"]:
        errors.append("%s must be <= %d" % (path, schema["maximum"]))
    if "minLength" in schema and len(value) < schema["minLength"]:
        errors.append("%s is shorter than %d" % (path, schema["minLength"]))
    if "pattern" in schema and not re.fullmatch(schema["pattern"], value):
        errors.append("%s does not match %s" % (path, schema["pattern"]))
    if isinstance(value, dict):
        properties = schema.get("properties", {})
        for key in schema.get("required", []):
            if key not in value:
                errors.append("%s misses %r" % (path, key))
        if schema.get("additionalProperties") is False:
            for key in value:
                if key not in properties:
                    errors.append("%s has unexpected key %r" % (path, key))
        for key, spec in properties.items():
            if key in value:
                errors.extend(_check_schema(spec, value[key], "%s.%s" % (path, key)))
    if isinstance(value, list) and "items" in schema:
        for index, item in enumerate(value):
            errors.extend(_check_schema(schema["items"], item,
                                        "%s[%d]" % (path, index)))
    return errors


def schema_errors(registry):
    schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))
    return _check_schema(schema, registry)


# --- injected link ---------------------------------------------------------

class FakeClock:
    def __init__(self):
        self.now = 0.0

    def __call__(self):
        return self.now

    def advance(self, seconds):
        self.now += seconds


class FakeTransport:
    """A ``SerialControlTransport`` that never opens a port."""

    def __init__(self, clock, responder=None):
        self.clock = clock
        self.responder = responder
        self.attempts = []
        self.sent = []
        self.queue = []
        self.closed = False
        self.target_system = FC_SOURCE[0]
        self.target_component = FC_SOURCE[1]

    def send(self, device, payload):
        request = provision.parse_prov_request(payload)
        if request is None:
            raise AssertionError("test transport received a non-provisioning payload")
        self.attempts.append(request)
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


def prov_message(command, *, status, node=0, uid=b"\x00" * 7, sequence=0,
                 length=0, esc_status=0xFF, device=FC_DEVICE,
                 flags=uploader.SERIAL_CONTROL_FLAG_REPLY, source=FC_SOURCE):
    data = bytearray(20)
    data[0] = 0xE2
    data[1] = uploader.UPDATE_ENVELOPE_VERSION
    data[2] = command
    data[3] = node
    data[4:11] = uid
    data[11] = status
    data[12:14] = sequence.to_bytes(2, "little")
    data[17:19] = length.to_bytes(2, "little")
    data[19] = esc_status
    return uploader.SerialControlMessage(
        device=device, flags=flags, baudrate=0, timeout=0, count=20,
        data=bytes(data), source_system=source[0], source_component=source[1])


def discovery_results(seed, announcements):
    """QUEUED, one DISCOVERED per announcement, then COMPLETED."""
    results = [prov_message(DISCOVER, status=QUEUED, length=seed)]
    for uid, node, mode in announcements:
        results.append(prov_message(DISCOVER, status=DISCOVERED, node=node,
                                    uid=uid, sequence=mode, length=seed))
    results.append(prov_message(DISCOVER, status=COMPLETED, length=seed))
    return results


def discovery_responder(by_seed):
    def responder(request):
        assert isinstance(request, provision.ProvDiscoverRequest)
        return discovery_results(request.seed, by_seed.get(request.seed, ()))
    return responder


def identify_results(request, *, status=COMPLETED, esc_status=0, uid=None):
    return [
        # The admission event may leave the UID blank; the terminal echoes it.
        prov_message(IDENTIFY, status=QUEUED, length=request.duration_100ms),
        prov_message(IDENTIFY, status=status, node=1, esc_status=esc_status,
                     uid=request.uid if uid is None else uid),
    ]


def assign_results(request, *, status=COMPLETED, node=None, esc_status=0):
    return [
        prov_message(ASSIGN, status=QUEUED, length=request.new_node),
        prov_message(ASSIGN, status=status, uid=request.uid,
                     node=request.new_node if node is None else node,
                     esc_status=esc_status),
    ]


def wizard_responder(announcements):
    """Answer discovery, identify and assign for a complete wizard session."""

    def responder(request):
        if isinstance(request, provision.ProvDiscoverRequest):
            return discovery_results(request.seed, announcements)
        if isinstance(request, provision.ProvIdentifyRequest):
            return identify_results(request)
        return assign_results(request)

    return responder


def make_client(clock, responder, *, expected_source=FC_SOURCE):
    transport = FakeTransport(clock, responder)
    client = provision.ProvisioningClient(transport, FC_DEVICE, clock=clock,
                                          expected_source=expected_source)
    return client, transport


def requests_of(transport, kind):
    return [request for request in transport.attempts if isinstance(request, kind)]


class ProvisionTestBase(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.clock = FakeClock()

    def tearDown(self):
        self.temp.cleanup()


# --- wire codecs ----------------------------------------------------------

class RequestCodecTests(unittest.TestCase):
    def test_discover_request_is_the_seven_byte_contract(self):
        request = provision.ProvDiscoverRequest(0x1234, 16, 10)
        payload = request.encode()
        self.assertEqual(payload, struct.pack("<HBHBB", 0x02E1, 8, 0x1234, 16, 10))
        self.assertEqual(payload, bytes.fromhex("E102083412100A"))
        self.assertEqual(len(payload), provision.PROV_DISCOVER_LEN)
        self.assertEqual(provision.parse_prov_request(payload), request)
        self.assertEqual(provision.prov_request_label(request), "PROV_DISCOVER")

    def test_identify_request_is_the_twelve_byte_contract(self):
        request = provision.ProvIdentifyRequest(UID_A_BYTES, 30)
        payload = request.encode()
        self.assertEqual(payload, struct.pack("<HB7sBB", 0x02E1, 9, UID_A_BYTES, 30, 0))
        self.assertEqual(payload.hex().upper(), "E10209" + UID_A + "1E00")
        self.assertEqual(len(payload), provision.PROV_IDENTIFY_LEN)
        self.assertEqual(provision.parse_prov_request(payload), request)
        self.assertEqual(request.queue_length, 30)

    def test_assign_request_is_the_twelve_byte_contract(self):
        request = provision.ProvAssignRequest(UID_B_BYTES, 6)
        payload = request.encode()
        self.assertEqual(payload, struct.pack("<HB7sBB", 0x02E1, 10, UID_B_BYTES, 6, 0))
        self.assertEqual(payload.hex().upper(), "E1020A" + UID_B + "0600")
        self.assertEqual(len(payload), provision.PROV_ASSIGN_LEN)
        self.assertEqual(provision.parse_prov_request(payload), request)
        self.assertEqual(request.queue_length, 6)

    def test_request_fields_are_range_checked(self):
        for kwargs in ({"seed": 0}, {"seed": 0x10000},
                       {"seed": 1, "slot_count": 0},
                       {"seed": 1, "slot_count": 33},
                       {"seed": 1, "slot_ms": 0},
                       {"seed": 1, "slot_ms": 21}):
            with self.subTest(kwargs=kwargs):
                with self.assertRaises(provision.ProvRequestError):
                    provision.ProvDiscoverRequest(**kwargs)
        for duration in (0, 51):
            with self.subTest(duration=duration):
                with self.assertRaises(provision.ProvRequestError):
                    provision.ProvIdentifyRequest(UID_A_BYTES, duration)
        with self.assertRaises(provision.ProvRequestError):
            provision.ProvIdentifyRequest(UID_A_BYTES, 30, rsv=1)
        for node in (0, 7):
            with self.subTest(node=node):
                with self.assertRaises(provision.ProvRequestError):
                    provision.ProvAssignRequest(UID_A_BYTES, node)
        with self.assertRaises(provision.ProvRequestError):
            provision.ProvAssignRequest(UID_A_BYTES, 1, rsv=1)
        with self.assertRaises(uploader.RequestError):
            provision.ProvAssignRequest(b"\x00" * 7, 1)

    def test_parse_prov_request_accepts_only_contract_shapes(self):
        discover = provision.ProvDiscoverRequest(1)
        identify = provision.ProvIdentifyRequest(UID_A_BYTES, 10)
        assign = provision.ProvAssignRequest(UID_A_BYTES, 1)
        rejects = [
            b"",
            b"\xE1\x02",
            bytes.fromhex("E10108") + discover.encode()[3:],       # v1 word
            discover.encode()[:-1],                                # short
            discover.encode() + b"\x00",                           # long
            identify.encode()[:-2] + b"\x00\x01",                  # rsv != 0
            assign.encode()[:-2] + b"\x00\x01",                    # rsv != 0
            bytes.fromhex("E1020B") + b"\x00" * 9,                 # unknown command
        ]
        for payload in rejects:
            with self.subTest(payload=payload.hex()):
                self.assertIsNone(provision.parse_prov_request(payload))
        self.assertIsNotNone(provision.parse_prov_request(assign.encode()))

    def test_update_and_provision_parsers_are_disjoint(self):
        update_begin = uploader.SessionRequest(uploader.SESSION_BEGIN,
                                             1, UID_A_BYTES).encode()
        update_data = uploader.TransferRequest(
            uploader.TRANSFER_DATA, 1, UID_A_BYTES, sequence=1, offset=0,
            chunk=b"\x01").encode()
        prov = [provision.ProvDiscoverRequest(1),
                provision.ProvIdentifyRequest(UID_A_BYTES, 10),
                provision.ProvAssignRequest(UID_A_BYTES, 1)]
        for request in prov:
            with self.subTest(label=provision.prov_request_label(request)):
                self.assertIsNone(uploader.parse_typed_request(request.encode()))
        for payload in (update_begin, update_data):
            self.assertIsNone(provision.parse_prov_request(payload))

    def test_duration_is_rounded_up_into_100ms_units(self):
        self.assertEqual(provision.duration_100ms(3.0), 30)
        self.assertEqual(provision.duration_100ms(0.1), 1)
        self.assertEqual(provision.duration_100ms(0.11), 2)
        self.assertEqual(provision.duration_100ms(5.0), 50)
        for value in (0, 0.0, -1, 5.01, True):
            with self.subTest(value=value):
                with self.assertRaises(provision.ProvRequestError):
                    provision.duration_100ms(value)

    def test_plan_seeds_are_distinct_and_nonzero(self):
        self.assertEqual(provision.plan_seeds(4), (1, 2, 3, 4))
        self.assertEqual(provision.plan_seeds(3, 0xFFFF), (0xFFFF, 1, 2))
        for rounds in (1, 4, provision.MAX_ROUNDS):
            seeds = provision.plan_seeds(rounds, 7)
            self.assertEqual(len(set(seeds)), rounds)
            self.assertTrue(all(1 <= seed <= 0xFFFF for seed in seeds))
        with self.assertRaises(provision.ProvRequestError):
            provision.plan_seeds(0)
        with self.assertRaises(provision.ProvRequestError):
            provision.plan_seeds(provision.MAX_ROUNDS + 1)
        with self.assertRaises(provision.ProvRequestError):
            provision.plan_seeds(2, 0)

    def test_plan_discover_round_uses_one_distinct_seed_per_round(self):
        plan = provision.plan_discover(3, seed=10, slot_count=8, slot_ms=5)
        self.assertEqual([request.seed for request in plan], [10, 11, 12])
        self.assertTrue(all(len(request.encode()) == 7 for request in plan))

    def test_plan_identify_and_assign_are_the_single_request_builders(self):
        self.assertEqual(provision.plan_identify(UID_A, 2.0),
                         provision.ProvIdentifyRequest(UID_A_BYTES, 20))
        self.assertEqual(provision.plan_assign(UID_A, 4),
                         provision.ProvAssignRequest(UID_A_BYTES, 4))

    def test_discovery_timeout_covers_the_slot_schedule(self):
        self.assertEqual(provision.discover_timeout_s(16, 10), 1.0)
        self.assertAlmostEqual(provision.discover_timeout_s(32, 20), 1.14)


# --- result parsing -------------------------------------------------------

class ResultParsingTests(unittest.TestCase):
    def test_result_decode_covers_every_provisioning_status(self):
        cases = [
            (QUEUED, 0, 0),
            (COMPLETED, 1, 0),
            (REJECTED, 2, 0xFF),
            (FAILED, 3, 1),
            (TIMEOUT, 4, 1),
            (uploader.RESULT_ABORTED, 5, 0xFF),
            (DISCOVERED, 6, 0xFF),
        ]
        for status, _, esc_status in cases:
            with self.subTest(status=status):
                message = prov_message(
                    DISCOVER, status=status, length=0x1234,
                    uid=UID_A_BYTES, sequence=MODE_BOOTAPP,
                    esc_status=esc_status)
                result = provision.parse_prov_result(message, FC_DEVICE, FC_SOURCE)
                self.assertIsNotNone(result)
                self.assertEqual(result.status_name,
                                 provision.prov_status_name(status))
                self.assertEqual(result.length, 0x1234)
                self.assertEqual(result.uid_text, UID_A)
        discovered = provision.parse_prov_result(
            prov_message(DISCOVER, status=DISCOVERED, uid=UID_A_BYTES,
                         sequence=MODE_BOOTLOADER), FC_DEVICE, FC_SOURCE)
        self.assertEqual(discovered.sequence, MODE_BOOTLOADER)

    def test_unassigned_node_zero_is_a_valid_result_node(self):
        result = provision.parse_prov_result(
            prov_message(DISCOVER, status=DISCOVERED, node=0, uid=UID_A_BYTES,
                         sequence=MODE_BOOTLOADER), FC_DEVICE, FC_SOURCE)
        self.assertEqual(result.node, 0)

    def test_identify_and_assign_terminals_require_the_uid_echo(self):
        for command in (IDENTIFY, ASSIGN):
            with self.subTest(command=command):
                terminal = prov_message(command, status=COMPLETED, uid=b"\x00" * 7,
                                        node=1, esc_status=0)
                self.assertIsNone(
                    provision.parse_prov_result(terminal, FC_DEVICE, FC_SOURCE))

    def test_discovered_requires_a_uid_and_a_known_mode(self):
        self.assertIsNone(provision.parse_prov_result(
            prov_message(DISCOVER, status=DISCOVERED, sequence=MODE_BOOTLOADER),
            FC_DEVICE, FC_SOURCE))
        self.assertIsNone(provision.parse_prov_result(
            prov_message(DISCOVER, status=DISCOVERED, uid=UID_A_BYTES, sequence=9),
            FC_DEVICE, FC_SOURCE))
        self.assertIsNone(provision.parse_prov_result(
            prov_message(IDENTIFY, status=DISCOVERED, uid=UID_A_BYTES,
                         sequence=MODE_BOOTLOADER),
            FC_DEVICE, FC_SOURCE))

    def test_result_parser_rejects_foreign_and_malformed_messages(self):
        good = prov_message(DISCOVER, status=QUEUED, length=1)
        self.assertIsNotNone(provision.parse_prov_result(good, FC_DEVICE, FC_SOURCE))
        rejects = [
            prov_message(DISCOVER, status=QUEUED, length=1, device=102),
            prov_message(DISCOVER, status=QUEUED, length=1,
                         flags=0),
            prov_message(DISCOVER, status=QUEUED, length=1, source=GCS_SOURCE),
        ]
        for message in rejects:
            self.assertIsNone(provision.parse_prov_result(
                message, FC_DEVICE, FC_SOURCE))
        self.assertIsNone(provision.parse_prov_result(good, 102, FC_SOURCE))

        unknown_command = bytearray(good.data)
        unknown_command[2] = 11
        bad = uploader.SerialControlMessage(
            device=FC_DEVICE, flags=uploader.SERIAL_CONTROL_FLAG_REPLY,
            baudrate=0, timeout=0, count=20, data=bytes(unknown_command),
            source_system=FC_SOURCE[0], source_component=FC_SOURCE[1])
        self.assertIsNone(provision.parse_prov_result(bad, FC_DEVICE, FC_SOURCE))

        for mutate in (lambda data: data.__setitem__(3, 7),
                       lambda data: data.__setitem__(11, 7),
                       lambda data: data.__setitem__(0, 0xE1)):
            data = bytearray(good.data)
            mutate(data)
            broken = uploader.SerialControlMessage(
                device=FC_DEVICE, flags=uploader.SERIAL_CONTROL_FLAG_REPLY,
                baudrate=0, timeout=0, count=20, data=bytes(data),
                source_system=FC_SOURCE[0], source_component=FC_SOURCE[1])
            self.assertIsNone(provision.parse_prov_result(broken, FC_DEVICE,
                                                          FC_SOURCE))

    def test_result_dict_keeps_the_ack_status_readable(self):
        result = provision.parse_prov_result(
            prov_message(ASSIGN, status=FAILED, uid=UID_A_BYTES, node=3,
                         esc_status=3), FC_DEVICE, FC_SOURCE)
        payload = result.to_dict()
        self.assertEqual(payload["status"], "FAILED")
        self.assertEqual(payload["ack_status"], "PROV_ERR_FLASH")
        self.assertEqual(payload["esc_status"], "0x03")
        self.assertEqual(payload["uid"], UID_A)


# --- discovery ------------------------------------------------------------

class DiscoveryTests(ProvisionTestBase):
    def test_multi_round_discovery_merges_by_uid_and_flags_missing_nodes(self):
        by_seed = {
            1: [(UID_A_BYTES, 0, MODE_BOOTLOADER),
                (UID_B_BYTES, 3, MODE_BOOTAPP)],
            2: [(UID_A_BYTES, 0, MODE_BOOTLOADER),
                (UID_B_BYTES, 3, MODE_BOOTAPP),
                (UID_C_BYTES, 0, MODE_BOOTLOADER)],
        }
        client, transport = make_client(self.clock, discovery_responder(by_seed))
        report = client.discover(rounds=2, slot_count=16, slot_ms=10)

        self.assertEqual([rnd.seed for rnd in report.rounds], [1, 2])
        self.assertEqual([entry.uid_text for entry in report.entries],
                         [UID_A, UID_B, UID_C])
        self.assertEqual([entry.node for entry in report.entries], [0, 3, 0])
        self.assertEqual([entry.rounds for entry in report.entries], [2, 2, 1])
        self.assertEqual(report.entries[0].node_label, "UNASSIGNED")
        self.assertFalse(report.entries[0].assigned)
        self.assertEqual(report.entries[1].mode_name, "BootApp")
        self.assertEqual(report.duplicates, ())
        self.assertEqual(report.missing_nodes, (1, 2, 4, 5, 6))
        self.assertEqual(len(requests_of(transport, provision.ProvDiscoverRequest)), 2)
        self.assertEqual([payload for _, payload in transport.sent],
                         [request.encode() for request in
                          (provision.ProvDiscoverRequest(1, 16, 10),
                           provision.ProvDiscoverRequest(2, 16, 10))])

    def test_duplicate_uid_in_one_round_is_flagged(self):
        by_seed = {1: [(UID_A_BYTES, 1, MODE_BOOTAPP),
                       (UID_A_BYTES, 1, MODE_BOOTAPP)]}
        client, _ = make_client(self.clock, discovery_responder(by_seed))
        report = client.discover(rounds=1)
        self.assertEqual(len(report.entries), 1)
        self.assertEqual(len(report.duplicates), 1)
        self.assertIn("announced 2 times in round 1", report.duplicates[0])

    def test_two_uids_claiming_the_same_node_is_flagged(self):
        by_seed = {1: [(UID_A_BYTES, 4, MODE_BOOTAPP),
                       (UID_B_BYTES, 4, MODE_BOOTAPP)]}
        client, _ = make_client(self.clock, discovery_responder(by_seed))
        report = client.discover(rounds=1)
        self.assertEqual(len(report.duplicates), 1)
        self.assertIn("node 4 claimed by multiple UIDs", report.duplicates[0])
        self.assertIn(UID_A, report.duplicates[0])
        self.assertIn(UID_B, report.duplicates[0])

    def test_table_reports_uid_node_and_mode_plus_findings(self):
        by_seed = {1: [(UID_A_BYTES, 0, MODE_BOOTLOADER),
                       (UID_B_BYTES, 3, MODE_BOOTAPP)]}
        client, _ = make_client(self.clock, discovery_responder(by_seed))
        table = provision.format_discovery_table(client.discover(rounds=1))
        lines = table.splitlines()
        self.assertEqual(lines[0].split(), ["UID", "NODE", "MODE"])
        self.assertIn(UID_A, table)
        self.assertIn("UNASSIGNED", table)
        self.assertIn("BootApp", table)
        self.assertIn("MISSING NODE: 1, 2, 4, 5, 6", table)

    def test_no_answer_is_reported_as_an_empty_table(self):
        client, _ = make_client(self.clock, discovery_responder({}))
        report = client.discover(rounds=1)
        self.assertEqual(report.entries, ())
        self.assertEqual(len(report.missing_nodes), 6)
        self.assertIn("(no ESC answered)", provision.format_discovery_table(report))

    def test_rejected_discovery_round_fails_closed_without_replay(self):
        def responder(request):
            return [prov_message(DISCOVER, status=REJECTED, length=request.seed)]

        client, transport = make_client(self.clock, responder)
        with self.assertRaises(provision.ProvisioningError) as caught:
            client.discover(rounds=3)
        self.assertEqual(caught.exception.stage, "PROV_DISCOVER")
        self.assertEqual(len(requests_of(transport, provision.ProvDiscoverRequest)), 1)

    def test_failed_discovery_round_fails_closed(self):
        def responder(request):
            return discovery_results(request.seed, ())[:-1] + [
                prov_message(DISCOVER, status=FAILED, length=request.seed)]

        client, _ = make_client(self.clock, responder)
        with self.assertRaises(provision.ProvisioningError) as caught:
            client.discover(rounds=1)
        self.assertIn("FAILED", str(caught.exception))

    def test_discovery_timeout_is_bounded_and_uncertain(self):
        client, transport = make_client(self.clock, lambda request: [])
        with self.assertRaises(provision.ProvisioningError) as caught:
            client.discover(rounds=2, slot_count=16, slot_ms=10)
        self.assertTrue(caught.exception.uncertain)
        self.assertEqual(len(transport.attempts), 1)
        self.assertEqual(self.clock.now, provision.discover_timeout_s(16, 10))

    def test_round_results_with_another_seed_are_ignored(self):
        def responder(request):
            return (discovery_results(request.seed + 1, ((UID_A_BYTES, 1, 2),)) +
                    discovery_results(request.seed, ()))

        client, transport = make_client(self.clock, responder)
        report = client.discover(rounds=1)
        self.assertEqual(report.entries, ())
        self.assertGreater(client.ignored_replies, 0)
        self.assertEqual(len(transport.attempts), 1)

    def test_discovered_events_do_not_satisfy_the_completion_wait(self):
        def responder(request):
            return [prov_message(DISCOVER, status=QUEUED, length=request.seed),
                    prov_message(DISCOVER, status=DISCOVERED, uid=UID_A_BYTES,
                                 sequence=MODE_BOOTLOADER, length=request.seed)]

        client, _ = make_client(self.clock, responder)
        with self.assertRaises(provision.ProvisioningError) as caught:
            client.discover(rounds=1)
        self.assertTrue(caught.exception.uncertain)

    def test_replies_from_the_gcs_source_ids_are_ignored(self):
        def responder(request):
            return [prov_message(DISCOVER, status=QUEUED, length=request.seed,
                                 source=GCS_SOURCE),
                    prov_message(DISCOVER, status=COMPLETED, length=request.seed,
                                 source=GCS_SOURCE)]

        client, _ = make_client(self.clock, responder)
        with self.assertRaises(provision.ProvisioningError):
            client.discover(rounds=1)
        self.assertGreater(client.ignored_replies, 0)

    def test_report_dict_carries_no_hardware_claim(self):
        client, _ = make_client(self.clock, discovery_responder({}))
        payload = client.discover(rounds=1).to_dict()
        self.assertEqual(payload["mode"], "prov-discovery")
        self.assertFalse(payload["hardware_validated"])
        self.assertFalse(payload["esc_bus_validated"])
        self.assertEqual(payload["seeds"], [1])
        self.assertEqual(payload["entries"], [])


# --- identify -------------------------------------------------------------

class IdentifyTests(ProvisionTestBase):
    def test_identify_sends_the_contract_request_and_requires_the_ack(self):
        client, transport = make_client(
            self.clock, lambda request: identify_results(request))
        result = client.identify(UID_A, 3.0)
        self.assertEqual(result.status, COMPLETED)
        self.assertEqual(result.ack_status_name, "PROV_OK")
        self.assertEqual(result.uid_text, UID_A)
        self.assertEqual(transport.sent,
                         [(FC_DEVICE, provision.plan_identify(UID_A, 3.0).encode())])
        self.assertEqual(transport.attempts[0].duration_100ms, 30)

    def test_queued_with_an_echoed_uid_is_accepted(self):
        def responder(request):
            return [
                prov_message(IDENTIFY, status=QUEUED, uid=request.uid,
                             length=request.duration_100ms),
                prov_message(IDENTIFY, status=COMPLETED, uid=request.uid,
                             node=0, esc_status=0),
            ]

        client, _ = make_client(self.clock, responder)
        self.assertEqual(client.identify(UID_A, 1.0).status, COMPLETED)

    def test_failed_identify_surfaces_the_esc_ack_status(self):
        for esc_status, name in ((1, "PROV_ERR_ARG"), (2, "PROV_ERR_STATE"),
                                 (3, "PROV_ERR_FLASH")):
            with self.subTest(esc_status=esc_status):
                client, transport = make_client(
                    self.clock,
                    lambda request, status=esc_status: identify_results(
                        request, status=FAILED, esc_status=status))
                with self.assertRaises(provision.ProvisioningError) as caught:
                    client.identify(UID_A, 1.0)
                self.assertEqual(caught.exception.stage, "PROV_IDENTIFY")
                self.assertIn("FAILED", str(caught.exception))
                self.assertIn(name, str(caught.exception))
                self.assertEqual(len(transport.attempts), 1)

    def test_identify_timeout_never_replays(self):
        client, transport = make_client(
            self.clock,
            lambda request: [prov_message(IDENTIFY, status=QUEUED,
                                          length=request.duration_100ms)])
        with self.assertRaises(provision.ProvisioningError) as caught:
            client.identify(UID_A, 1.0)
        self.assertTrue(caught.exception.uncertain)
        self.assertEqual(len(transport.attempts), 1)

    def test_rejects_rejected_identify(self):
        client, _ = make_client(
            self.clock,
            lambda request: [prov_message(IDENTIFY, status=REJECTED,
                                          uid=request.uid)])
        with self.assertRaises(provision.ProvisioningError) as caught:
            client.identify(UID_A, 1.0)
        self.assertEqual(caught.exception.stage, "PROV_IDENTIFY")

    def test_uid_mismatched_identify_replies_are_ignored(self):
        def responder(request):
            return identify_results(request, uid=UID_C_BYTES)

        client, _ = make_client(self.clock, responder)
        with self.assertRaises(provision.ProvisioningError):
            client.identify(UID_A, 1.0)
        self.assertGreater(client.ignored_replies, 0)


# --- assign ---------------------------------------------------------------

class AssignTests(ProvisionTestBase):
    def test_assign_completes_only_with_the_matching_node_and_prov_ok(self):
        client, transport = make_client(
            self.clock, lambda request: assign_results(request))
        result = client.assign(UID_A, 5)
        self.assertEqual(result.node, 5)
        self.assertEqual(result.esc_status, 0)
        self.assertEqual(transport.sent,
                         [(FC_DEVICE, provision.plan_assign(UID_A, 5).encode())])

    def test_completed_with_another_node_is_uncertain(self):
        client, _ = make_client(
            self.clock,
            lambda request: assign_results(request, node=request.new_node + 1))
        with self.assertRaises(provision.ProvisioningError) as caught:
            client.assign(UID_A, 2)
        self.assertTrue(caught.exception.uncertain)
        self.assertIn("expected 2", str(caught.exception))

    def test_completed_with_a_nonzero_ack_status_is_not_success(self):
        client, _ = make_client(
            self.clock,
            lambda request: assign_results(request, esc_status=3))
        with self.assertRaises(provision.ProvisioningError) as caught:
            client.assign(UID_A, 2)
        self.assertIn("PROV_ERR_FLASH", str(caught.exception))

    def test_failed_and_timeout_assign_are_terminal_without_replay(self):
        for status, expected in ((FAILED, "FAILED"), (TIMEOUT, "TIMEOUT")):
            with self.subTest(status=status):
                client, transport = make_client(
                    self.clock,
                    lambda request, value=status: assign_results(
                        request, status=value, esc_status=3))
                with self.assertRaises(provision.ProvisioningError) as caught:
                    client.assign(UID_A, 2)
                self.assertIn(expected, str(caught.exception))
                self.assertEqual(len(requests_of(transport,
                                                 provision.ProvAssignRequest)), 1)

    def test_rejected_assign_sends_nothing_else(self):
        client, transport = make_client(
            self.clock,
            lambda request: [prov_message(ASSIGN, status=REJECTED,
                                          uid=request.uid)])
        with self.assertRaises(provision.ProvisioningError) as caught:
            client.assign(UID_A, 2)
        self.assertEqual(str(caught.exception),
                         "PROV_ASSIGN rejected by the flight controller")
        self.assertEqual(len(transport.attempts), 1)

    def test_client_rejects_a_non_serial3_device(self):
        transport = FakeTransport(self.clock)
        for device in (0, 102, 104):
            with self.subTest(device=device):
                with self.assertRaises(uploader.RequestError):
                    provision.ProvisioningClient(transport, device,
                                                 clock=self.clock)


# --- wizard ---------------------------------------------------------------

ALL_ESCS = (
    (UID_A_BYTES, 0, MODE_BOOTLOADER),
    (UID_B_BYTES, 0, MODE_BOOTLOADER),
    (UID_C_BYTES, 0, MODE_BOOTLOADER),
)


class WizardTests(ProvisionTestBase):
    def run_wizard(self, announcements, stdin_text, *, reassign_all=False,
                   registrations=()):
        client, transport = make_client(
            self.clock, wizard_responder(announcements))
        registry_path = self.root / "uid_registry.json"
        out = io.StringIO()
        outcome = provision.run_wizard(
            client, registry_path,
            rounds=1, reassign_all=reassign_all,
            firmware_track="test-track",
            isp_provenance="test-provenance",
            stdin=io.StringIO(stdin_text), stdout=out,
        )
        return outcome, out.getvalue(), registry_path, transport

    def test_wizard_writes_a_schema_valid_registry_the_uploader_accepts(self):
        outcome, output, registry_path, transport = self.run_wizard(
            ALL_ESCS, "1\n2\n3\n")
        registry = json.loads(registry_path.read_text(encoding="utf-8"))

        self.assertEqual(schema_errors(registry), [])
        self.assertEqual(registry["version"], 1)
        self.assertEqual(len(registry["entries"]), 3)
        for entry in registry["entries"]:
            self.assertEqual(entry["node"], entry["pictured_motor"])
            self.assertEqual(uploader.LABEL_TO_MOTOR[entry["service_label"]],
                             entry["pictured_motor"])
            self.assertEqual(entry["firmware_track"], "test-track")
            self.assertEqual(entry["isp_provenance"], "test-provenance")
        self.assertEqual([entry["uid"] for entry in registry["entries"]],
                         [UID_A, UID_B, UID_C])
        self.assertEqual([entry["service_label"] for entry in registry["entries"]],
                         [1, 4, 5])

        # The written registry is directly usable by the uploader by UID or node.
        loaded = uploader.load_registry(registry_path)
        self.assertEqual(uploader.select_target(loaded, UID_B)["node"], 2)
        self.assertEqual(uploader.select_target_node(loaded, 2)["uid"], UID_B)

        self.assertEqual(outcome.missing_nodes, (4, 5, 6))
        self.assertEqual(outcome.identifies, 3)
        self.assertEqual(outcome.assigns, 3)
        self.assertEqual(
            [request.new_node for request in
             requests_of(transport, provision.ProvAssignRequest)], [1, 2, 3])
        self.assertIn("service_label", output)
        self.assertIn("warning: no ESC is assigned node 4, 5, 6", output)

    def test_wizard_arm_table_matches_the_hexa_x_map(self):
        table = provision.format_arm_map()
        rows = [line.split() for line in table.splitlines()[2:]]
        self.assertEqual([(row[0], row[1], row[2]) for row in rows],
                         [("1", "r", "1"), ("2", "l", "4"), ("3", "rf", "6"),
                          ("4", "rb", "2"), ("5", "lb", "3"), ("6", "lf", "5")])
        self.assertEqual(provision.arm_for_motor(1), "r")
        self.assertEqual(provision.arm_for_motor(5), "lf")
        self.assertEqual(provision.label_for_motor(4), 2)

    def test_wizard_reblinks_and_rejects_a_duplicate_assignment(self):
        outcome, output, registry_path, transport = self.run_wizard(
            ALL_ESCS[:2], "r\n2\n2\n3\n")
        self.assertIn("re-blinking UID %s" % UID_A, output)
        self.assertIn("node 2 is already assigned to UID %s" % UID_A, output)
        self.assertEqual(outcome.identifies, 3)   # 2 ESCs + 1 re-blink
        self.assertEqual(outcome.assigns, 2)
        self.assertEqual([request.new_node for request in
                          requests_of(transport, provision.ProvAssignRequest)],
                         [2, 3])
        registry = json.loads(registry_path.read_text(encoding="utf-8"))
        self.assertEqual([(entry["uid"], entry["node"])
                          for entry in registry["entries"]],
                         [(UID_A, 2), (UID_B, 3)])
        self.assertEqual(schema_errors(registry), [])

    def test_wizard_accepts_an_arm_alias(self):
        outcome, _, registry_path, _ = self.run_wizard(ALL_ESCS[:1], "lf\n")
        registry = json.loads(registry_path.read_text(encoding="utf-8"))
        self.assertEqual(registry["entries"][0]["node"], 5)
        self.assertEqual(registry["entries"][0]["service_label"], 6)

    def test_wizard_skip_leaves_the_esc_out_and_warns(self):
        outcome, output, registry_path, transport = self.run_wizard(
            ALL_ESCS[:2], "s\n1\n")
        self.assertEqual(outcome.skipped, (UID_A_BYTES,))
        self.assertGreater(registry_path.stat().st_size, 0)
        registry = json.loads(registry_path.read_text(encoding="utf-8"))
        self.assertEqual([entry["uid"] for entry in registry["entries"]], [UID_B])
        self.assertEqual(len(requests_of(transport, provision.ProvAssignRequest)), 1)
        self.assertIn("skipped UID %s" % UID_A, output)
        self.assertIn("warning: no ESC is assigned node", output)

    def test_wizard_quit_writes_no_registry(self):
        client, transport = make_client(self.clock, wizard_responder(ALL_ESCS))
        registry_path = self.root / "uid_registry.json"
        with self.assertRaises(provision.WizardError):
            provision.run_wizard(
                client, registry_path, rounds=1,
                firmware_track="test-track", isp_provenance="test-provenance",
                stdin=io.StringIO("q\n"), stdout=io.StringIO())
        self.assertFalse(registry_path.exists())
        self.assertEqual(len(requests_of(transport, provision.ProvAssignRequest)), 0)

    def test_wizard_closed_input_is_an_error_not_an_assignment(self):
        client, _ = make_client(self.clock, wizard_responder(ALL_ESCS))
        registry_path = self.root / "uid_registry.json"
        with self.assertRaises(provision.WizardError):
            provision.run_wizard(
                client, registry_path, rounds=1,
                firmware_track="test-track", isp_provenance="test-provenance",
                stdin=io.StringIO(""), stdout=io.StringIO())
        self.assertFalse(registry_path.exists())

    def test_ambiguous_discovery_writes_nothing_and_blinks_nothing(self):
        conflicting = ((UID_A_BYTES, 4, MODE_BOOTAPP),
                       (UID_B_BYTES, 4, MODE_BOOTAPP))
        client, transport = make_client(self.clock,
                                        wizard_responder(conflicting))
        registry_path = self.root / "uid_registry.json"
        with self.assertRaises(provision.WizardError) as caught:
            provision.run_wizard(
                client, registry_path, rounds=1,
                firmware_track="test-track", isp_provenance="test-provenance",
                stdin=io.StringIO("1\n1\n"), stdout=io.StringIO())
        self.assertIn("ambiguous", str(caught.exception))
        self.assertFalse(registry_path.exists())
        self.assertEqual(requests_of(transport, provision.ProvIdentifyRequest), [])
        self.assertEqual(requests_of(transport, provision.ProvAssignRequest), [])

    def test_existing_nodes_are_kept_without_a_flash_write(self):
        discovered = ((UID_A_BYTES, 3, MODE_BOOTAPP),
                      (UID_B_BYTES, 0, MODE_BOOTLOADER))
        outcome, output, registry_path, transport = self.run_wizard(
            discovered, "1\n")
        self.assertEqual(
            [(entry.uid_text, entry.node, entry.written)
             for entry in outcome.assignments],
            [(UID_A, 3, False), (UID_B, 1, True)])
        self.assertEqual(outcome.identifies, 1)
        self.assertEqual([request.uid for request in
                          requests_of(transport, provision.ProvAssignRequest)],
                         [UID_B_BYTES])
        self.assertIn("already carries node 3", output)
        registry = json.loads(registry_path.read_text(encoding="utf-8"))
        self.assertEqual([(entry["uid"], entry["node"])
                          for entry in registry["entries"]],
                         [(UID_B, 1), (UID_A, 3)])
        self.assertEqual(schema_errors(registry), [])

    def test_reassign_all_blinks_an_assigned_esc_again(self):
        discovered = ((UID_A_BYTES, 3, MODE_BOOTAPP),
                      (UID_B_BYTES, 0, MODE_BOOTLOADER))
        outcome, _, _, transport = self.run_wizard(
            discovered, "1\n2\n", reassign_all=True)
        self.assertEqual(outcome.identifies, 2)
        self.assertEqual([(request.uid, request.new_node) for request in
                          requests_of(transport, provision.ProvAssignRequest)],
                         [(UID_A_BYTES, 1), (UID_B_BYTES, 2)])

    def test_choosing_the_current_node_sends_no_assign(self):
        discovered = ((UID_A_BYTES, 3, MODE_BOOTAPP),)
        outcome, output, registry_path, transport = self.run_wizard(
            discovered, "3\n", reassign_all=True)
        self.assertEqual(outcome.assigns, 0)
        self.assertEqual(requests_of(transport, provision.ProvAssignRequest), [])
        self.assertIn("no Flash write", output)
        registry = json.loads(registry_path.read_text(encoding="utf-8"))
        self.assertEqual(registry["entries"][0]["node"], 3)

    def test_a_failed_assign_is_reported_and_re_prompted(self):
        def responder(request):
            if isinstance(request, provision.ProvDiscoverRequest):
                return discovery_results(request.seed, ALL_ESCS[:1])
            if isinstance(request, provision.ProvIdentifyRequest):
                return identify_results(request)
            return assign_results(request, status=FAILED, esc_status=3)

        client, transport = make_client(self.clock, responder)
        registry_path = self.root / "uid_registry.json"
        out = io.StringIO()
        with self.assertRaises(provision.WizardError):
            provision.run_wizard(
                client, registry_path, rounds=1,
                firmware_track="test-track", isp_provenance="test-provenance",
                stdin=io.StringIO("1\nq\n"), stdout=out)
        self.assertIn("assign failed", out.getvalue())
        self.assertIn("PROV_ERR_FLASH", out.getvalue())
        self.assertFalse(registry_path.exists())
        self.assertEqual(len(requests_of(transport,
                                         provision.ProvAssignRequest)), 1)

    def test_unrecognized_choice_is_not_an_assignment(self):
        outcome, output, registry_path, _ = self.run_wizard(
            ALL_ESCS[:1], "zzz\nr\n1\n")
        self.assertIn("unrecognized choice 'zzz'", output)
        self.assertEqual(outcome.assigns, 1)
        self.assertEqual(schema_errors(
            json.loads(registry_path.read_text(encoding="utf-8"))), [])

    def test_build_registry_rejects_duplicates_and_empty_input(self):
        with self.assertRaises(provision.WizardError):
            provision.build_registry([], "track", "provenance")
        with self.assertRaises(provision.WizardError):
            provision.build_registry(
                [provision.Assignment(UID_A_BYTES, 1),
                 provision.Assignment(UID_A_BYTES, 2)], "track", "provenance")
        with self.assertRaises(provision.WizardError):
            provision.build_registry(
                [provision.Assignment(UID_A_BYTES, 1),
                 provision.Assignment(UID_B_BYTES, 1)], "track", "provenance")
        with self.assertRaises(provision.WizardError):
            provision.build_registry(
                [provision.Assignment(UID_A_BYTES, 1)], "", "provenance")
        with self.assertRaises(provision.WizardError):
            provision.build_registry(
                [provision.Assignment(UID_A_BYTES, 1)], "track", " ")


# --- CLI ------------------------------------------------------------------

class FakeMavSender:
    def __init__(self):
        self.sent = []

    def serial_control_send(self, device, flags, timeout, baudrate, count, data):
        self.sent.append((device, flags, timeout, baudrate, count, bytes(data)))


class FakeMavfile:
    def __init__(self):
        self.mav = FakeMavSender()
        self.target_system = 0
        self.target_component = 0
        self.closed = False

    def close(self):
        self.closed = True


class CliTests(ProvisionTestBase):
    def opener(self):
        return mock.Mock(side_effect=AssertionError("must not open a transport"))

    def run_cli(self, argv, *, opener=None, link=None, clock=None,
                stdin_text=None):
        opener = self.opener() if opener is None else opener
        if link is not None:
            opener = mock.Mock(return_value=link)
        out, err = io.StringIO(), io.StringIO()
        patches = [
            mock.patch.object(uploader, "open_mavlink_link", opener),
            mock.patch.object(provision.time, "monotonic", clock or self.clock),
        ]
        if stdin_text is not None:
            patches.append(mock.patch("sys.stdin", io.StringIO(stdin_text)))
        with contextlib.ExitStack() as stack:
            for patch in patches:
                stack.enter_context(patch)
            stack.enter_context(contextlib.redirect_stdout(out))
            stack.enter_context(contextlib.redirect_stderr(err))
            status = provision.main(argv)
        return status, out.getvalue(), err.getvalue(), opener

    def test_dry_run_discover_encodes_every_round_without_a_transport(self):
        status, output, _, opener = self.run_cli(["discover", "--dry-run"])
        self.assertEqual(status, 0)
        opener.assert_not_called()
        plan = json.loads(output)
        self.assertEqual(plan["mode"], "prov-discover-plan")
        self.assertFalse(plan["transport_opened"])
        self.assertFalse(plan["esc_bus_validated"])
        self.assertEqual([row["seed"] for row in plan["requests"]], [1, 2, 3, 4])
        self.assertEqual([row["wire_length"] for row in plan["requests"]], [7] * 4)
        for row in plan["requests"]:
            payload = bytes.fromhex(row["payload"])
            self.assertEqual(len(payload), 7)
            self.assertEqual(provision.parse_prov_request(payload),
                             provision.ProvDiscoverRequest(row["seed"], 16, 10))

    def test_dry_run_discover_honours_rounds_slots_and_seed(self):
        status, output, _, _ = self.run_cli(
            ["discover", "--dry-run", "--rounds", "2", "--slot-count", "8",
             "--slot-ms", "5", "--seed", "65530"])
        self.assertEqual(status, 0)
        plan = json.loads(output)
        self.assertEqual([row["seed"] for row in plan["requests"]], [65530, 65531])
        self.assertEqual(plan["slot_count"], 8)
        self.assertEqual(plan["slot_ms"], 5)
        self.assertEqual(plan["timeout_s"], 1.0)

    def test_dry_run_identify_and_assign_are_exact_wire_bytes(self):
        status, output, _, opener = self.run_cli(
            ["identify", "--dry-run", "--uid", UID_A, "--duration-s", "3"])
        self.assertEqual(status, 0)
        opener.assert_not_called()
        plan = json.loads(output)
        self.assertEqual(plan["mode"], "prov-identify-plan")
        self.assertFalse(plan["transport_opened"])
        self.assertEqual(plan["requests"][0]["payload"],
                         provision.plan_identify(UID_A, 3).encode().hex().upper())
        self.assertEqual(plan["requests"][0]["wire_length"], 12)

        status, output, _, opener = self.run_cli(
            ["assign", "--dry-run", "--uid", UID_B, "--node", "6"])
        self.assertEqual(status, 0)
        opener.assert_not_called()
        plan = json.loads(output)
        self.assertEqual(plan["mode"], "prov-assign-plan")
        self.assertEqual(plan["new_node"], 6)
        self.assertEqual(plan["requests"][0]["payload"],
                         provision.plan_assign(UID_B, 6).encode().hex().upper())

    def test_dry_run_assign_rejects_out_of_range_node_and_uid(self):
        for argv in (["assign", "--dry-run", "--uid", UID_A, "--node", "7"],
                     ["assign", "--dry-run", "--uid", UID_A, "--node", "0"],
                     ["assign", "--dry-run", "--uid", "zz", "--node", "1"],
                     ["identify", "--dry-run", "--uid", "0011223344556677"]):
            with self.subTest(argv=argv):
                status, output, _, opener = self.run_cli(argv)
                self.assertEqual(status, 1)
                opener.assert_not_called()
                self.assertIn("error", json.loads(output))

    def test_dry_run_wizard_writes_no_registry_and_opens_nothing(self):
        registry = self.root / "uid_registry.json"
        status, output, _, opener = self.run_cli(
            ["wizard", "--dry-run", "--registry", str(registry),
             "--rounds", "2", "--firmware-track", "test-track"])
        self.assertEqual(status, 0)
        opener.assert_not_called()
        self.assertFalse(registry.exists())
        plan = json.loads(output)
        self.assertEqual(plan["mode"], "prov-wizard-plan")
        self.assertFalse(plan["transport_opened"])
        self.assertFalse(plan["registry_written"])
        self.assertEqual(len(plan["requests"]), 2)

    def test_cli_requires_an_explicit_mode(self):
        for argv in (["discover"], ["identify", "--uid", UID_A],
                     ["assign", "--uid", UID_A, "--node", "1"]):
            with self.subTest(argv=argv):
                with contextlib.redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit):
                        provision.main(argv)

    def test_live_requires_connect_and_device_before_opening(self):
        for argv in (["discover", "--live"],
                     ["discover", "--live", "--connect", "udp:127.0.0.1:14550"]):
            with self.subTest(argv=argv):
                self.assert_parser_rejects(argv)

    def assert_parser_rejects(self, argv):
        opener = self.opener()
        with mock.patch.object(uploader, "open_mavlink_link", opener), \
                contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                provision.main(argv)
        opener.assert_not_called()

    def test_live_rejects_non_serial3_devices_before_opening(self):
        for device in (0, 1, 102, 104, 109):
            with self.subTest(device=device):
                self.assert_parser_rejects(
                    ["discover", "--live", "--connect", "udp:127.0.0.1:14550",
                     "--device", str(device)])

    def test_live_discover_prints_a_table_and_closes_the_link(self):
        link = FakeTransport(self.clock, discovery_responder(
            {1: [(UID_A_BYTES, 0, MODE_BOOTLOADER)],
             2: [(UID_A_BYTES, 0, MODE_BOOTLOADER)]}))
        status, output, _, opener = self.run_cli(
            ["discover", "--live", "--connect", "udp:127.0.0.1:14550",
             "--device", "103", "--rounds", "2", "--seed", "1"], link=link)
        self.assertEqual(status, 0)
        self.assertTrue(link.closed)
        opener.assert_called_once()
        self.assertIs(opener.call_args.kwargs["request_parser"],
                      provision.parse_prov_request)
        self.assertIn("UID", output)
        self.assertIn(UID_A, output)
        self.assertIn("UNASSIGNED", output)

    def test_live_discover_json_mode_reports_no_hardware_claim(self):
        link = FakeTransport(self.clock, discovery_responder(
            {1: [(UID_A_BYTES, 2, MODE_BOOTAPP)]}))
        status, output, _, _ = self.run_cli(
            ["discover", "--live", "--connect", "udp:127.0.0.1:14550",
             "--device", "103", "--rounds", "1", "--seed", "1",
             "--json"], link=link)
        self.assertEqual(status, 0)
        payload = json.loads(output)
        self.assertEqual(payload["mode"], "prov-discovery")
        self.assertEqual(payload["transport_mode"], "mavlink-live")
        self.assertEqual(payload["entries"][0]["node"], 2)
        self.assertFalse(payload["hardware_validated"])
        self.assertFalse(payload["esc_bus_validated"])

    def test_live_assign_reports_the_verified_ack(self):
        link = FakeTransport(self.clock, lambda request: assign_results(request))
        status, output, _, _ = self.run_cli(
            ["assign", "--live", "--connect", "udp:127.0.0.1:14550",
             "--device", "103", "--uid", UID_A, "--node", "4"], link=link)
        self.assertEqual(status, 0)
        payload = json.loads(output)
        self.assertEqual(payload["mode"], "prov-assign")
        self.assertEqual(payload["status"], "COMPLETED")
        self.assertEqual(payload["ack_status"], "PROV_OK")
        self.assertEqual(payload["node"], 4)
        self.assertTrue(payload["transport_opened"])
        self.assertFalse(payload["esc_bus_validated"])
        self.assertEqual(link.sent,
                         [(FC_DEVICE, provision.plan_assign(UID_A, 4).encode())])

    def test_live_assign_failure_reports_no_success_claim(self):
        link = FakeTransport(
            self.clock,
            lambda request: assign_results(request, status=FAILED, esc_status=3))
        status, output, _, _ = self.run_cli(
            ["assign", "--live", "--connect", "udp:127.0.0.1:14550",
             "--device", "103", "--uid", UID_A, "--node", "4"], link=link)
        self.assertEqual(status, 1)
        payload = json.loads(output)
        self.assertEqual(payload["mode"], "prov-assign")
        self.assertEqual(payload["error"], "PROV_ASSIGN FAILED (PROV_ERR_FLASH)")
        self.assertFalse(payload["esc_bus_validated"])
        self.assertNotIn("status", payload)

    def test_live_identify_timeout_is_reported_as_uncertain(self):
        link = FakeTransport(self.clock, lambda request: [])
        status, output, _, _ = self.run_cli(
            ["identify", "--live", "--connect", "udp:127.0.0.1:14550",
             "--device", "103", "--uid", UID_A], link=link)
        self.assertEqual(status, 1)
        payload = json.loads(output)
        self.assertEqual(payload["stage"], "PROV_IDENTIFY")
        self.assertTrue(payload["uncertain"])

    def test_live_wizard_writes_the_registry_from_prompts(self):
        link = FakeTransport(self.clock, wizard_responder(ALL_ESCS[:2]))
        registry = self.root / "uid_registry.json"
        status, output, errors, _ = self.run_cli(
            ["wizard", "--live", "--connect", "udp:127.0.0.1:14550",
             "--device", "103", "--registry", str(registry),
             "--rounds", "1", "--seed", "1", "--firmware-track", "test-track",
             "--isp-provenance", "test-provenance"],
            link=link, clock=self.clock, stdin_text="1\n2\n")
        self.assertEqual(status, 0, errors)
        self.assertTrue(link.closed)
        written = json.loads(registry.read_text(encoding="utf-8"))
        self.assertEqual(schema_errors(written), [])
        self.assertEqual([(entry["uid"], entry["node"])
                          for entry in written["entries"]],
                         [(UID_A, 1), (UID_B, 2)])
        payload = json.loads(output)
        self.assertEqual(payload["mode"], "prov-wizard")
        self.assertEqual(payload["registry_path"], str(registry))
        self.assertEqual(payload["requests_sent"],
                         {"identify": 2, "assign": 2})
        self.assertIn("blinking this ESC's LED", errors)

    def test_live_wizard_reports_a_closed_stdin_as_failure(self):
        link = FakeTransport(self.clock, wizard_responder(ALL_ESCS[:1]))
        registry = self.root / "uid_registry.json"
        status, output, _, _ = self.run_cli(
            ["wizard", "--live", "--connect", "udp:127.0.0.1:14550",
             "--device", "103", "--registry", str(registry),
             "--rounds", "1", "--seed", "1", "--firmware-track", "test-track"],
            link=link, clock=self.clock, stdin_text="")
        self.assertEqual(status, 1)
        self.assertFalse(registry.exists())
        self.assertTrue(link.closed)
        self.assertIn("input closed", json.loads(output)["error"])

    def test_mavlink_link_accepts_provisioning_only_with_its_parser(self):
        mavfile = FakeMavfile()
        payload = provision.plan_discover_round(9, 8, 4).encode()
        default_link = uploader.MavlinkSerialControlLink(mavfile, 255, 190, 1, 1)
        with self.assertRaises(ValueError):
            default_link.send(FC_DEVICE, payload)
        self.assertEqual(mavfile.mav.sent, [])

        provision_link = uploader.MavlinkSerialControlLink(
            mavfile, 255, 190, 1, 1, request_parser=provision.parse_prov_request)
        provision_link.send(FC_DEVICE, payload)
        self.assertEqual(
            mavfile.mav.sent,
            [(FC_DEVICE, 0, 0, 0, len(payload),
              payload + bytes(uploader.SERIAL_CONTROL_MAX_DATA - len(payload)))])
        begin = uploader.SessionRequest(uploader.SESSION_BEGIN, 1,
                                        UID_A_BYTES).encode()
        with self.assertRaises(ValueError):
            provision_link.send(FC_DEVICE, begin)


if __name__ == "__main__":
    unittest.main()
