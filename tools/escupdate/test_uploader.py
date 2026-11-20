#!/usr/bin/env python3
"""Host-only tests for the ESC update dry-run planner.
AP_FLAKE8_CLEAN
"""

import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import upload_serial_control as uploader


UID = "11223344556677"


class Image:
    image_bytes = b"image"
    entry_address = 0xFF100E


def registry_entry(uid=UID, label=1, motor=1, node=1):
    return {
        "uid": uid,
        "service_label": label,
        "pictured_motor": motor,
        "node": node,
        "firmware_track": "bootapp-dev",
        "isp_provenance": "manual-record-2026-11-20",
    }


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
        self.registry.write_text(json.dumps({"version": 1, "entries": [registry_entry(label=2, motor=4, node=1)]}), encoding="utf-8")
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

    def test_transport_fails_closed(self):
        with self.assertRaises(RuntimeError):
            uploader.run_transport("never-opened")

    def test_unknown_uid_rejected(self):
        with self.assertRaises(uploader.UpdatePlanError):
            uploader.select_target(uploader.load_registry(self.registry), "AABBCCDDEEFF00")


if __name__ == "__main__":
    unittest.main()
