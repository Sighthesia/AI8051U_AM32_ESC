#!/usr/bin/env python3
"""Discover, identify and permanently provision ESC Bus node IDs.

Provisioning is the step before an update: every ESC boots with no node ID
(``ESCBUS_ADDR_UNASSIGNED``), so it cannot be addressed by node and cannot
receive an update.  This tool sends the three provisioning commands of the
flight controller's typed SERIAL_CONTROL contract and, for the interactive
wizard, writes the resulting operator-readable UID registry.

Wire contract (GCS ``SERIAL_CONTROL``, device 103 ``SERIAL_CONTROL_SERIAL3``,
``flags=baudrate=timeout=0``).  Every request starts with the little-endian v2
word ``0x02E1`` (wire bytes ``E1 02``) followed by the command byte:

=========  =====  ====  ====================================================
Request    cmd    len   Body after the prefix
=========  =====  ====  ====================================================
DISCOVER   8      7     seed (u16), slot_count (1..32), slot_ms (1..20)
IDENTIFY   9      12    uid[7], duration_100ms (1..50), rsv=0
ASSIGN     10     12    uid[7], new_node (1..6), rsv=0
=========  =====  ====  ====================================================

Replies are the same fixed 20-byte ``0x02E2`` result frame the update
commands use: ``magic_ver (u16), command, node, uid[7], status, sequence (u16),
offset (u24), length (u16), esc_status``.  ``DISCOVER`` answers with
``QUEUED`` (``length=seed``), zero or more ``DISCOVERED`` events (``node`` =
current node, ``uid``, ``sequence`` = mode 1 Bootloader / 2 BootApp,
``esc_status=0xFF``) and a closing ``COMPLETED``.  ``IDENTIFY`` and ``ASSIGN``
answer ``QUEUED`` then ``COMPLETED``/``FAILED``/``TIMEOUT``; ``ASSIGN``
completes with ``node=assigned_node`` and ``esc_status=0`` (``PROV_OK``) only
after the 16-byte ``ESCN`` record was written to ``0x00FFFA00``.

The flight controller admits these requests only while disarmed, with the
safety switch not engaged, no emergency stop and the update session idle.  The
host cannot observe those conditions; it never claims they hold.

``--dry-run`` encodes every request and prints it without opening any
transport.  Nothing here has been validated against hardware: no ESC Bus, no
flight controller and no ESC provisioning path was exercised, so every report
carries ``esc_bus_validated: false``.
"""

from __future__ import annotations

import argparse
import json
import os
import secrets
import struct
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Iterator, Sequence

import upload_serial_control as uploader
from upload_serial_control import (
    MAX_DRAIN_MESSAGES,
    NODE_COUNT,
    RESULT_COMPLETED,
    RESULT_QUEUED,
    RESULT_REJECTED,
    RESULT_STATUS_NAMES,
    MavlinkSerialControlLink,
    SerialControlMessage,
    SerialControlTransport,
    UpdatePlanError,
)

PROV_DISCOVER = 8
PROV_IDENTIFY = 9
PROV_ASSIGN = 10
PROV_COMMANDS = (PROV_DISCOVER, PROV_IDENTIFY, PROV_ASSIGN)
PROV_COMMAND_NAMES = {
    PROV_DISCOVER: "PROV_DISCOVER",
    PROV_IDENTIFY: "PROV_IDENTIFY",
    PROV_ASSIGN: "PROV_ASSIGN",
}

# The provisioning commands share the update envelope word but carry their own
# bodies, so a payload is provisioning only when it matches one of the three
# exact lengths below.
PROV_REQUEST_WORD = 0x02E1
PROV_RESULT_WORD = uploader.UPDATE_RESULT_WORD
PROV_UID_LEN = 7
PROV_DISCOVER_LEN = 7
PROV_IDENTIFY_LEN = 12
PROV_ASSIGN_LEN = 12

SLOT_COUNT_MIN = 1
SLOT_COUNT_MAX = 32
SLOT_MS_MIN = 1
SLOT_MS_MAX = 20
DURATION_100MS_MIN = 1
DURATION_100MS_MAX = 50
SEED_MIN = 1
SEED_MAX = 0xFFFF
PROV_NODE_MIN = 1
PROV_NODE_MAX = NODE_COUNT
PROV_UNASSIGNED = 0

RESULT_DISCOVERED = 6
PROV_STATUS_NAMES = dict(RESULT_STATUS_NAMES)
PROV_STATUS_NAMES[RESULT_DISCOVERED] = "DISCOVERED"
# ESC-side PROV_ACK status carried in the result's esc_status byte.
PROV_ACK_STATUS_NAMES = {
    0: "PROV_OK",
    1: "PROV_ERR_ARG",
    2: "PROV_ERR_STATE",
    3: "PROV_ERR_FLASH",
}
PROV_ACK_STATUS_NONE = 0xFF
PROV_MODE_NAMES = {1: "Bootloader", 2: "BootApp"}

DEFAULT_ROUNDS = 4
MAX_ROUNDS = 16
DEFAULT_SLOT_COUNT = 16
DEFAULT_SLOT_MS = 10
DEFAULT_SEED = 1
DEFAULT_IDENTIFY_DURATION_S = 3.0
BLINK_DURATION_S = 3.0
MAX_IDENTIFY_DURATION_S = 5.0
# The FC finishes a discovery round after the last slot has elapsed, so the
# per-round deadline scales with slot_count * slot_ms.
DEFAULT_DISCOVER_TIMEOUT_S = 1.0
DISCOVER_TIMEOUT_MARGIN_S = 0.5
DEFAULT_IDENTIFY_TIMEOUT_S = 2.0
DEFAULT_ASSIGN_TIMEOUT_S = 3.0

# Operator short names for pictured motor/arm 1..6.
ARM_ALIASES = ("r", "rb", "lb", "l", "lf", "rf")
# The HEXA X label order (label 1..6 -> pictured motor/arm 1,4,6,2,3,5) and its
# inverse come from the uploader's single mapping so the two tools cannot drift.
MOTOR_TO_LABEL = {motor: label for label, motor in uploader.LABEL_TO_MOTOR.items()}

WIZARD_PROMPT = ("motor/node 1..%d, arm %s, 'r' re-blink, 's' skip, 'q' quit: "
                 % (PROV_NODE_MAX, " ".join(ARM_ALIASES[1:])))


class ProvRequestError(ValueError):
    """A provisioning request is outside the flight-controller contract."""


class ProvisioningError(RuntimeError):
    """A provisioning exchange stopped fail-closed."""

    def __init__(self, message: str, *, stage: str = "", result: ProvResult | None = None,
                 uncertain: bool = False):
        super().__init__(message)
        self.stage = stage
        self.result = result
        self.uncertain = uncertain

    def to_dict(self) -> dict[str, Any]:
        data: dict[str, Any] = {
            "error": str(self),
            "stage": self.stage,
            "uncertain": self.uncertain,
            "hardware_validated": False,
            "esc_bus_validated": False,
        }
        if self.result is not None:
            data["result"] = self.result.to_dict()
        return data


class WizardError(RuntimeError):
    """The interactive provisioning flow cannot produce a safe registry."""


def prov_status_name(status: int) -> str:
    return PROV_STATUS_NAMES.get(status, "0x%02X" % status)


def prov_ack_status_name(esc_status: int) -> str:
    if esc_status == PROV_ACK_STATUS_NONE:
        return "NO_ACK"
    return PROV_ACK_STATUS_NAMES.get(esc_status, "0x%02X" % esc_status)


def prov_mode_name(mode: int) -> str:
    return PROV_MODE_NAMES.get(mode, "0x%02X" % mode)


def _require_range(name: str, value: Any, low: int, high: int) -> int:
    if (not isinstance(value, int) or isinstance(value, bool) or
            not low <= value <= high):
        raise ProvRequestError("%s must be an integer in %d..%d"
                               % (name, low, high))
    return value


def duration_100ms(duration_s: float) -> int:
    """Round a requested blink duration up to whole 100 ms units in 1..50."""
    if (not isinstance(duration_s, (int, float)) or isinstance(duration_s, bool)
            or not 0 < duration_s <= MAX_IDENTIFY_DURATION_S):
        raise ProvRequestError(
            "duration_s must be a number in (0, %g]" % MAX_IDENTIFY_DURATION_S)
    units = int(duration_s * 10 + 0.999)
    return _require_range("duration_100ms", units, DURATION_100MS_MIN,
                          DURATION_100MS_MAX)


@dataclass(frozen=True)
class ProvDiscoverRequest:
    """A 7-byte ``PROV_DISCOVER`` broadcast."""

    seed: int
    slot_count: int = DEFAULT_SLOT_COUNT
    slot_ms: int = DEFAULT_SLOT_MS

    command = PROV_DISCOVER

    def __post_init__(self) -> None:
        _require_range("seed", self.seed, SEED_MIN, SEED_MAX)
        _require_range("slot_count", self.slot_count, SLOT_COUNT_MIN,
                       SLOT_COUNT_MAX)
        _require_range("slot_ms", self.slot_ms, SLOT_MS_MIN, SLOT_MS_MAX)

    @property
    def wire_length(self) -> int:
        return PROV_DISCOVER_LEN

    def encode(self) -> bytes:
        payload = struct.pack("<HBHBB", PROV_REQUEST_WORD, PROV_DISCOVER,
                              self.seed, self.slot_count, self.slot_ms)
        assert len(payload) == PROV_DISCOVER_LEN
        return payload


@dataclass(frozen=True)
class ProvIdentifyRequest:
    """A 12-byte ``PROV_IDENTIFY`` blink request for one UID."""

    uid: bytes
    duration_100ms: int
    rsv: int = 0

    command = PROV_IDENTIFY

    def __post_init__(self) -> None:
        object.__setattr__(self, "uid", uploader.uid_to_bytes(self.uid))
        _require_range("duration_100ms", self.duration_100ms,
                       DURATION_100MS_MIN, DURATION_100MS_MAX)
        if self.rsv != 0:
            raise ProvRequestError("PROV_IDENTIFY reserved byte must be zero")

    @property
    def wire_length(self) -> int:
        return PROV_IDENTIFY_LEN

    @property
    def queue_length(self) -> int:
        """The ``length`` field the FC echoes on the admission (QUEUED) event."""
        return self.duration_100ms

    def encode(self) -> bytes:
        payload = struct.pack("<HB7sBB", PROV_REQUEST_WORD, PROV_IDENTIFY,
                              self.uid, self.duration_100ms, self.rsv)
        assert len(payload) == PROV_IDENTIFY_LEN
        return payload


@dataclass(frozen=True)
class ProvAssignRequest:
    """A 12-byte ``PROV_ASSIGN`` request that writes the ``ESCN`` record."""

    uid: bytes
    new_node: int
    rsv: int = 0

    command = PROV_ASSIGN

    def __post_init__(self) -> None:
        object.__setattr__(self, "uid", uploader.uid_to_bytes(self.uid))
        _require_range("new_node", self.new_node, PROV_NODE_MIN, PROV_NODE_MAX)
        if self.rsv != 0:
            raise ProvRequestError("PROV_ASSIGN reserved byte must be zero")

    @property
    def wire_length(self) -> int:
        return PROV_ASSIGN_LEN

    @property
    def queue_length(self) -> int:
        """The ``length`` field the FC echoes on the admission (QUEUED) event."""
        return self.new_node

    def encode(self) -> bytes:
        payload = struct.pack("<HB7sBB", PROV_REQUEST_WORD, PROV_ASSIGN,
                              self.uid, self.new_node, self.rsv)
        assert len(payload) == PROV_ASSIGN_LEN
        return payload


ProvRequest = ProvDiscoverRequest | ProvIdentifyRequest | ProvAssignRequest


def plan_discover_round(seed: int, slot_count: int = DEFAULT_SLOT_COUNT,
                        slot_ms: int = DEFAULT_SLOT_MS) -> ProvDiscoverRequest:
    return ProvDiscoverRequest(seed, slot_count, slot_ms)


def plan_discover(rounds: int, seed: int = DEFAULT_SEED,
                  slot_count: int = DEFAULT_SLOT_COUNT,
                  slot_ms: int = DEFAULT_SLOT_MS) -> tuple[ProvDiscoverRequest, ...]:
    """The discovery request order for ``rounds`` rounds with distinct seeds."""
    return tuple(plan_discover_round(value, slot_count, slot_ms)
                 for value in plan_seeds(rounds, seed))


def plan_identify(uid: str | bytes,
                  duration_s: float = DEFAULT_IDENTIFY_DURATION_S) -> ProvIdentifyRequest:
    return ProvIdentifyRequest(uploader.uid_to_bytes(uid), duration_100ms(duration_s))


def plan_assign(uid: str | bytes, node: int) -> ProvAssignRequest:
    return ProvAssignRequest(uploader.uid_to_bytes(uid), node)


def plan_seeds(rounds: int, base: int = DEFAULT_SEED) -> tuple[int, ...]:
    """Distinct nonzero seeds, one per discovery round.

    ``base`` must be nonzero; consecutive values wrap inside 1..0xFFFF, so
    ``rounds`` may not exceed 0xFFFF.
    """
    _require_range("rounds", rounds, 1, MAX_ROUNDS)
    _require_range("seed", base, SEED_MIN, SEED_MAX)
    return tuple(((base - 1 + index) % SEED_MAX) + 1 for index in range(rounds))


def random_seed() -> int:
    """A nonzero u16 seed for a live discovery base."""
    return secrets.randbelow(SEED_MAX) + 1


def discover_timeout_s(slot_count: int, slot_ms: int) -> float:
    """A deadline that covers the FC's full slot schedule plus a margin."""
    _require_range("slot_count", slot_count, SLOT_COUNT_MIN, SLOT_COUNT_MAX)
    _require_range("slot_ms", slot_ms, SLOT_MS_MIN, SLOT_MS_MAX)
    scheduled = slot_count * slot_ms / 1000.0
    return max(DEFAULT_DISCOVER_TIMEOUT_S, scheduled + DISCOVER_TIMEOUT_MARGIN_S)


def identify_timeout_s(duration_s: float) -> float:
    return max(DEFAULT_IDENTIFY_TIMEOUT_S, float(duration_s) + 1.0)


def parse_prov_request(payload: bytes) -> ProvRequest | None:
    """Decode only the three provisioning request layouts, or return None.

    This is also the request parser handed to ``MavlinkSerialControlLink`` so
    the live adapter refuses every payload outside both the update and the
    provisioning contract.
    """
    data = bytes(payload)
    if len(data) < 3 or (data[0] | (data[1] << 8)) != PROV_REQUEST_WORD:
        return None
    command = data[2]
    body = data[3:]
    try:
        if command == PROV_DISCOVER:
            if len(data) != PROV_DISCOVER_LEN:
                return None
            return ProvDiscoverRequest(
                seed=int.from_bytes(body[0:2], "little"),
                slot_count=body[2],
                slot_ms=body[3],
            )
        if command == PROV_IDENTIFY:
            if len(data) != PROV_IDENTIFY_LEN:
                return None
            return ProvIdentifyRequest(body[0:PROV_UID_LEN], body[7], body[8])
        if command == PROV_ASSIGN:
            if len(data) != PROV_ASSIGN_LEN:
                return None
            return ProvAssignRequest(body[0:PROV_UID_LEN], body[7], body[8])
    except ProvRequestError:
        return None
    return None


def prov_request_label(request: ProvRequest) -> str:
    return PROV_COMMAND_NAMES.get(request.command, "0x%02X" % request.command)


@dataclass(frozen=True)
class ProvResult:
    """A decoded 20-byte ``0x02E2`` provisioning result."""

    command: int
    node: int
    uid: bytes
    status: int
    sequence: int
    offset: int
    length: int
    esc_status: int

    @property
    def status_name(self) -> str:
        return prov_status_name(self.status)

    @property
    def ack_status_name(self) -> str:
        return prov_ack_status_name(self.esc_status)

    @property
    def uid_text(self) -> str:
        return self.uid.hex().upper()

    def to_dict(self) -> dict[str, Any]:
        return {
            "command": PROV_COMMAND_NAMES.get(self.command, "0x%02X" % self.command),
            "node": self.node,
            "uid": self.uid_text,
            "status": self.status_name,
            "sequence": self.sequence,
            "offset": self.offset,
            "length": self.length,
            "esc_status": "0x%02X" % self.esc_status,
            "ack_status": self.ack_status_name,
        }


def parse_prov_result(message: SerialControlMessage, device: int,
                      expected_source: tuple[int, int] | None = None) -> ProvResult | None:
    """Accept only a reply-flagged, echoed-device, exact 20-byte provisioning result."""
    data = uploader.result_envelope_body(message, device, expected_source)
    if data is None or (data[0] | (data[1] << 8)) != PROV_RESULT_WORD:
        return None
    command = data[2]
    node = data[3]
    uid = data[4:4 + PROV_UID_LEN]
    status = data[11]
    if command not in PROV_COMMANDS or not PROV_UNASSIGNED <= node <= PROV_NODE_MAX:
        return None
    if status not in PROV_STATUS_NAMES:
        return None
    sequence = int.from_bytes(data[12:14], "little")
    if status == RESULT_DISCOVERED:
        # Only a discovery round announces an ESC, and it always names one.
        if command != PROV_DISCOVER or not any(uid) or sequence not in PROV_MODE_NAMES:
            return None
    elif status != RESULT_QUEUED and command != PROV_DISCOVER and not any(uid):
        # IDENTIFY and ASSIGN terminals echo the UID; without it the reply is
        # unusable.  The admission event may leave the UID blank.
        return None
    return ProvResult(
        command=command,
        node=node,
        uid=uid,
        status=status,
        sequence=sequence,
        offset=int.from_bytes(data[14:17], "little"),
        length=int.from_bytes(data[17:19], "little"),
        esc_status=data[19],
    )


@dataclass(frozen=True)
class EscAnnouncement:
    """One ``PROV_ANNOUNCE`` as reported by a discovery round."""

    uid: bytes
    node: int
    mode: int

    @property
    def uid_text(self) -> str:
        return self.uid.hex().upper()

    @property
    def mode_name(self) -> str:
        return prov_mode_name(self.mode)

    def to_dict(self) -> dict[str, Any]:
        return {"uid": self.uid_text, "node": self.node, "mode": self.mode_name}


@dataclass(frozen=True)
class DiscoveryRound:
    seed: int
    announcements: tuple[EscAnnouncement, ...]


@dataclass(frozen=True)
class DiscoveredEsc:
    """One ESC merged across all rounds, keyed by its seven-byte UID."""

    uid: bytes
    node: int
    mode: int
    rounds: int

    @property
    def uid_text(self) -> str:
        return self.uid.hex().upper()

    @property
    def assigned(self) -> bool:
        return PROV_NODE_MIN <= self.node <= PROV_NODE_MAX

    @property
    def mode_name(self) -> str:
        return prov_mode_name(self.mode)

    @property
    def node_label(self) -> str:
        return str(self.node) if self.assigned else "UNASSIGNED"

    def to_dict(self) -> dict[str, Any]:
        return {
            "uid": self.uid_text,
            "node": self.node if self.assigned else None,
            "node_label": self.node_label,
            "mode": self.mode_name,
            "rounds": self.rounds,
        }


@dataclass(frozen=True)
class DiscoveryReport:
    rounds: tuple[DiscoveryRound, ...]
    entries: tuple[DiscoveredEsc, ...]
    duplicates: tuple[str, ...]
    missing_nodes: tuple[int, ...]
    seeds: tuple[int, ...]
    slot_count: int
    slot_ms: int
    transport_mode: str = "injected"
    ignored_replies: int = 0

    def to_dict(self) -> dict[str, Any]:
        return {
            "mode": "prov-discovery",
            "transport_mode": self.transport_mode,
            "hardware_validated": False,
            "esc_bus_validated": False,
            "slot_count": self.slot_count,
            "slot_ms": self.slot_ms,
            "seeds": list(self.seeds),
            "rounds": [
                {"seed": rnd.seed,
                 "announcements": [item.to_dict() for item in rnd.announcements]}
                for rnd in self.rounds
            ],
            "entries": [entry.to_dict() for entry in self.entries],
            "duplicates": list(self.duplicates),
            "missing_nodes": list(self.missing_nodes),
            "ignored_replies": self.ignored_replies,
        }


def merge_discovery(rounds: Sequence[DiscoveryRound]) -> tuple[tuple[DiscoveredEsc, ...],
                                                             tuple[str, ...],
                                                             tuple[int, ...]]:
    """Merge announcements by UID and report duplicate UIDs and node conflicts."""
    latest: dict[bytes, EscAnnouncement] = {}
    round_count: dict[bytes, int] = {}
    duplicates: list[str] = []
    for index, rnd in enumerate(rounds, start=1):
        per_uid: dict[bytes, int] = {}
        for announcement in rnd.announcements:
            per_uid[announcement.uid] = per_uid.get(announcement.uid, 0) + 1
            latest[announcement.uid] = announcement
        for uid, count in sorted(per_uid.items()):
            round_count[uid] = round_count.get(uid, 0) + 1
            if count > 1:
                duplicates.append(
                    "UID %s announced %d times in round %d"
                    % (uid.hex().upper(), count, index))

    by_node: dict[int, list[bytes]] = {}
    for uid, announcement in latest.items():
        if PROV_NODE_MIN <= announcement.node <= PROV_NODE_MAX:
            by_node.setdefault(announcement.node, []).append(uid)
    for node in sorted(by_node):
        claimants = sorted(by_node[node])
        if len(claimants) > 1:
            duplicates.append(
                "node %d claimed by multiple UIDs: %s"
                % (node, ", ".join(uid.hex().upper() for uid in claimants)))

    entries = tuple(
        DiscoveredEsc(uid=uid, node=announcement.node, mode=announcement.mode,
                      rounds=round_count.get(uid, 1))
        for uid, announcement in sorted(latest.items())
    )
    present = {entry.node for entry in entries if entry.assigned}
    missing = tuple(node for node in range(PROV_NODE_MIN, PROV_NODE_MAX + 1)
                    if node not in present)
    return entries, tuple(duplicates), missing


def format_discovery_table(report: DiscoveryReport) -> str:
    """A clean fixed-width table: UID, node (or UNASSIGNED), mode."""
    lines = []
    header = "%-14s  %-10s  %s" % ("UID", "NODE", "MODE")
    lines.append(header)
    lines.append("-" * len(header))
    for entry in report.entries:
        lines.append("%-14s  %-10s  %s"
                     % (entry.uid_text, entry.node_label, entry.mode_name))
    if not report.entries:
        lines.append("(no ESC answered)")
    for finding in report.duplicates:
        lines.append("DUPLICATE: %s" % finding)
    if report.missing_nodes:
        lines.append("MISSING NODE: %s"
                     % ", ".join(str(node) for node in report.missing_nodes))
    return "\n".join(lines)


class ProvisioningClient:
    """Send provisioning requests over an injected ``SerialControlTransport``.

    No transport is opened here: the live MAVLink adapter is injected by the
    CLI, and the host tests inject a fake.  A discovery round is safe to repeat
    (broadcast, read-only), but IDENTIFY and ASSIGN are sent at most once and
    never replayed automatically.
    """

    def __init__(self, transport: SerialControlTransport, device: int, *, clock: Callable[[], float] | None = None,
                 expected_source: tuple[int, int] | None = None,
                 transport_mode: str = "injected",
                 progress: Callable[[str], None] | None = None):
        self._transport = transport
        self._device = uploader.validate_fc_device(device)
        self._clock = clock if clock is not None else time.monotonic
        self._expected_source = expected_source
        self._transport_mode = transport_mode
        self._progress = progress
        self._ignored_replies = 0

    @property
    def ignored_replies(self) -> int:
        return self._ignored_replies

    def discover(self, *, rounds: int = DEFAULT_ROUNDS,
                 slot_count: int = DEFAULT_SLOT_COUNT,
                 slot_ms: int = DEFAULT_SLOT_MS,
                 seeds: Sequence[int] | None = None) -> DiscoveryReport:
        seed_values = plan_seeds(rounds) if seeds is None else tuple(seeds)
        if len(seed_values) != rounds:
            raise ProvRequestError("discovery needs exactly one seed per round")
        timeout_s = discover_timeout_s(slot_count, slot_ms)
        completed_rounds: list[DiscoveryRound] = []
        for seed in seed_values:
            request = plan_discover_round(seed, slot_count, slot_ms)
            self._send(request)
            completed_rounds.append(DiscoveryRound(
                seed=seed,
                announcements=self._discover_round(request, timeout_s)))
        entries, duplicates, missing = merge_discovery(completed_rounds)
        return DiscoveryReport(
            rounds=tuple(completed_rounds),
            entries=entries,
            duplicates=duplicates,
            missing_nodes=missing,
            seeds=tuple(seed_values),
            slot_count=slot_count,
            slot_ms=slot_ms,
            transport_mode=self._transport_mode,
            ignored_replies=self._ignored_replies,
        )

    def identify(self, uid: str | bytes,
                 duration_s: float = DEFAULT_IDENTIFY_DURATION_S) -> ProvResult:
        request = plan_identify(uid, duration_s)
        timeout_s = identify_timeout_s(duration_s)
        self._send(request)
        return self._terminal(request, timeout_s, verify_assign=False)

    def assign(self, uid: str | bytes, node: int) -> ProvResult:
        request = plan_assign(uid, node)
        self._send(request)
        return self._terminal(request, DEFAULT_ASSIGN_TIMEOUT_S, verify_assign=True)

    def _discover_round(self, request: ProvDiscoverRequest,
                        timeout_s: float) -> tuple[EscAnnouncement, ...]:
        announcements: list[EscAnnouncement] = []
        seen_queued = False
        for result in self._correlated(request, timeout_s):
            if result.status == RESULT_REJECTED:
                raise ProvisioningError(
                    "PROV_DISCOVER rejected by the flight controller",
                    stage="PROV_DISCOVER", result=result)
            if result.status == RESULT_QUEUED:
                seen_queued = True
                continue
            if result.status == RESULT_DISCOVERED:
                announcements.append(EscAnnouncement(
                    uid=result.uid, node=result.node, mode=result.sequence))
                continue
            # A terminal status correlated to this seed is authoritative even
            # when the admission event was lost in flight.
            _ = seen_queued
            if result.status != RESULT_COMPLETED:
                raise ProvisioningError(
                    "PROV_DISCOVER(seed=%d) ended %s"
                    % (request.seed, result.status_name),
                    stage="PROV_DISCOVER", result=result)
            self._report("discover seed=%d: %d ESC answered"
                         % (request.seed, len(announcements)))
            return tuple(announcements)
        raise ProvisioningError(
            "PROV_DISCOVER(seed=%d) produced no result" % request.seed,
            stage="PROV_DISCOVER", uncertain=True)

    def _terminal(self, request: ProvIdentifyRequest | ProvAssignRequest,
                  timeout_s: float, *, verify_assign: bool) -> ProvResult:
        label = prov_request_label(request)
        seen_queued = False
        for result in self._correlated(request, timeout_s):
            if result.status == RESULT_REJECTED:
                raise ProvisioningError(
                    "%s rejected by the flight controller" % label,
                    stage=label, result=result)
            if result.status == RESULT_QUEUED:
                seen_queued = True
                continue
            # QUEUED is informational.  A terminal status correlated to this
            # request is authoritative even when the admission event was lost:
            # the flight controller drops STATUSTEXT and SERIAL_CONTROL replies
            # under load, and requiring QUEUED turned every such round into a
            # false timeout while the device had in fact answered.
            _ = seen_queued
            if result.status != RESULT_COMPLETED:
                raise ProvisioningError(
                    "%s %s (%s)" % (label, result.status_name,
                                    result.ack_status_name),
                    stage=label, result=result)
            if verify_assign:
                if result.node != request.new_node:
                    raise ProvisioningError(
                        "PROV_ASSIGN completed with node %d, expected %d"
                        % (result.node, request.new_node),
                        stage=label, result=result, uncertain=True)
                if result.esc_status != 0:
                    raise ProvisioningError(
                        "PROV_ASSIGN completed with ESC status %s, expected PROV_OK"
                        % result.ack_status_name,
                        stage=label, result=result, uncertain=True)
            self._report("completed %s" % label)
            return result
        raise ProvisioningError("%s produced no result" % label,
                                stage=label, uncertain=True)

    def _correlates(self, request: ProvRequest, result: ProvResult) -> bool:
        if isinstance(request, ProvDiscoverRequest):
            # Every result of a round echoes the seed in ``length``.
            return (result.command == PROV_DISCOVER and
                    result.length == request.seed)
        if result.command != request.command:
            return False
        if result.status == RESULT_QUEUED:
            # The admission event echoes the request's length and may leave the
            # UID blank; it is never treated as completion.
            if any(result.uid) and result.uid != request.uid:
                return False
            return result.length == request.queue_length
        return result.uid == request.uid

    def _correlated(self, request: ProvRequest,
                    timeout_s: float) -> Iterator[ProvResult]:
        label = prov_request_label(request)
        deadline = self._clock() + timeout_s
        while True:
            remaining = deadline - self._clock()
            if remaining <= 0:
                raise ProvisioningError(
                    "no terminal %s result within %.1fs" % (label, timeout_s),
                    stage=label, uncertain=True)
            before_receive = self._clock()
            try:
                message = self._transport.receive(remaining)
            except Exception as exc:
                raise ProvisioningError(
                    "transport receive failed for %s: %s" % (label, exc),
                    stage=label, uncertain=True) from exc
            if message is None:
                if self._clock() == before_receive:
                    raise ProvisioningError(
                        "transport receive returned without waiting; "
                        "the %s deadline cannot advance" % label,
                        stage=label, uncertain=True)
                continue
            result = parse_prov_result(message, self._device,
                                       self._expected_source)
            if result is None or not self._correlates(request, result):
                # Foreign, malformed, stale or mismatched: never an answer.
                self._ignored_replies += 1
                continue
            yield result

    def _send(self, request: ProvRequest) -> None:
        label = prov_request_label(request)
        payload = request.encode()
        if parse_prov_request(payload) != request:
            raise ProvisioningError(
                "request is not the typed provisioning contract", stage=label)
        self._drain_stale()
        try:
            self._transport.send(self._device, payload)
        except Exception as exc:
            raise ProvisioningError(
                "transport send failed for %s: %s" % (label, exc),
                stage=label, uncertain=True) from exc

    def _drain_stale(self) -> None:
        for _ in range(MAX_DRAIN_MESSAGES):
            try:
                message = self._transport.receive(0.0)
            except Exception as exc:
                raise ProvisioningError(
                    "transport receive failed while draining replies: %s" % exc,
                    stage="DRAIN") from exc
            if message is None:
                return
            self._ignored_replies += 1

    def _report(self, line: str) -> None:
        if self._progress is not None:
            self._progress(line)


@dataclass(frozen=True)
class Assignment:
    """An operator decision: this UID owns this ESC Bus Node."""

    uid: bytes
    node: int
    mode: int = 0
    written: bool = False

    @property
    def uid_text(self) -> str:
        return self.uid.hex().upper()


def label_for_motor(motor: int) -> int:
    """The service label that addresses a pictured motor/arm."""
    _require_range("pictured_motor", motor, PROV_NODE_MIN, PROV_NODE_MAX)
    return MOTOR_TO_LABEL[motor]


def arm_for_motor(motor: int) -> str:
    _require_range("pictured_motor", motor, PROV_NODE_MIN, PROV_NODE_MAX)
    return ARM_ALIASES[motor - 1]


def format_arm_map() -> str:
    """The HEXA X map the operator reads before choosing a motor/arm."""
    lines = ["%-13s  %-4s  %s" % ("service_label", "arm", "node")]
    lines.append("-" * len(lines[0]))
    for label in range(1, NODE_COUNT + 1):
        motor = uploader.LABEL_TO_MOTOR[label]
        lines.append("%-13d  %-4s  %d" % (label, arm_for_motor(motor), motor))
    return "\n".join(lines)


def build_registry(assignments: Sequence[Assignment], firmware_track: str,
                   isp_provenance: str) -> dict[str, Any]:
    """Turn operator decisions into a ``uid_registry.schema.json`` v1 registry."""
    if not isinstance(firmware_track, str) or not firmware_track.strip():
        raise WizardError("firmware_track must be non-empty")
    if not isinstance(isp_provenance, str) or not isp_provenance.strip():
        raise WizardError("isp_provenance must be non-empty")
    if not assignments:
        raise WizardError("no ESC was assigned a node")
    if len({assignment.uid for assignment in assignments}) != len(assignments):
        raise WizardError("duplicate UID in the operator assignments")
    nodes = [assignment.node for assignment in assignments]
    if len(set(nodes)) != len(nodes):
        raise WizardError("duplicate node in the operator assignments")
    entries = []
    for assignment in sorted(assignments, key=lambda item: label_for_motor(item.node)):
        _require_range("node", assignment.node, PROV_NODE_MIN, PROV_NODE_MAX)
        entries.append({
            "uid": assignment.uid.hex().upper(),
            "service_label": label_for_motor(assignment.node),
            "pictured_motor": assignment.node,
            "node": assignment.node,
            "firmware_track": firmware_track,
            "isp_provenance": isp_provenance,
        })
    return {"version": 1, "entries": entries}


def write_registry(path: str | Path, registry: dict[str, Any]) -> dict[str, Any]:
    """Write the registry atomically and re-read it with the uploader's validator.

    The uploader's ``load_registry`` is the single definition of a usable
    registry, so a file that fails it is never left in place.
    """
    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    text = json.dumps(registry, indent=2, sort_keys=True) + "\n"
    handle = tempfile.NamedTemporaryFile(
        "w", encoding="utf-8", dir=str(destination.parent),
        prefix=destination.name + ".", suffix=".tmp", delete=False)
    try:
        with handle:
            handle.write(text)
        loaded = uploader.load_registry(handle.name)
        os.replace(handle.name, destination)
    except BaseException:
        try:
            os.unlink(handle.name)
        except OSError:
            pass
        raise
    return loaded


@dataclass(frozen=True)
class WizardOutcome:
    registry: dict[str, Any]
    registry_path: Path
    assignments: tuple[Assignment, ...]
    missing_nodes: tuple[int, ...]
    skipped: tuple[bytes, ...]
    identifies: int
    assigns: int

    def to_dict(self) -> dict[str, Any]:
        return {
            "mode": "prov-wizard",
            "transport_mode": "mavlink-live",
            "hardware_validated": False,
            "esc_bus_validated": False,
            "registry_path": str(self.registry_path),
            "registry": self.registry,
            "assignments": [
                {"uid": item.uid_text, "node": item.node, "written": item.written}
                for item in self.assignments
            ],
            "missing_nodes": list(self.missing_nodes),
            "skipped": [uid.hex().upper() for uid in self.skipped],
            "requests_sent": {"identify": self.identifies, "assign": self.assigns},
        }


def run_wizard(client: ProvisioningClient, registry_path: str | Path, *,
               rounds: int = DEFAULT_ROUNDS,
               slot_count: int = DEFAULT_SLOT_COUNT,
               slot_ms: int = DEFAULT_SLOT_MS,
               seeds: Sequence[int] | None = None,
               reassign_all: bool = False,
               firmware_track: str,
               isp_provenance: str,
               blink_duration_s: float = BLINK_DURATION_S,
               stdin: Any = None,
               stdout: Any = None) -> WizardOutcome:
    """Blink every ESC, ask the operator for its node, then write the registry."""
    read_line = stdin if stdin is not None else sys.stdin
    out = stdout if stdout is not None else sys.stdout
    def say(line: str = "") -> None:
        print(line, file=out)

    report = client.discover(rounds=rounds, slot_count=slot_count,
                             slot_ms=slot_ms, seeds=seeds)
    if report.duplicates:
        raise WizardError(
            "discovery is ambiguous, refusing to assign: %s"
            % "; ".join(report.duplicates))
    if not report.entries:
        raise WizardError("no ESC answered discovery")

    say(format_discovery_table(report))
    say()
    say(format_arm_map())
    say()

    assignments: list[Assignment] = []
    skipped: list[bytes] = []
    identifiers = 0
    assigns = 0
    for entry in report.entries:
        if entry.assigned and not reassign_all:
            assignments.append(Assignment(uid=entry.uid, node=entry.node,
                                          mode=entry.mode, written=False))
            say("UID %s already carries node %d; keeping it (use --reassign-all "
                "to change it)" % (entry.uid_text, entry.node))
            continue

        say("ESC UID %s  node %s  mode %s"
            % (entry.uid_text, entry.node_label, entry.mode_name))
        identifiers += 1
        say("blinking this ESC's LED for %.1fs" % blink_duration_s)
        _try_blink(client, entry.uid, blink_duration_s, say)

        decided: Assignment | None = None
        while decided is None:
            say(WIZARD_PROMPT)
            raw = read_line.readline()
            if raw == "":
                raise WizardError("input closed before every ESC was assigned")
            token = raw.strip().lower()
            if token == "":
                continue
            if token == "q":
                raise WizardError("operator quit; no registry was written")
            if token == "s":
                skipped.append(entry.uid)
                say("skipped UID %s" % entry.uid_text)
                break
            if token == "r":
                identifiers += 1
                say("re-blinking UID %s for %.1fs" % (entry.uid_text, blink_duration_s))
                _try_blink(client, entry.uid, blink_duration_s, say)
                continue
            node = _selection_node(token)
            if node is None:
                say("unrecognized choice %r" % token)
                continue
            holder = [item for item in assignments if item.node == node]
            if holder:
                say("node %d is already assigned to UID %s"
                    % (node, holder[0].uid_text))
                continue
            if node == entry.node:
                decided = Assignment(uid=entry.uid, node=node, mode=entry.mode)
                say("UID %s already carries node %d; no Flash write"
                    % (entry.uid_text, node))
                break
            assigns += 1
            try:
                result = client.assign(entry.uid, node)
            except ProvisioningError as exc:
                say("assign failed: %s" % exc)
                continue
            decided = Assignment(uid=entry.uid, node=result.node,
                                 mode=entry.mode, written=True)
            say("UID %s now carries node %d (%s)"
                % (entry.uid_text, result.node, result.ack_status_name))
            break
        if decided is not None:
            assignments.append(decided)

    if not assignments:
        raise WizardError("no ESC was assigned; no registry was written")
    registry = build_registry(assignments, firmware_track, isp_provenance)
    loaded = write_registry(registry_path, registry)
    covered = {item.node for item in assignments}
    missing = tuple(node for node in range(PROV_NODE_MIN, PROV_NODE_MAX + 1)
                    if node not in covered)
    if missing:
        say("warning: no ESC is assigned node %s"
            % ", ".join(str(node) for node in missing))
    say("wrote %s with %d entries" % (registry_path, len(loaded["entries"])))
    return WizardOutcome(
        registry=loaded,
        registry_path=Path(registry_path),
        assignments=tuple(assignments),
        missing_nodes=missing,
        skipped=tuple(skipped),
        identifies=identifiers,
        assigns=assigns,
    )


def _try_blink(client: ProvisioningClient, uid: bytes, duration_s: float,
               say: Callable[[str], None]) -> None:
    try:
        client.identify(uid, duration_s)
    except ProvisioningError as exc:
        say("identify failed: %s" % exc)


def _selection_node(token: str) -> int | None:
    """Map an operator token to a pictured motor/arm number, or None.

    ``r`` is the re-blink verb, so the right arm is selected by ``1`` (or its
    other spelling, the motor number); every other arm alias is unambiguous.
    """
    if token.isdigit():
        value = int(token)
        return value if PROV_NODE_MIN <= value <= PROV_NODE_MAX else None
    if token in ARM_ALIASES[1:]:
        return ARM_ALIASES.index(token) + 1
    return None


def _transport_arguments(parser: argparse.ArgumentParser) -> None:
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--dry-run", action="store_true",
                      help="encode and print requests; never opens a transport")
    mode.add_argument("--live", action="store_true",
                      help="explicitly open MAVLink and send the typed requests")
    parser.add_argument("--connect", help="pymavlink connection string, for --live only")
    parser.add_argument("--device", type=int,
                        help="must be SERIAL_CONTROL_SERIAL3 (103), for --live only")
    parser.add_argument("--source-system", type=int, default=255)
    parser.add_argument("--source-component", type=int, default=190)
    parser.add_argument("--target-system", type=int)
    parser.add_argument("--target-component", type=int, default=1)
    parser.add_argument("--heartbeat-timeout", type=float, default=10.0)


def _discovery_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--rounds", type=int, default=DEFAULT_ROUNDS)
    parser.add_argument("--slot-count", type=int, default=DEFAULT_SLOT_COUNT)
    parser.add_argument("--slot-ms", type=int, default=DEFAULT_SLOT_MS)
    parser.add_argument("--seed", type=int,
                        help="base discovery seed; --dry-run defaults to %d, "
                             "--live draws a random one" % DEFAULT_SEED)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    subcommands = parser.add_subparsers(dest="subcommand", required=True)

    discover = subcommands.add_parser(
        "discover", help="multi-round UID/node discovery",
        formatter_class=argparse.RawDescriptionHelpFormatter)
    _transport_arguments(discover)
    _discovery_arguments(discover)
    discover.add_argument("--json", action="store_true",
                          help="print the merged report as JSON instead of a table")

    identify = subcommands.add_parser(
        "identify", help="blink one ESC's P4.1 LED")
    _transport_arguments(identify)
    identify.add_argument("--uid", required=True)
    identify.add_argument("--duration-s", type=float,
                          default=DEFAULT_IDENTIFY_DURATION_S)

    assign = subcommands.add_parser(
        "assign", help="write a node ID to one ESC's persistent ESCN page")
    _transport_arguments(assign)
    assign.add_argument("--uid", required=True)
    assign.add_argument("--node", type=int, required=True)

    wizard = subcommands.add_parser(
        "wizard", help="interactive provisioning that writes the UID registry")
    _transport_arguments(wizard)
    _discovery_arguments(wizard)
    wizard.add_argument("--registry", required=True,
                        help="registry JSON to write for upload_serial_control.py")
    wizard.add_argument("--reassign-all", action="store_true",
                        help="re-prompt for ESCs that already carry a node")
    wizard.add_argument("--firmware-track", required=True)
    wizard.add_argument("--isp-provenance",
                        help="manual provenance record; defaults to a "
                             "PROV_ASSIGN timestamp")
    return parser


def _check_transport_arguments(parser: argparse.ArgumentParser,
                               args: argparse.Namespace) -> None:
    if hasattr(args, "rounds"):
        try:
            _require_range("rounds", args.rounds, 1, MAX_ROUNDS)
            _require_range("slot_count", args.slot_count, SLOT_COUNT_MIN,
                           SLOT_COUNT_MAX)
            _require_range("slot_ms", args.slot_ms, SLOT_MS_MIN, SLOT_MS_MAX)
            if args.seed is not None:
                _require_range("seed", args.seed, SEED_MIN, SEED_MAX)
        except ProvRequestError as exc:
            parser.error(str(exc))
    if args.dry_run:
        return
    if not args.connect:
        parser.error("--live requires --connect")
    if args.device is None:
        parser.error("--live requires --device")
    try:
        uploader.validate_fc_device(args.device)
        _require_range("source_system", args.source_system, 1, 255)
        _require_range("source_component", args.source_component, 1, 255)
        if args.target_system is not None:
            _require_range("target_system", args.target_system, 1, 255)
        _require_range("target_component", args.target_component, 1, 255)
        if args.heartbeat_timeout <= 0:
            raise ProvRequestError("heartbeat_timeout must be positive")
    except (ProvRequestError, uploader.RequestError) as exc:
        parser.error(str(exc))


def _open_client(args: argparse.Namespace) -> tuple[ProvisioningClient,
                                                    MavlinkSerialControlLink]:
    link = uploader.open_mavlink_link(
        args.connect,
        source_system=args.source_system,
        source_component=args.source_component,
        target_system=args.target_system,
        target_component=args.target_component,
        heartbeat_timeout_s=args.heartbeat_timeout,
        request_parser=parse_prov_request,
    )
    client = ProvisioningClient(
        link, args.device,
        # Replies come from the addressed FC, never from this GCS's own IDs.
        expected_source=(link.target_system, link.target_component),
        transport_mode="mavlink-live",
        progress=lambda line: print(line, file=sys.stderr),
    )
    return client, link


def _seeds(args: argparse.Namespace, *, dry_run: bool) -> tuple[int, ...]:
    if args.seed is not None:
        return plan_seeds(args.rounds, args.seed)
    if dry_run:
        return plan_seeds(args.rounds, DEFAULT_SEED)
    return plan_seeds(args.rounds, random_seed())


def _encoded_plan(requests: Sequence[ProvRequest]) -> list[dict[str, Any]]:
    rows = []
    for index, request in enumerate(requests, start=1):
        payload = request.encode()
        row = {
            "round": index,
            "command": prov_request_label(request),
            "wire_length": len(payload),
            "payload": payload.hex().upper(),
        }
        if isinstance(request, ProvDiscoverRequest):
            row["seed"] = request.seed
            row["slot_count"] = request.slot_count
            row["slot_ms"] = request.slot_ms
        elif isinstance(request, ProvIdentifyRequest):
            row["uid"] = request.uid.hex().upper()
            row["duration_100ms"] = request.duration_100ms
        else:
            row["uid"] = request.uid.hex().upper()
            row["new_node"] = request.new_node
        rows.append(row)
    return rows


def _plan_payload(kind: str, requests: Sequence[ProvRequest]) -> dict[str, Any]:
    return {
        "mode": kind,
        "transport_opened": False,
        "hardware_validated": False,
        "esc_bus_validated": False,
        "requests": _encoded_plan(requests),
    }


def _failed(status: int, payload: dict[str, Any]) -> int:
    print(json.dumps(payload, indent=2, sort_keys=True))
    return status


def _result_payload(kind: str, result: ProvResult) -> dict[str, Any]:
    payload = result.to_dict()
    payload["mode"] = kind
    payload["transport_opened"] = True
    payload["hardware_validated"] = False
    payload["esc_bus_validated"] = False
    return payload


def _run_discover(args: argparse.Namespace) -> int:
    seeds = _seeds(args, dry_run=args.dry_run)
    if args.dry_run:
        plan = _plan_payload("prov-discover-plan", tuple(
            plan_discover_round(seed, args.slot_count, args.slot_ms)
            for seed in seeds))
        plan["slot_count"] = args.slot_count
        plan["slot_ms"] = args.slot_ms
        plan["timeout_s"] = discover_timeout_s(args.slot_count, args.slot_ms)
        print(json.dumps(plan, indent=2, sort_keys=True))
        return 0
    client, link = _open_client(args)
    try:
        report = client.discover(rounds=args.rounds, slot_count=args.slot_count,
                                 slot_ms=args.slot_ms, seeds=seeds)
    finally:
        link.close()
    if args.json:
        print(json.dumps(report.to_dict(), indent=2, sort_keys=True))
    else:
        print(format_discovery_table(report))
    return 0


def _run_identify(args: argparse.Namespace) -> int:
    request = plan_identify(args.uid, args.duration_s)
    if args.dry_run:
        plan = _plan_payload("prov-identify-plan", (request,))
        plan["uid"] = request.uid.hex().upper()
        plan["duration_s"] = args.duration_s
        plan["timeout_s"] = identify_timeout_s(args.duration_s)
        print(json.dumps(plan, indent=2, sort_keys=True))
        return 0
    client, link = _open_client(args)
    try:
        result = client.identify(args.uid, args.duration_s)
    finally:
        link.close()
    print(json.dumps(_result_payload("prov-identify", result),
                     indent=2, sort_keys=True))
    return 0


def _run_assign(args: argparse.Namespace) -> int:
    try:
        request = plan_assign(args.uid, args.node)
    except (ProvRequestError, uploader.RequestError) as exc:
        return _failed(1, {
            "mode": "prov-assign",
            "error": str(exc),
            "hardware_validated": False,
            "esc_bus_validated": False,
        })
    if args.dry_run:
        plan = _plan_payload("prov-assign-plan", (request,))
        plan["uid"] = request.uid.hex().upper()
        plan["new_node"] = request.new_node
        plan["timeout_s"] = DEFAULT_ASSIGN_TIMEOUT_S
        print(json.dumps(plan, indent=2, sort_keys=True))
        return 0
    client, link = _open_client(args)
    try:
        result = client.assign(args.uid, args.node)
    finally:
        link.close()
    print(json.dumps(_result_payload("prov-assign", result),
                     indent=2, sort_keys=True))
    return 0


def _run_wizard(args: argparse.Namespace) -> int:
    seeds = _seeds(args, dry_run=args.dry_run)
    if args.dry_run:
        plan = _plan_payload("prov-wizard-plan", tuple(
            plan_discover_round(seed, args.slot_count, args.slot_ms)
            for seed in seeds))
        plan["registry"] = str(args.registry)
        plan["registry_written"] = False
        plan["interactive"] = [
            "PROV_IDENTIFY per discovered ESC (blink, 'r' re-blinks)",
            "PROV_ASSIGN per operator choice of motor/node or arm",
        ]
        print(json.dumps(plan, indent=2, sort_keys=True))
        return 0
    isp_provenance = args.isp_provenance or (
        "PROV_ASSIGN %s" % time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()))
    client, link = _open_client(args)
    try:
        outcome = run_wizard(
            client, args.registry,
            rounds=args.rounds, slot_count=args.slot_count,
            slot_ms=args.slot_ms, seeds=seeds,
            reassign_all=args.reassign_all,
            firmware_track=args.firmware_track,
            isp_provenance=isp_provenance,
            # Operator-facing table, prompts and warnings stay off stdout so a
            # caller can read the summary JSON without stripping text.
            stdout=sys.stderr,
        )
    finally:
        link.close()
    print(json.dumps(outcome.to_dict(), indent=2, sort_keys=True))
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    _check_transport_arguments(parser, args)
    handlers = {
        "discover": _run_discover,
        "identify": _run_identify,
        "assign": _run_assign,
        "wizard": _run_wizard,
    }
    try:
        return handlers[args.subcommand](args)
    except ProvisioningError as exc:
        payload = exc.to_dict()
        payload["mode"] = "prov-%s" % args.subcommand
        return _failed(1, payload)
    except (WizardError, UpdatePlanError, uploader.UploadError,
            uploader.RequestError, ProvRequestError, OSError, ValueError) as exc:
        return _failed(1, {
            "mode": "prov-%s" % args.subcommand,
            "error": str(exc),
            "hardware_validated": False,
            "esc_bus_validated": False,
        })


if __name__ == "__main__":
    raise SystemExit(main())
