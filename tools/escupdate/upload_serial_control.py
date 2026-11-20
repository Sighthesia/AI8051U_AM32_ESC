#!/usr/bin/env python3
"""Validate and plan an AI8051U update without opening a device port.

This is deliberately a dry-run planner. SERIAL_CONTROL transport, ISP, and
ESCBus access are not implemented here and always fail closed.
"""

from __future__ import annotations

import argparse
import binascii
import hashlib
import importlib.util
import json
from pathlib import Path
from typing import Any

BOOT_ABI = 1
MAX_ATTEMPTS = 3
REPLY_TIMEOUT_MS = 250
NODE_COUNT = 6
LABEL_TO_MOTOR = {1: 1, 2: 4, 3: 6, 4: 2, 5: 3, 6: 5}


class UpdatePlanError(ValueError):
    """Input cannot safely produce an update plan."""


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


def validate_image(path: str | Path, expected_sha256: str | None = None):
    manifest = _load_image_manifest()
    try:
        image = manifest.validate_bootapp_hex(path, expected_sha256=expected_sha256)
    except (OSError, ValueError) as exc:
        raise UpdatePlanError("BootApp HEX rejected: %s" % exc) from exc
    if not image.image_bytes or len(image.image_bytes) > 0xE600:
        raise UpdatePlanError("BootApp image length is outside 1..0xE600")
    return image


def make_dry_run(image_path: str | Path, registry_path: str | Path, uid: str,
                 expected_sha256: str | None = None) -> dict[str, Any]:
    registry = load_registry(registry_path)
    target = select_target(registry, uid)
    image = validate_image(image_path, expected_sha256)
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
         "attempts": MAX_ATTEMPTS, "timeout_ms": REPLY_TIMEOUT_MS},
    ])
    for sequence, offset in enumerate(range(0, len(image.image_bytes), 22), start=1):
        chunk = image.image_bytes[offset:offset + 22]
        actions.append({"command": "MAINT_DATA", "node": target["node"],
                        "sequence": sequence, "offset": offset,
                        "chunk_length": len(chunk),
                        "attempts": MAX_ATTEMPTS,
                        "timeout_ms": REPLY_TIMEOUT_MS})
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
        "boot_abi": BOOT_ABI,
        "reset_entry": image.entry_address,
        "max_attempts": MAX_ATTEMPTS,
        "reply_timeout_ms": REPLY_TIMEOUT_MS,
        "actions": actions,
        "result": "PLAN_ONLY_NOT_FLASHABLE",
    }


def run_transport(*_args, **_kwargs):
    raise RuntimeError("fail closed: SERIAL_CONTROL transport is not implemented; no port was opened")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", required=True)
    parser.add_argument("--registry", required=True)
    parser.add_argument("--uid", required=True)
    parser.add_argument("--sha256")
    parser.add_argument("--dry-run", action="store_true", help="required; planning never opens a port")
    args = parser.parse_args(argv)
    if not args.dry_run:
        parser.error("only --dry-run is supported; serial transport is intentionally unavailable")
    try:
        print(json.dumps(make_dry_run(args.image, args.registry, args.uid, args.sha256),
                         sort_keys=True, indent=2))
    except UpdatePlanError as exc:
        parser.error(str(exc))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
