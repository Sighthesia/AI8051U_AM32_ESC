#!/usr/bin/env python3
"""Host tests for check_layout_constants.

Every mutation writes a copy into a temporary tree; the repository files are
only read.  The flight-controller and uploader fixtures are generated from the
protocol header at test time, so these tests never hard-code a layout value of
their own -- they only move one copy at a time and prove the checker notices.
"""

import tempfile
import unittest
from pathlib import Path

import check_layout_constants as lc

PROTOCOL_HEADER_TEXT = lc._read(lc.REPO / lc.PROTOCOL_HEADER)
MANIFEST_TOOL_TEXT = lc._read(lc.REPO / lc.MANIFEST_TOOL)
SETTINGS_HEADER_TEXT = lc._read(lc.REPO / lc.SETTINGS_HEADER)
LAYOUT_INCLUDE_TEXT = lc._read(lc.REPO / lc.LAYOUT_INCLUDE)
BOOTAPP_STARTUP_TEXT = lc._read(lc.REPO / lc.BOOTAPP_STARTUP)
BOOTAPP_VECTORS_TEXT = lc._read(lc.REPO / lc.BOOTAPP_VECTORS)


def header(name):
    """Read one evaluated header constant, so the fixtures follow the header."""
    values, error = lc._load(lc._c_defines, lc.REPO / lc.PROTOCOL_HEADER,
                             "header")
    assert not error, error
    return lc._value(values, error, lc.PROTOCOL_HEADER, name)


FC_TEMPLATE = """\
// Generated for the layout-constant tests from the ESC protocol header.
#include <cstdint>

constexpr uint16_t UPDATE_MIN_IMAGE_LENGTH = 0x%(minimum)X;
constexpr uint16_t UPDATE_MAX_IMAGE_LENGTH = 0x%(maximum)X;
constexpr uint32_t UPDATE_APP_ORIGIN = 0x%(origin)X;
constexpr uint16_t UPDATE_IMAGE_ABI = %(abi)d;
"""

UPLOADER_TEMPLATE = """\
IMAGE_ORIGIN = 0x%(origin)X
IMAGE_ABI = %(abi)d
IMAGE_LENGTH_FLOOR = 0x%(minimum)X
IDENTITY_OFFSET = 0x%(offset)X
IDENTITY_RECORD_LEN = %(length)d
UPDATE_MAX_IMAGE_LENGTH = 0x%(maximum)X
MAX_ATTEMPTS = 3
"""

LAYOUT_CHECK_IDS = ["LAY-%02d" % number for number in range(1, 21)]


def failed_ids(results):
    return [item.check_id for item in results if not item.ok]


class LayoutConstantTests(unittest.TestCase):
    def setUp(self):
        self._directory = tempfile.TemporaryDirectory()
        self.addCleanup(self._directory.cleanup)
        self.directory = Path(self._directory.name)

    def write(self, relative, text):
        path = self.directory / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return str(path)

    def values(self, **overrides):
        values = {
            "origin": header("ESCUPDATE_APP_ORIGIN"),
            "maximum": header("ESCUPDATE_MAX_IMAGE_BYTES"),
            "minimum": header("ESCUPDATE_IMAGE_MIN_BYTES"),
            "offset": header("ESCUPDATE_IDENTITY_OFFSET"),
            "length": header("ESCUPDATE_IDENTITY_LEN"),
            "abi": header("ESCUPDATE_IMAGE_ABI"),
        }
        values.update(overrides)
        return values

    def fc_root(self, **overrides):
        path = self.write(lc.FC_UPDATE_SESSION,
                          FC_TEMPLATE % self.values(**overrides))
        # <root>/libraries/AP_ESCBase/ESCBase_UpdateSession.h
        return str(Path(path).parents[2])

    def uploader_root(self, **overrides):
        path = self.write(lc.UPLOADER_SCRIPT,
                          UPLOADER_TEMPLATE % self.values(**overrides))
        return str(Path(path).parents[2])

    def layout(self, **kwargs):
        # Build each fixture only when the caller did not pass one: the
        # builders write to the same temporary path, so an eager default would
        # overwrite a mutation before the checker read it.
        if "fc" not in kwargs:
            kwargs["fc"] = self.fc_root()
        if "uploader" not in kwargs:
            kwargs["uploader"] = self.uploader_root()
        return lc.check_layout_constants(**kwargs)

    def mutated(self, text, old, new, name):
        self.assertIn(old, text)
        return self.write(name, text.replace(old, new, 1))

    # ---- the passing baseline ----

    def test_repository_layout_passes_without_partner_repositories(self):
        results = lc.check_layout_constants()
        self.assertEqual(failed_ids(results), [])
        self.assertEqual([item.check_id for item in results],
                         LAYOUT_CHECK_IDS[:10])

    def test_full_run_covers_every_check(self):
        results = self.layout()
        self.assertEqual([item.check_id for item in results], LAYOUT_CHECK_IDS)
        self.assertEqual(failed_ids(results), [])

    def test_real_partner_repositories_still_agree(self):
        """Runs against the sibling worktrees when they are checked out."""
        fc = Path("/home/Sighthesia/0_Files/Producing/Hardware/MCU/Infineon/"
                  "ardupilot-escbus")
        uploader = Path("/home/Sighthesia/.pi/worktrees/am32-bootloader/"
                        "escupdate-tools")
        if not (fc / lc.FC_UPDATE_SESSION).is_file():
            self.skipTest("no flight-controller worktree")
        if not (uploader / lc.UPLOADER_SCRIPT).is_file():
            self.skipTest("no uploader worktree")
        self.assertEqual(failed_ids(lc.check_layout_constants(fc=fc,
                                                             uploader=uploader)),
                         [])

    # ---- the protocol header ----

    def test_missing_header_macro_is_rejected_not_skipped(self):
        header_path = self.mutated(
            PROTOCOL_HEADER_TEXT,
            "#define ESCUPDATE_MANIFEST_ABI              2u\n", "", "h.h")
        results = self.layout(protocol_header=header_path)
        self.assertIn("LAY-01", failed_ids(results))
        self.assertIn("ESCUPDATE_MANIFEST_ABI", results[0].detail)

    def test_moved_loader_origin_is_rejected_in_every_loader_copy(self):
        header_path = self.mutated(
            PROTOCOL_HEADER_TEXT, "0x00FF5000ul", "0x00FF2000ul", "h.h")
        results = self.layout(protocol_header=header_path)
        # APP_LIMIT and the declared window did not move, so LAY-12 and LAY-16
        # still hold; LAY-02 now fails because the window no longer equals
        # APP_LIMIT - APP_ORIGIN, and every copy of the *loader* origin fails.
        # The deployed image's own copies (LAY-06/07/09/10) do not follow the
        # header any more: they are the whole code area below the settings page.
        self.assertEqual(
            failed_ids(results),
            ["LAY-02", "LAY-08", "LAY-11", "LAY-15"])

    def test_max_image_bytes_drift_is_rejected(self):
        header_path = self.mutated(
            PROTOCOL_HEADER_TEXT,
            "#define ESCUPDATE_MAX_IMAGE_BYTES   0xA600u",
            "#define ESCUPDATE_MAX_IMAGE_BYTES   0xE601u", "h.h")
        results = self.layout(protocol_header=header_path)
        self.assertIn("LAY-02", failed_ids(results))
        self.assertIn("LAY-12", failed_ids(results))
        self.assertIn("LAY-16", failed_ids(results))

    def test_image_min_bytes_drift_is_rejected(self):
        header_path = self.mutated(
            PROTOCOL_HEADER_TEXT, "#define ESCUPDATE_IMAGE_MIN_BYTES           "
            "(ESCUPDATE_IDENTITY_OFFSET \\\n"
            "                                             + "
            "ESCUPDATE_IDENTITY_LEN)",
            "#define ESCUPDATE_IMAGE_MIN_BYTES   0x211", "h.h")
        results = self.layout(protocol_header=header_path)
        self.assertIn("LAY-03", failed_ids(results))
        self.assertIn("LAY-13", failed_ids(results))
        self.assertIn("LAY-17", failed_ids(results))

    def test_manifest_length_drift_is_rejected(self):
        header_path = self.mutated(
            PROTOCOL_HEADER_TEXT,
            "#define ESCUPDATE_MANIFEST_LEN              24u",
            "#define ESCUPDATE_MANIFEST_LEN              26u", "h.h")
        results = self.layout(protocol_header=header_path)
        self.assertIn("LAY-04", failed_ids(results))

    def test_shared_manifest_and_image_abi_is_rejected(self):
        header_path = self.mutated(
            PROTOCOL_HEADER_TEXT,
            "#define ESCUPDATE_MANIFEST_ABI              2u",
            "#define ESCUPDATE_MANIFEST_ABI              1u", "h.h")
        results = self.layout(protocol_header=header_path)
        self.assertIn("LAY-05", failed_ids(results))

    def test_unreadable_header_is_a_failure_not_an_error(self):
        results = self.layout(protocol_header=str(self.directory / "absent.h"))
        # LAY-01..05 and LAY-08 read the header; LAY-11..20 read the partner
        # fixtures built from it.  LAY-06/07/09/10 read image_manifest.py,
        # targets.h, START251.A51 and bootapp_vectors.a51, so they still pass.
        self.assertEqual(
            failed_ids(results),
            ["LAY-01", "LAY-02", "LAY-03", "LAY-04", "LAY-05", "LAY-08"]
            + ["LAY-%02d" % number for number in range(11, 21)])
        self.assertIn("cannot read", results[0].detail)

    def test_unevaluable_header_expression_is_rejected(self):
        header_path = self.mutated(
            PROTOCOL_HEADER_TEXT, "0x00FF5000ul",
            "0x00FF5000ul + undefined_constant", "h.h")
        results = self.layout(protocol_header=header_path)
        self.assertIn("LAY-01", failed_ids(results))
        self.assertIn("undefined_constant", results[0].detail)

    # ---- the ESC copies ----

    def test_manifest_APP_ORIGIN_drift_is_rejected(self):
        path = self.mutated(MANIFEST_TOOL_TEXT, "APP_ORIGIN = APP_BANK\n",
                            "APP_ORIGIN = APP_BANK + 0x1000\n", "m.py")
        results = self.layout(manifest_tool=path)
        # LAY-09/10 compare the startup and vector-table operands with
        # APP_ORIGIN - CODE_BANK, so a moved manifest origin fails them too.
        self.assertEqual(failed_ids(results), ["LAY-06", "LAY-09", "LAY-10"])

    def test_manifest_APP_LIMIT_drift_is_rejected(self):
        path = self.mutated(MANIFEST_TOOL_TEXT, "APP_LIMIT = APP_BANK + 0xF800",
                            "APP_LIMIT = APP_BANK + 0xF000", "m.py")
        results = self.layout(manifest_tool=path)
        self.assertEqual(failed_ids(results), ["LAY-07"])

    def test_settings_page_drift_is_rejected(self):
        path = self.mutated(SETTINGS_HEADER_TEXT,
                            "#define EEPROM_START_ADD\t\t\t(uint32_t)0xFFF800",
                            "#define EEPROM_START_ADD\t\t\t(uint32_t)0xFFFA00",
                            "targets.h")
        results = self.layout(settings_header=path)
        self.assertEqual(failed_ids(results), ["LAY-07"])

    def test_layout_include_offset_drift_is_rejected(self):
        path = self.mutated(LAYOUT_INCLUDE_TEXT, "EQU     5000H",
                            "EQU     6000H", "l.inc")
        results = self.layout(layout_include=path)
        self.assertEqual(failed_ids(results), ["LAY-08"])

    def test_startup_cseg_drift_is_rejected(self):
        path = self.mutated(BOOTAPP_STARTUP_TEXT, "CSEG\tAT\t0000H",
                            "CSEG\tAT\t1000H", "s.A51")
        results = self.layout(bootapp_startup=path)
        self.assertEqual(failed_ids(results), ["LAY-09"])

    def test_startup_without_the_reset_label_is_rejected(self):
        path = self.mutated(BOOTAPP_STARTUP_TEXT, "?C?STARTUP{Prefix}:",
                            "?C?BOOTENTRY{Prefix}:", "s.A51")
        results = self.layout(bootapp_startup=path)
        self.assertEqual(failed_ids(results), ["LAY-09"])
        self.assertIn("expected exactly 1", results[8].detail)

    def test_vector_table_base_drift_is_rejected(self):
        path = self.mutated(BOOTAPP_VECTORS_TEXT, "AT 0FF0003H",
                            "AT 0FF1003H", "v.a51")
        results = self.layout(bootapp_vectors=path)
        self.assertEqual(failed_ids(results), ["LAY-10"])

    def test_vector_table_without_slots_is_rejected(self):
        path = self.write("empty.a51", "; no table here\n        END\n")
        results = self.layout(bootapp_vectors=path)
        self.assertEqual(failed_ids(results), ["LAY-10"])
        self.assertIn("declares no ?PR?IV?n", results[9].detail)

    def test_vector_table_with_a_moved_slot_is_rejected(self):
        path = self.mutated(BOOTAPP_VECTORS_TEXT, "AT 0FF000BH",
                            "AT 0FF0013H", "v.a51")
        results = self.layout(bootapp_vectors=path)
        self.assertEqual(failed_ids(results), ["LAY-10"])
        self.assertIn("8-byte stride", results[9].detail)

    def test_vector_table_with_a_missing_slot_is_rejected(self):
        path = self.mutated(BOOTAPP_VECTORS_TEXT,
                            "?PR?IV?5      SEGMENT CODE AT 0FF002BH",
                            "?PR?IV?6      SEGMENT CODE AT 0FF002BH", "v.a51")
        results = self.layout(bootapp_vectors=path)
        self.assertEqual(failed_ids(results), ["LAY-10"])
        self.assertIn("with no gap", results[9].detail)

    # ---- the partner repositories ----

    def test_fc_app_origin_drift_is_rejected(self):
        results = self.layout(fc=self.fc_root(origin=0xFF2000))
        self.assertEqual(failed_ids(results), ["LAY-11"])

    def test_fc_max_image_length_drift_is_rejected(self):
        results = self.layout(fc=self.fc_root(maximum=0xE500))
        self.assertEqual(failed_ids(results), ["LAY-12"])

    def test_fc_min_image_length_drift_is_rejected(self):
        results = self.layout(fc=self.fc_root(minimum=0x200))
        self.assertEqual(failed_ids(results), ["LAY-13"])

    def test_fc_image_abi_drift_is_rejected(self):
        results = self.layout(fc=self.fc_root(abi=2))
        self.assertEqual(failed_ids(results), ["LAY-14"])

    def test_fc_missing_file_is_rejected_not_skipped(self):
        results = self.layout(fc=str(self.directory / "absent-fc"))
        self.assertIn("LAY-11", failed_ids(results))
        self.assertIn("cannot read", results[10].detail)

    def test_uploader_missing_file_is_rejected_not_skipped(self):
        results = self.layout(uploader=str(self.directory / "absent-uploader"))
        self.assertIn("LAY-15", failed_ids(results))
        self.assertIn("cannot read", results[14].detail)

    def test_uploader_image_origin_drift_is_rejected(self):
        results = self.layout(uploader=self.uploader_root(origin=0xFF2000))
        self.assertEqual(failed_ids(results), ["LAY-15"])

    def test_uploader_max_image_length_drift_is_rejected(self):
        results = self.layout(uploader=self.uploader_root(maximum=0xE500))
        self.assertEqual(failed_ids(results), ["LAY-16"])

    def test_uploader_image_length_floor_drift_is_rejected(self):
        results = self.layout(uploader=self.uploader_root(minimum=0x200))
        self.assertEqual(failed_ids(results), ["LAY-17"])

    def test_uploader_identity_offset_drift_is_rejected(self):
        results = self.layout(uploader=self.uploader_root(offset=0x100))
        self.assertEqual(failed_ids(results), ["LAY-18"])

    def test_uploader_identity_length_drift_is_rejected(self):
        results = self.layout(uploader=self.uploader_root(length=12))
        self.assertEqual(failed_ids(results), ["LAY-19"])

    def test_uploader_image_abi_drift_is_rejected(self):
        results = self.layout(uploader=self.uploader_root(abi=2))
        self.assertEqual(failed_ids(results), ["LAY-20"])


if __name__ == "__main__":
    unittest.main()
