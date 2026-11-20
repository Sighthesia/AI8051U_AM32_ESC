#!/usr/bin/env python3
"""Host tests for verify_boot_profiles.

Every mutation reads the real profile into a temporary file; the repository
projects are never edited.  Synthetic HEX/map fixtures exercise the optional
artifact checks; no Keil build or hardware access happens here.
"""

import os
from pathlib import Path
import tempfile
import unittest

import verify_boot_profiles as vp


BOOTAPP_TEXT = vp._read(vp.BOOTAPP_PROJ)
DIRECTAPP_TEXT = vp._read(vp.DIRECTAPP_PROJ)


def hex_record(record_type, offset, data=b""):
    payload = bytes([len(data), (offset >> 8) & 0xFF, offset & 0xFF, record_type])
    payload += bytes(data)
    checksum = (-sum(payload)) & 0xFF
    return ":" + (payload + bytes([checksum])).hex().upper()


def valid_bootapp_hex():
    """Minimal BootApp HEX: LJMP at FF1000 targets an explicit byte."""
    return "\n".join([
        hex_record(0x04, 0, b"\x00\xFF"),
        hex_record(0x00, 0x1000, b"\x02\x10\x03\x22\x22"),
        hex_record(0x01, 0),
    ]) + "\n"


VALID_MAP = r"""\
INPUT MODULES INCLUDED:
  .\Objects\BootApp\START251.obj (?C_START)
  .\Objects\BootApp\bootapp_main.obj (bootapp_main)
  .\Objects\BootApp\bootapp_maintenance.obj (bootapp_maintenance)
  .\Objects\BootApp\escbus.obj (escbus)
  .\Objects\BootApp\escupdate_protocol.obj (escupdate_protocol)
  .\Objects\BootApp\escupdate_maint.obj (escupdate_maint)
  .\Objects\BootApp\escupdate_maint_adapter.obj (escupdate_maint_adapter)
  .\Objects\BootApp\boot_window.obj (boot_window)
ACTIVE MEMORY CLASSES OF MODULE:  .\Objects\BootApp\AI8051U_BootApp (?C_START)
MEMORY MAP OF MODULE:
FF1000H   FF1002H   000003H   ---    OFFS..   CODE           ?CO?start251?4
FF1003H   FF100AH   000008H   BYTE   INSEG    CODE           ?PR?MAIN?MAIN
FF100BH   FF100DH   000003H   ---    OFFS..   CODE           ?PR?IV?1
"""


class TempFileMixin(unittest.TestCase):
    def setUp(self):
        self._directory = tempfile.TemporaryDirectory()
        self.addCleanup(self._directory.cleanup)
        self.directory = Path(self._directory.name)

    def write_text(self, name, text):
        path = self.directory / name
        path.write_text(text, encoding="utf-8")
        return str(path)

    def mutate_project(self, source, old, new):
        self.assertIn(old, source)
        return self.write_text("mutated.uvproj", source.replace(old, new, 1))


class StaticProfileTests(TempFileMixin):
    def test_repository_profiles_pass_static_checks(self):
        results = vp.validate_projects()
        failures = [item for item in results if not item.ok]
        self.assertEqual(failures, [], [item.check_id for item in failures])

    def test_bootapp_check_ids_are_stable(self):
        results = vp.check_bootapp_project()
        self.assertEqual(
            [item.check_id for item in results],
            ["BP-%02d" % number for number in range(1, 20)],
        )

    def test_directapp_check_ids_are_stable(self):
        results = vp.check_directapp_project()
        self.assertEqual(
            [item.check_id for item in results],
            ["DP-%02d" % number for number in range(1, 5)],
        )

    def test_missing_intvector_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<MiscControls>INTVECTOR(0x1000)</MiscControls>",
            "<MiscControls></MiscControls>",
        )
        results = vp.check_bootapp_project(path)
        self.assertTrue(result_failed(results, "BP-05"))

    def test_wrong_intvector_offset_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "INTVECTOR(0x1000)",
            "INTVECTOR(0x0800)",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-05"))

    def test_missing_code_base_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<CodeBaseAddress>0xFF1000</CodeBaseAddress>",
            "<CodeBaseAddress></CodeBaseAddress>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-06"))

    def test_reserve_without_protected_tail_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<ReserveString>0xFF0000-0xFF0FFF,0xFFF600-0xFFFFFF</ReserveString>",
            "<ReserveString>0xFF0000-0xFF0FFF</ReserveString>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-07"))

    def test_reserve_without_bootloader_gap_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<ReserveString>0xFF0000-0xFF0FFF,0xFFF600-0xFFFFFF</ReserveString>",
            "<ReserveString>0xFFF600-0xFFFFFF</ReserveString>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-07"))

    def test_wrong_output_directory_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<OutputDirectory>.\\Objects\\BootApp\\</OutputDirectory>",
            "<OutputDirectory>.\\Objects\\</OutputDirectory>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-08"))

    def test_wrong_listing_directory_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<ListingPath>.\\Listings\\BootApp\\</ListingPath>",
            "<ListingPath>.\\Listings\\</ListingPath>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-08"))

    def test_directapp_motor_source_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<FilePath>Src\\bootapp_main.c</FilePath>",
            "<FilePath>..\\Src\\main.c</FilePath>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-10"))

    def test_missing_maintenance_source_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<FilePath>..\\Bootloader\\Src\\boot_window.c</FilePath>",
            "<FilePath>..\\Bootloader\\Src\\boot_window_missing.c</FilePath>",
        )
        results = vp.check_bootapp_project(path)
        self.assertTrue(result_failed(results, "BP-09"))
        self.assertTrue(result_failed(results, "BP-10"))

    def test_bench_define_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<Define>ESC_BUS_ENABLED=1</Define>",
            "<Define>ESC_BUS_ENABLED=1,DIRECT_APP_BENCH_RUN=1</Define>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-16"))

    def test_motor_acknowledgement_define_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<Define>ESC_BUS_ENABLED=1</Define>",
            "<Define>ESC_BUS_ENABLED=1,DIRECT_APP_MOTOR_ENABLE_ACK=1</Define>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-16"))

    def test_compact_ctrl_define_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<Define>ESC_BUS_ENABLED=1</Define>",
            "<Define>ESC_BUS_ENABLED=1,ESC_BUS_COMPACT_CTRL=1</Define>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-16"))

    def test_missing_bootloader_include_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<IncludePath>..\\Inc;..\\BootApp\\Inc;..\\Bootloader\\Inc;"
            "..\\Mcu\\8051u\\Inc;..\\AM32Core\\compat</IncludePath>",
            "<IncludePath>..\\Inc;..\\BootApp\\Inc;..\\Mcu\\8051u\\Inc;"
            "..\\AM32Core\\compat</IncludePath>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-17"))

    def test_uart_source_mix_in_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<FilePath>..\\Src\\escbus.c</FilePath>",
            "<FilePath>..\\Mcu\\8051u\\Src\\uart.c</FilePath>",
        )
        results = vp.check_bootapp_project(path)
        self.assertTrue(result_failed(results, "BP-10"))
        self.assertTrue(result_failed(results, "BP-18"))

    def test_iap_source_mix_in_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<FilePath>..\\Src\\escbus.c</FilePath>",
            "<FilePath>..\\Mcu\\8051u\\Src\\eeprom.c</FilePath>",
        )
        results = vp.check_bootapp_project(path)
        self.assertTrue(result_failed(results, "BP-10"))
        self.assertTrue(result_failed(results, "BP-18"))

    def test_host_loader_transaction_mix_in_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<FilePath>Src\\bootapp_main.c</FilePath>",
            "<FilePath>..\\..\\tools\\escupdate\\loader_transaction.c</FilePath>",
        )
        results = vp.check_bootapp_project(path)
        self.assertTrue(result_failed(results, "BP-19"))

    def test_host_iap_model_mix_in_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<FilePath>Src\\bootapp_main.c</FilePath>",
            "<FilePath>..\\..\\tools\\escupdate\\iap_model.c</FilePath>",
        )
        results = vp.check_bootapp_project(path)
        self.assertTrue(result_failed(results, "BP-19"))

    def test_after_make_user_program_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            """          <AfterMake>
            <RunUserProg1>0</RunUserProg1>""",
            """          <AfterMake>
            <RunUserProg1>1</RunUserProg1>""",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-11"))

    def test_external_flash_tool_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<UseExternalTool>0</UseExternalTool>",
            "<UseExternalTool>1</UseExternalTool>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-12"))

    def test_target_debug_hardware_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<UseTarget>0</UseTarget>",
            "<UseTarget>1</UseTarget>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-13"))

    def test_flash_before_debugging_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<UpdateFlashBeforeDebugging>0</UpdateFlashBeforeDebugging>",
            "<UpdateFlashBeforeDebugging>1</UpdateFlashBeforeDebugging>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-13"))

    def test_missing_local_startup_entry_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<FilePath>START251.A51</FilePath>",
            "<FilePath>START251_MISSING.A51</FilePath>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-14"))

    def test_wrong_local_startup_file_type_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<FileType>2</FileType>",
            "<FileType>1</FileType>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-14"))

    def test_stale_reset_segment_is_rejected(self):
        text = vp._read(vp.BOOTAPP_STARTUP)
        self.assertIn("CSEG\tAT\t1000H", text)
        path = self.write_text("START251.A51",
                               text.replace("CSEG\tAT\t1000H", "CSEG\tAT\t0", 1))
        results = vp.check_bootapp_project(startup_path=path)
        self.assertTrue(result_failed(results, "BP-15"))

    def test_missing_local_startup_source_is_rejected(self):
        results = vp.check_bootapp_project(
            startup_path=str(self.directory / "absent.A51"))
        self.assertTrue(result_failed(results, "BP-15"))

    def test_directapp_intvector_is_rejected(self):
        path = self.mutate_project(
            DIRECTAPP_TEXT,
            "<MiscControls></MiscControls>",
            "<MiscControls>INTVECTOR(0x1000)</MiscControls>",
        )
        self.assertTrue(result_failed(vp.check_directapp_project(path), "DP-03"))

    def test_directapp_reserve_change_is_rejected(self):
        path = self.mutate_project(
            DIRECTAPP_TEXT,
            "<ReserveString>0xFFF800-0xFFFFFF</ReserveString>",
            "<ReserveString>0xFF0000-0xFF0FFF,0xFFF600-0xFFFFFF</ReserveString>",
        )
        self.assertTrue(result_failed(vp.check_directapp_project(path), "DP-04"))


class ArtifactTests(TempFileMixin):
    def write_artifacts(self, hex_text, map_text=VALID_MAP):
        return (self.write_text("image.hex", hex_text),
                self.write_text("image.map", map_text))

    def test_valid_fixture_passes_all_artifact_checks(self):
        results = vp.check_bootapp_artifacts(*self.write_artifacts(valid_bootapp_hex()))
        self.assertEqual([item.check_id for item in results if not item.ok], [])

    def test_map_without_interrupt_handler_passes(self):
        map_text = VALID_MAP.replace(
            "FF100BH   FF100DH   000003H   ---    OFFS..   CODE           ?PR?IV?1\n",
            "",
        )
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertEqual([item.check_id for item in results if not item.ok], [])
        self.assertIn("no ?PR?IV? sections", result("BH-05", results).detail)

    def test_map_with_motor_object_is_rejected(self):
        map_text = VALID_MAP.replace(
            "  .\\Objects\\BootApp\\escbus.obj (escbus)\n",
            "  .\\Objects\\BootApp\\escbus.obj (escbus)\n"
            "  .\\Objects\\BootApp\\main.obj (main)\n",
        )
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-08"))

    def test_map_without_maintenance_object_is_rejected(self):
        map_text = VALID_MAP.replace(
            "  .\\Objects\\BootApp\\boot_window.obj (boot_window)\n",
            "",
        )
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-08"))

    def test_hex_below_app_origin_is_rejected_by_existing_validator(self):
        text = valid_bootapp_hex().replace(
            hex_record(0x00, 0x1000, b"\x02\x10\x03\x22\x22"),
            hex_record(0x00, 0x0F00, b"\x02\x10\x03\x22\x22"),
        )
        results = vp.check_bootapp_artifacts(*self.write_artifacts(text))
        failed = result("BH-01", results)
        self.assertFalse(failed.ok)
        self.assertIn("outside the BootApp window", failed.detail)

    def test_map_startup_below_origin_is_rejected(self):
        map_text = VALID_MAP.replace("FF1000H   FF1002H", "FF0000H   FF0002H")
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-03"))
        self.assertTrue(result_failed(results, "BH-06"))

    def test_map_startup_above_origin_is_rejected(self):
        map_text = VALID_MAP.replace("FF1000H   FF1002H", "FF1010H   FF1012H")
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-06"))

    def test_map_library_startup_is_rejected(self):
        map_text = VALID_MAP.replace(
            "START251.obj (?C_START)", "C2SXS.LIB (?C_START)"
        )
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-07"))

    def test_map_application_over_manifest_page_is_rejected(self):
        map_text = VALID_MAP + (
            "FFF5F0H   FFF600H   000011H   BYTE   INSEG    CODE           ?PR?LAST?MAIN\n"
        )
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-04"))

    def test_vector_outside_intvector_formula_is_rejected(self):
        map_text = VALID_MAP.replace(
            "FF100BH   FF100DH", "FF200BH   FF200DH"
        )
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-05"))

    @unittest.skipUnless(
        os.path.isfile(vp.BOOTAPP_HEX),
        "no local no-flash BootApp build artifact",
    )
    def test_repository_build_places_reset_at_app_origin(self):
        """The real no-flash build uses the local START251 reset at 0xFF1000."""
        results = vp.check_bootapp_artifacts()
        for check_id in ("BH-01", "BH-03", "BH-06", "BH-07", "BH-08"):
            item = result(check_id, results)
            self.assertTrue(item.ok, "%s: %s" % (check_id, item.detail))
        reset = result("BH-06", results)
        self.assertIn("0xFF1000-0xFF1002", reset.detail)
        self.assertIn("?CO?START251?4", reset.detail)
        modules = result("BH-07", results)
        self.assertIn("local=yes", modules.detail)
        self.assertIn("library=no", modules.detail)
        objects = result("BH-08", results)
        self.assertIn("bootapp_maintenance", objects.detail)

    def test_missing_artifacts_are_reported_not_skipped(self):
        missing = str(self.directory / "absent.hex")
        missing_map = str(self.directory / "absent.map")
        results = vp.check_bootapp_artifacts(missing, missing_map)
        self.assertTrue(result_failed(results, "BH-01"))
        self.assertTrue(result_failed(results, "BH-02"))


def result(check_id, results):
    for item in results:
        if item.check_id == check_id:
            return item
    raise AssertionError("missing check %s" % check_id)


def result_failed(results, check_id):
    return not result(check_id, results).ok


if __name__ == "__main__":
    unittest.main()
