#!/usr/bin/env python3
"""Host tests for verify_boot_profiles.

Every mutation reads the real profile into a temporary file; the repository
projects are never edited.  Synthetic HEX/map fixtures exercise the optional
artifact checks; no Keil build or hardware access happens here.
"""

import os
from pathlib import Path
import re
import tempfile
import unittest

import verify_boot_profiles as vp


BOOTAPP_TEXT = vp._read(vp.BOOTAPP_PROJ)
DIRECTAPP_TEXT = vp._read(vp.DIRECTAPP_PROJ)
LOADER_TEXT = vp._read(vp.LOADER_PROJ)

# Synthetic capacity evidence.  The loader image uses 274 bytes of the
# 20480-byte (0x5000) loader window; the maintenance boundary uses 5011 bytes,
# so the measured boundary alone fits with room to spare.
LOADER_MAP_TEXT = """\
INPUT MODULES INCLUDED:
  .\\Objects\\Bootloader\\START251.obj (?C_START)
  .\\Objects\\Bootloader\\bootloader_main.obj (bootloader_main)
ACTIVE MEMORY CLASSES OF MODULE:  .\\Objects\\Bootloader\\AI8051U_Bootloader (bootloader_main)
FF0000H   FF0002H   000003H   ---    OFFS..   CODE           ?CO?start251?4
FF0003H   FF0102H   000100H   BYTE   INSEG    CODE           ?PR?MAIN?BOOTLOADER_MAIN
FF0103H   FF0109H   000007H   BYTE   UNIT     HCONST         ?HC?BOOTLOADER_MAIN
FF010AH   FF0111H   000008H   BYTE   UNIT     CODE           ?C_C51STARTUP
Program Size: data=8.0 edata+hdata=268 xdata=0 const=7 code=267
"""

BOOTAPP_MAP_TEXT = """\
INPUT MODULES INCLUDED:
  .\\Objects\\BootApp\\START251.obj (?C_START)
  .\\Objects\\BootApp\\escbus.obj (escbus)
FF0000H   FF0002H   000003H   ---    OFFS..   CODE           ?CO?start251?4
FF0003H   FF138AH   001388H   BYTE   INSEG    CODE           ?PR?ESCBUS_FEED?_?ESCBUS
FF138BH   FF1392H   000008H   BYTE   UNIT     CODE           ?C_C51STARTUP
Program Size: data=8.0 edata+hdata=382 xdata=0 const=0 code=5011
"""


def hex_record(record_type, offset, data=b""):
    payload = bytes([len(data), (offset >> 8) & 0xFF, offset & 0xFF, record_type])
    payload += bytes(data)
    checksum = (-sum(payload)) & 0xFF
    return ":" + (payload + bytes([checksum])).hex().upper()


def valid_bootapp_hex():
    """Minimal BootApp HEX: LJMP at FF0000 targets an explicit byte."""
    return "\n".join([
        hex_record(0x04, 0, b"\x00\xFF"),
        hex_record(0x00, 0x0000, b"\x02\x00\x03\x22\x22"),
        hex_record(0x01, 0),
    ]) + "\n"


def vector_map_rows(count=None):
    """The vector-table rows of a linked map, one 8-byte AT.. section per slot."""
    count = vp.BOOTAPP_VECTOR_SLOTS if count is None else count
    return "".join(
        "FF%04XH   FF%04XH   000008H   BYTE   AT..     CODE           "
        "?PR?IV?%d\n" % (3 + 8 * number, 0xA + 8 * number, number)
        for number in range(count))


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
  .\Objects\BootApp\bootapp_vectors.obj (bootapp_vectors)
ACTIVE MEMORY CLASSES OF MODULE:  .\Objects\BootApp\AI8051U_BootApp (?C_START)
MEMORY MAP OF MODULE:
FF0000H   FF0002H   000003H   ---    OFFS..   CODE           ?CO?start251?4
""" + vector_map_rows() + r"""\
FF0200H   FF020FH   000010H   BYTE   AT..     CODE           ?PR?BOOTAPPID
FF0210H   FF0215H   000006H   BYTE   INSEG    CODE           ?PR?MAIN?MAIN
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
            ["BP-%02d" % number for number in range(1, 21)],
        )

    def test_project_checks_include_the_vector_table_source(self):
        results = vp.validate_projects()
        self.assertIn("BP-21", [item.check_id for item in results])

    def test_directapp_check_ids_are_stable(self):
        results = vp.check_directapp_project()
        self.assertEqual(
            [item.check_id for item in results],
            ["DP-%02d" % number for number in range(1, 5)],
        )

    def test_missing_nointvector_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<MiscControls>NOINTVECTOR</MiscControls>",
            "<MiscControls></MiscControls>",
        )
        results = vp.check_bootapp_project(path)
        self.assertTrue(result_failed(results, "BP-05"))

    def test_intvector_reintroduced_in_the_c251_controls_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<MiscControls>NOINTVECTOR</MiscControls>",
            "<MiscControls>NOINTVECTOR INTVECTOR(0x0)</MiscControls>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-05"))

    def test_intvector_on_another_tool_page_is_rejected(self):
        # Any INTVECTOR control in the target, not only the C251 one: with
        # NOINTVECTOR in effect it places nothing, so it would be a lie about
        # who owns the table.
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<MiscControls>DEFINE(ESC_VECTOR_HANDLERS=0)</MiscControls>",
            "<MiscControls>DEFINE(ESC_VECTOR_HANDLERS=0) INTVECTOR(0x1000)"
            "</MiscControls>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-05"))

    def test_missing_handler_switch_on_the_stub_profile_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<MiscControls>DEFINE(ESC_VECTOR_HANDLERS=0)</MiscControls>",
            "<MiscControls></MiscControls>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-20"))

    def test_missing_code_base_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<CodeBaseAddress>0xFF0000</CodeBaseAddress>",
            "<CodeBaseAddress></CodeBaseAddress>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-06"))

    def test_reserve_without_protected_tail_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<ReserveString>0xFFF800-0xFFFFFF</ReserveString>",
            "<ReserveString>0xFFF600-0xFFFFFF</ReserveString>",
        )
        self.assertTrue(result_failed(vp.check_bootapp_project(path), "BP-07"))

    def test_reserve_inside_the_image_window_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<ReserveString>0xFFF800-0xFFFFFF</ReserveString>",
            "<ReserveString>0xFF0000-0xFF4FFF,0xFFF800-0xFFFFFF</ReserveString>",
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
        self.assertIn("CSEG\tAT\t0000H", text)
        path = self.write_text(
            "START251.A51",
            text.replace("CSEG\tAT\t0000H", "CSEG\tAT\t1000H", 1))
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
            "<ReserveString>0xFFF600-0xFFFFFF</ReserveString>",
        )
        self.assertTrue(result_failed(vp.check_directapp_project(path), "DP-04"))


class ArtifactTests(TempFileMixin):
    def write_artifacts(self, hex_text, map_text=VALID_MAP):
        return (self.write_text("image.hex", hex_text),
                self.write_text("image.map", map_text))

    def test_valid_fixture_passes_all_artifact_checks(self):
        results = vp.check_bootapp_artifacts(*self.write_artifacts(valid_bootapp_hex()))
        self.assertEqual([item.check_id for item in results if not item.ok], [])

    def test_map_without_the_vector_table_is_rejected(self):
        map_text = VALID_MAP.replace(vector_map_rows(), "")
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-05"))
        self.assertIn("no ?PR?IV? sections", result("BH-05", results).detail)

    def test_compiler_generated_three_byte_vector_is_rejected(self):
        # The shape the image had before bootapp_vectors.a51: a 3-byte OFFS..
        # entry the C251 compiler placed.  It means NOINTVECTOR was not in
        # effect and the slot is not the table's.
        map_text = VALID_MAP.replace(
            "FF0003H   FF000AH   000008H   BYTE   AT..     CODE           "
            "?PR?IV?0\n",
            "FF0003H   FF0005H   000003H   ---    OFFS..   CODE           "
            "?PR?IV?0\n",
        )
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-05"))
        self.assertIn("BYTE AT..", result("BH-05", results).detail)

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

    def test_hex_over_the_settings_page_is_rejected_by_the_validator(self):
        text = valid_bootapp_hex().replace(
            hex_record(0x01, 0),
            hex_record(0x00, 0xF800, b"\x22") + "\n" + hex_record(0x01, 0),
        )
        results = vp.check_bootapp_artifacts(*self.write_artifacts(text))
        failed = result("BH-01", results)
        self.assertFalse(failed.ok)
        self.assertIn("outside the application window", failed.detail)

    def test_map_section_over_the_settings_page_is_rejected(self):
        map_text = VALID_MAP + (
            "FFF800H   FFF80FH   000010H   BYTE   INSEG    CODE           "
            "?PR?LAST?MAIN\n"
        )
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-03"))
        self.assertTrue(result_failed(results, "BH-04"))

    def test_map_startup_above_origin_is_rejected(self):
        map_text = VALID_MAP.replace("FF0000H   FF0002H", "FF0010H   FF0012H")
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

    def test_map_application_over_settings_page_is_rejected(self):
        map_text = VALID_MAP + (
            "FFF7F0H   FFF800H   000011H   BYTE   INSEG    CODE           "
            "?PR?LAST?MAIN\n"
        )
        results = vp.check_bootapp_artifacts(
            *self.write_artifacts(valid_bootapp_hex(), map_text)
        )
        self.assertTrue(result_failed(results, "BH-04"))

    def test_vector_outside_the_slot_formula_is_rejected(self):
        map_text = VALID_MAP.replace(
            "FF000BH   FF0012H", "FF100BH   FF1012H"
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
        """The real no-flash build uses the local START251 reset at 0xFF0000."""
        results = vp.check_bootapp_artifacts()
        for check_id in ("BH-01", "BH-03", "BH-06", "BH-07", "BH-08"):
            item = result(check_id, results)
            self.assertTrue(item.ok, "%s: %s" % (check_id, item.detail))
        reset = result("BH-06", results)
        self.assertIn("0xFF0000-0xFF0002", reset.detail)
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


class CapacityTests(TempFileMixin):
    """The fixed 4 KiB loader window must stay refused, with measured evidence."""

    def setUp(self):
        super().setUp()
        self.loader_map = self.write_text("loader.map", LOADER_MAP_TEXT)
        self.bootapp_map = self.write_text("bootapp.map", BOOTAPP_MAP_TEXT)

    def capacity(self, loader_map="", bootapp_map="", loader_proj="",
                 bootapp_proj="", header=""):
        return vp.check_loader_capacity(
            loader_proj=loader_proj or vp.LOADER_PROJ,
            loader_map=loader_map or self.loader_map,
            bootapp_proj=bootapp_proj or vp.BOOTAPP_PROJ,
            bootapp_map=bootapp_map or self.bootapp_map,
            header=header or vp.PROTOCOL_HEADER,
        )

    def test_capacity_check_ids_are_stable(self):
        self.assertEqual(
            [item.check_id for item in self.capacity()],
            ["BC-%02d" % number for number in range(1, 9)],
        )

    def test_synthetic_boundary_inside_the_window_is_accepted(self):
        results = self.capacity()
        self.assertEqual([item.check_id for item in results if not item.ok], [])
        verdict = result("BC-08", results).detail
        self.assertTrue(verdict.startswith("FITS:"), verdict)
        self.assertIn("5011 B", verdict)
        self.assertIn("20480 B", verdict)
        self.assertIn("0xFF0000, 0xFF5000)", verdict)
        self.assertIn("used=274 free=20206", result("BC-03", results).detail)

    def test_boundary_larger_than_the_window_fails_the_verdict(self):
        """0x5001 bytes of boundary cannot fit the 0x5000-byte window."""
        large = (BOOTAPP_MAP_TEXT
                 .replace("FF0003H   FF138AH   001388H",
                          "FF0003H   FFA003H   005001H")
                 .replace("const=0 code=5011", "const=0 code=20481"))
        results = self.capacity(bootapp_map=self.write_text("large.map", large))
        verdict = result("BC-08", results)
        self.assertFalse(verdict.ok)
        self.assertTrue(verdict.detail.startswith("OVERFLOW:"), verdict.detail)
        self.assertIn("shortfall", verdict.detail)

    def test_unproven_verdict_when_evidence_is_missing(self):
        missing = str(self.directory / "absent.map")
        results = self.capacity(loader_map=missing, bootapp_map=missing)
        self.assertTrue(result_failed(results, "BC-02"))
        self.assertTrue(result_failed(results, "BC-04"))
        self.assertTrue(result_failed(results, "BC-08"))
        self.assertIn("UNPROVEN", result("BC-08", results).detail)

    def test_loader_section_above_the_window_is_rejected(self):
        text = LOADER_MAP_TEXT.replace(
            "FF010AH   FF0111H   000008H",
            "FF0010H   FF5017H   000008H",
        )
        results = self.capacity(loader_map=self.write_text("high.map", text))
        self.assertTrue(result_failed(results, "BC-03"))
        self.assertIn("inside_window=no", result("BC-03", results).detail)

    def test_loader_program_size_mismatch_is_rejected(self):
        text = LOADER_MAP_TEXT.replace("code=267", "code=999")
        results = self.capacity(loader_map=self.write_text("size.map", text))
        self.assertTrue(result_failed(results, "BC-03"))
        self.assertIn("sections_match_program_size=no",
                      result("BC-03", results).detail)

    def test_loader_map_without_reset_at_origin_is_rejected(self):
        text = LOADER_MAP_TEXT.replace("FF0000H   FF0002H", "FF0004H   FF0006H")
        results = self.capacity(loader_map=self.write_text("reset.map", text))
        self.assertTrue(result_failed(results, "BC-03"))

    def test_boundary_section_outside_the_app_window_is_rejected(self):
        text = BOOTAPP_MAP_TEXT.replace(
            "FF0003H   FF138AH   001388H",
            "FFF7F0H   FFF800H   001388H",
        )
        results = self.capacity(
            bootapp_map=self.write_text("outside.map", text))
        self.assertTrue(result_failed(results, "BC-05"))
        self.assertIn("inside_app_window=no", result("BC-05", results).detail)

    def test_loader_reserve_without_the_window_is_rejected(self):
        path = self.mutate_project(
            LOADER_TEXT,
            "<ReserveString>0xFF5000-0xFFFFFF</ReserveString>",
            "<ReserveString>0xFFF600-0xFFFFFF</ReserveString>",
        )
        results = self.capacity(loader_proj=path)
        self.assertTrue(result_failed(results, "BC-01"))
        self.assertIn("reserve_exact_app_tail=no",
                      result("BC-01", results).detail)

    def test_loader_reserve_swallowing_the_window_is_rejected(self):
        """A reserve that also covers the loader window leaves no window."""
        path = self.mutate_project(
            LOADER_TEXT,
            "<ReserveString>0xFF5000-0xFFFFFF</ReserveString>",
            "<ReserveString>0xFF0000-0xFFFFFF</ReserveString>",
        )
        results = self.capacity(loader_proj=path)
        self.assertTrue(result_failed(results, "BC-01"))
        self.assertIn("reserve_exact_app_tail=no",
                      result("BC-01", results).detail)

    def test_loader_intvector_relocation_is_rejected(self):
        path = self.mutate_project(
            LOADER_TEXT,
            "<MiscControls>CODE</MiscControls>",
            "<MiscControls>CODE INTVECTOR(0x5000)</MiscControls>",
        )
        results = self.capacity(loader_proj=path)
        self.assertTrue(result_failed(results, "BC-01"))
        self.assertIn("no_relocation=no", result("BC-01", results).detail)

    def test_moved_protocol_app_origin_is_rejected(self):
        header = self.write_text(
            "escupdate_protocol.h",
            vp._read(vp.PROTOCOL_HEADER).replace(
                "0x00FF5000ul", "0x00FF2000ul", 1),
        )
        results = self.capacity(header=header)
        self.assertTrue(result_failed(results, "BC-01"))
        self.assertIn("ESCUPDATE_APP_ORIGIN=0xFF2000",
                      result("BC-01", results).detail)

    def test_loader_source_in_the_boundary_is_rejected(self):
        path = self.mutate_project(
            BOOTAPP_TEXT,
            "<FilePath>..\\Bootloader\\Src\\boot_window.c</FilePath>",
            "<FilePath>..\\Bootloader\\Src\\bootloader_iap.c</FilePath>",
        )
        results = self.capacity(bootapp_proj=path)
        self.assertTrue(result_failed(results, "BC-06"))
        self.assertIn("bootloader_iap.c", result("BC-06", results).detail)

    def test_loader_only_object_in_the_boundary_map_is_rejected(self):
        """BC-06 must read the linked object names, not a sliced suffix."""
        clean = result("BC-06", self.capacity())
        self.assertTrue(clean.ok, clean.detail)
        text = BOOTAPP_MAP_TEXT.replace(
            "  .\\Objects\\BootApp\\escbus.obj (escbus)\n",
            "  .\\Objects\\BootApp\\escbus.obj (escbus)\n"
            "  .\\Objects\\BootApp\\bootloader_iap.obj (bootloader_iap)\n",
        )
        self.assertNotEqual(text, BOOTAPP_MAP_TEXT)
        results = self.capacity(bootapp_map=self.write_text("leak.map", text))
        self.assertTrue(result_failed(results, "BC-06"))
        self.assertIn("bootloader_iap.c", result("BC-06", results).detail)

    def test_flash_driver_in_the_loader_profile_is_rejected(self):
        path = self.mutate_project(
            LOADER_TEXT,
            "<FilePath>Src\\boot_window.c</FilePath>",
            "<FilePath>..\\Mcu\\8051u\\Src\\uart.c</FilePath>",
        )
        results = self.capacity(loader_proj=path)
        self.assertTrue(result_failed(results, "BC-07"))
        self.assertIn("uart.c", result("BC-07", results).detail)

    @unittest.skipUnless(
        os.path.isfile(vp.LOADER_MAP) and os.path.isfile(vp.BOOTAPP_MAP),
        "no local no-flash build artifacts",
    )
    def test_repository_artifacts_keep_the_window_arithmetic_consistent(self):
        """The real maps must measure a boundary that fits the adopted window."""
        results = vp.check_loader_capacity()
        self.assertEqual([item.check_id for item in results if not item.ok], [])

        window = int(re.search(r"bytes=(\d+)", result("BC-01", results).detail)
                     .group(1))
        loader_detail = result("BC-03", results).detail
        used = int(re.search(r"used=(\d+)", loader_detail).group(1))
        free = int(re.search(r"free=(-?\d+)", loader_detail).group(1))
        required = int(re.search(r"required=(\d+)",
                                 result("BC-05", results).detail).group(1))
        verdict = result("BC-08", results).detail

        self.assertEqual(window, 0x5000)
        self.assertEqual(free, window - used)
        self.assertLessEqual(required, window)
        self.assertIn("FITS", verdict)
        self.assertIn("%d B to spare" % (window - required), verdict)
        self.assertIn("adopted 0x%06X" % vp.LOADER_APP_ORIGIN, verdict)


# The G6 v2 identity record escupdate_identity_encode(0x00FF0000, 1, ...)
# produces, byte for byte: "ABIR", format 1, reserved 0, image ABI 1, the
# 0x00FF0000 link origin and CRC32/ISO-HDLC 0xF4EEF60D over the first 12 bytes.
IDENTITY_RECORD = bytes([
    0x41, 0x42, 0x49, 0x52,
    0x01, 0x00,
    0x01, 0x00,
    0x00, 0x00, 0xFF, 0x00,
    0x0D, 0xF6, 0xEE, 0xF4,
])

# Section rows of a 0xFF0000-linked application, shaped exactly like the
# measured C251 map (see firmware/BootApp/release/bootapp.map): the local
# START251 reset at the origin, the interrupt entries at APP_ORIGIN + 3 + 8n,
# and the identity record as its own absolute section.
IDENTITY_MAP = """\
INPUT MODULES INCLUDED:
  .\\Objects\\BootApp\\START251.obj (?C_START)
  .\\Objects\\BootApp\\main.obj (main)
FF0000H   FF0002H   000003H   ---    OFFS..   CODE           ?CO?START251?4
FF0003H   FF000AH   000008H   BYTE   INSEG    CODE           ?PR?MAIN?MAIN
FF000BH   FF000DH   000003H   ---    OFFS..   CODE           ?PR?IV?1
FF00A3H   FF00A5H   000003H   ---    OFFS..   CODE           ?PR?IV?20
FF00ABH   FF00ADH   000003H   ---    OFFS..   CODE           ?PR?IV?21
FF0200H   FF020FH   000010H   BYTE   AT..     CODE           ?PR?BOOTAPPID
FF0210H   FF02FFH   0000F0H   BYTE   INSEG    CODE           ?PR?MAIN?MAIN
Program Size: data=26.5 edata+hdata=1223 xdata=497 const=2744 code=23134
"""


def identity_hex(record=IDENTITY_RECORD, identity_offset=0x200):
    """Relocated HEX carrying the reset LJMP and one explicit identity record."""
    return "\n".join([
        hex_record(0x04, 0, b"\x00\xFF"),
        hex_record(0x00, 0x0000, b"\x02\x00\x03"),
        hex_record(0x00, identity_offset, record),
        hex_record(0x01, 0),
    ]) + "\n"


class IdentityRecordTests(TempFileMixin):
    """BH-09..BH-13 must pass a real relocated link and fail every G8/G9 drift."""

    def identity(self, map_text=IDENTITY_MAP, hex_text="", origin=0x00FF0000,
                 **kwargs):
        return vp.check_bh09_identity_record(
            map_text, hex_text or identity_hex(), origin, **kwargs)

    def test_identity_check_ids_are_stable(self):
        self.assertEqual(
            [item.check_id for item in self.identity()],
            ["BH-%02d" % number for number in range(9, 14)],
        )

    def test_relocated_fixture_passes_every_identity_check(self):
        results = self.identity()
        self.assertEqual([item.check_id for item in results if not item.ok], [])
        self.assertIn("0xFF0200-0xFF020F len=16 BYTE AT.. CODE",
                      result("BH-09", results).detail)
        self.assertIn("0xFF0000-0xFF0002", result("BH-10", results).detail)
        self.assertIn("16/16 bytes explicit at 0xFF0200",
                      result("BH-13", results).detail)

    def test_moved_identity_section_is_rejected(self):
        text = IDENTITY_MAP.replace("FF0200H   FF020FH", "FF0300H   FF030FH")
        results = self.identity(map_text=text)
        self.assertTrue(result_failed(results, "BH-09"))
        self.assertIn("0xFF0300-0xFF030F", result("BH-09", results).detail)

    def test_identity_length_is_rejected(self):
        text = (IDENTITY_MAP
                .replace("FF0200H   FF020FH", "FF0200H   FF020EH")
                .replace("000010H   BYTE   AT..", "00000FH   BYTE   AT.."))
        self.assertTrue(result_failed(self.identity(map_text=text), "BH-09"))

    def test_identity_type_byte_is_rejected(self):
        """A section that is not a BYTE record is not an identity record."""
        text = IDENTITY_MAP.replace("000010H   BYTE   AT..",
                                    "000010H   ---    AT..")
        self.assertTrue(result_failed(self.identity(map_text=text), "BH-09"))

    def test_identity_relocation_is_rejected(self):
        """OFFS.. means the linker allocated it; the record must be absolute."""
        text = IDENTITY_MAP.replace("000010H   BYTE   AT..",
                                    "000010H   BYTE   OFFS..")
        self.assertTrue(result_failed(self.identity(map_text=text), "BH-09"))

    def test_identity_class_is_rejected(self):
        text = IDENTITY_MAP.replace("000010H   BYTE   AT..     CODE",
                                    "000010H   BYTE   AT..     HCONST")
        self.assertTrue(result_failed(self.identity(map_text=text), "BH-09"))

    def test_duplicate_identity_section_is_rejected(self):
        text = IDENTITY_MAP + (
            "FF0400H   FF040FH   000010H   BYTE   AT..     CODE           "
            "?PR?BOOTAPPID\n"
        )
        results = self.identity(map_text=text)
        self.assertTrue(result_failed(results, "BH-09"))
        self.assertIn("2 ?PR?BOOTAPPID section(s)",
                      result("BH-09", results).detail)

    def test_missing_identity_section_is_rejected(self):
        text = IDENTITY_MAP.replace(
            "FF0200H   FF020FH   000010H   BYTE   AT..     CODE           "
            "?PR?BOOTAPPID\n", "")
        results = self.identity(map_text=text)
        self.assertTrue(result_failed(results, "BH-09"))
        self.assertIn("0 ?PR?BOOTAPPID section(s)",
                      result("BH-09", results).detail)

    def test_stale_startup_reset_is_rejected(self):
        text = IDENTITY_MAP.replace("FF0000H   FF0002H", "FF4000H   FF4002H", 1)
        results = self.identity(map_text=text)
        self.assertTrue(result_failed(results, "BH-10"))
        self.assertIn("0xFF0000-0xFF0002", result("BH-10", results).detail)

    def test_startup_relocation_is_rejected(self):
        text = IDENTITY_MAP.replace(
            "FF0000H   FF0002H   000003H   ---    OFFS..",
            "FF0000H   FF0002H   000003H   ---    AT..  ")
        self.assertTrue(result_failed(self.identity(map_text=text), "BH-10"))

    def test_warning_l30_is_rejected(self):
        clean = self.identity()
        self.assertTrue(result("BH-11", clean).ok)
        results = self.identity(link_log="*** WARNING L30: SEGMENT TOO LARGE\n")
        self.assertTrue(result_failed(results, "BH-11"))
        self.assertIn("WARNING L30 in link log",
                      result("BH-11", results).detail)

    def test_warning_l30_in_the_map_is_rejected(self):
        text = IDENTITY_MAP + "*** WARNING L30: SEGMENT TOO LARGE\n"
        results = self.identity(map_text=text)
        self.assertTrue(result_failed(results, "BH-11"))
        self.assertIn("WARNING L30 in map", result("BH-11", results).detail)

    def test_overlap_is_rejected(self):
        text = IDENTITY_MAP + (
            "*** OVERLAP ***\n"
            "FF0200H   FF020FH   000010H   BYTE   AT..     CODE           "
            "?PR?BOOTAPPID\n"
        )
        results = self.identity(map_text=text)
        self.assertTrue(result_failed(results, "BH-11"))
        self.assertIn("overlap=yes", result("BH-11", results).detail)

    def test_identity_inside_the_vector_window_is_rejected(self):
        """0xFF0100 sits inside [0xFF0003, 0xFF0103), the interrupt table."""
        text = IDENTITY_MAP.replace("FF0200H   FF020FH", "FF0100H   FF010FH")
        results = self.identity(map_text=text, identity_offset=0x100,
                                hex_text=identity_hex(identity_offset=0x100))
        self.assertTrue(result("BH-09", results).ok,
                        result("BH-09", results).detail)
        self.assertTrue(result_failed(results, "BH-12"))
        self.assertIn("outside=no", result("BH-12", results).detail)

    def test_identity_at_the_settings_page_is_rejected(self):
        text = IDENTITY_MAP.replace("FF0200H   FF020FH", "FFF800H   FFF80FH")
        results = self.identity(map_text=text, identity_offset=0xF800,
                                hex_text=identity_hex(identity_offset=0xF800))
        self.assertTrue(result_failed(results, "BH-12"))
        self.assertIn("below_settings_page=0xFFF800=no",
                      result("BH-12", results).detail)

    def test_missing_explicit_hex_byte_is_rejected(self):
        """A hole filled by the loader at run time is not an image record."""
        text = "\n".join([
            hex_record(0x04, 0, b"\x00\xFF"),
            hex_record(0x00, 0x0000, b"\x02\x00\x03"),
            hex_record(0x00, 0x0200, IDENTITY_RECORD[:8]),
            hex_record(0x00, 0x0209, IDENTITY_RECORD[9:]),
            hex_record(0x01, 0),
        ]) + "\n"
        results = self.identity(hex_text=text)
        self.assertTrue(result_failed(results, "BH-13"))
        self.assertIn("missing 0xFF0208", result("BH-13", results).detail)

    def test_hex_with_a_bad_checksum_is_rejected(self):
        text = identity_hex().replace(
            hex_record(0x00, 0x0200, IDENTITY_RECORD),
            hex_record(0x00, 0x0200, IDENTITY_RECORD)[:-2] + "00",
        )
        results = self.identity(hex_text=text)
        self.assertTrue(result_failed(results, "BH-13"))
        self.assertIn("checksum mismatch", result("BH-13", results).detail)

    def test_stale_app_origin_is_rejected_and_restore_passes(self):
        """The validator's origin is the contract, so a stale value fails."""
        stale = self.identity(origin=0x00FF1000)
        self.assertTrue(result_failed(stale, "BH-09"))
        self.assertTrue(result_failed(stale, "BH-10"))
        self.assertIn("0xFF1200-0xFF120F", result("BH-09", stale).detail)
        restored = self.identity(origin=0x00FF0000)
        self.assertEqual(
            [item.check_id for item in restored if not item.ok], [])

    def test_record_size_disagreeing_with_the_map_row_is_rejected(self):
        """A 12-byte row is not the 16-byte record even at the right address."""
        text = IDENTITY_MAP.replace("FF0200H   FF020FH   000010H",
                                    "FF0200H   FF020BH   000010H")
        results = self.identity(map_text=text, record_size=12)
        self.assertTrue(result_failed(results, "BH-09"))
        self.assertIn("len=12", result("BH-09", results).detail)


# The G6 v2 identity record at 0x00FF0000: "ABIR", format 1, reserved 0,
# image ABI 1, the link origin and CRC32/ISO-HDLC 0xF4EEF60D over the first
# twelve bytes.  Repeated as a literal so a change to the encoder in the
# validator cannot pass its own tests.
G6_IDENTITY_RECORD = bytes([
    0x41, 0x42, 0x49, 0x52,
    0x01, 0x00,
    0x01, 0x00,
    0x00, 0x00, 0xFF, 0x00,
    0x0D, 0xF6, 0xEE, 0xF4,
])
# A byte of ordinary code the slot LJMPs may target; any explicit byte inside
# the application window satisfies BH-14.
VECTOR_TARGET = 0x0300


def handler_address(number):
    """Where the map places the handler section of an enabled vector."""
    return 0x0400 + 0x10 * number


def vector_hex(slots=None, reset=b"\x02\x00\x03",
               record=G6_IDENTITY_RECORD):
    """A HEX with the reset LJMP, every vector slot and the identity record.

    ``slots`` maps a vector number to the eight bytes of its slot, so a test can
    break exactly one.  A slot that is not listed is an LJMP to the address the
    map fixture puts that handler at (an enabled vector) or to a byte of
    ordinary code (every other slot).
    """
    slots = dict(slots or {})
    lines = [
        hex_record(0x04, 0, b"\x00\xFF"),
        hex_record(0x00, 0x0000, reset),
        hex_record(0x00, VECTOR_TARGET, b"\x22"),
        hex_record(0x00, vp.BOOTAPP_IDENTITY_OFFSET, record),
    ]
    for number in sorted(vp.BOOTAPP_ENABLED_VECTOR_HANDLERS):
        lines.append(hex_record(0x00, handler_address(number), b"\x22"))
    for number in range(vp.BOOTAPP_VECTOR_SLOTS):
        data = slots.get(number)
        if data is None:
            target = (handler_address(number)
                      if number in vp.BOOTAPP_ENABLED_VECTOR_HANDLERS
                      else VECTOR_TARGET)
            data = (bytes([vp.LJMP_OPCODE, (target >> 8) & 0xFF,
                           target & 0xFF]) + b"\xFF" * 5)
        lines.append(hex_record(0x00, vp.RESET_LJMP_BYTES + 8 * number, data))
    lines.append(hex_record(0x01, 0))
    return "\n".join(lines) + "\n"


def vector_map(handlers=True):
    """A map with one handler section per enabled vector, and the record."""
    rows = ["INPUT MODULES INCLUDED:",
            "  .\\Objects\\BootApp\\START251.obj (?C_START)"]
    body = ["FF0000H   FF0002H   000003H   ---    OFFS..   CODE           "
            "?CO?start251?4"]
    body += vector_map_rows().rstrip("\n").splitlines()
    if handlers:
        for number, (handler, _what) in sorted(
                vp.BOOTAPP_ENABLED_VECTOR_HANDLERS.items()):
            address = handler_address(number)
            body.append("FF%04XH   FF%04XH   000006H   BYTE   INSEG    CODE"
                        "           ?PR?%s?_?MODULE"
                        % (address, address + 5, handler))
    body.append("FF0200H   FF020FH   000010H   BYTE   AT..     CODE           "
                "?PR?BOOTAPPID")
    return "\n".join(rows + body) + "\n"


class VectorTableTests(TempFileMixin):
    """BH-14..BH-17: every interrupt slot of a linked image is deterministic."""

    def checks(self, text=None, map_text=""):
        return vp.check_vector_table(text if text is not None else vector_hex(),
                                     vp.APP_ORIGIN, map_text)

    def test_repository_identity_record_matches_the_encoder(self):
        self.assertEqual(vp._identity_record_bytes(vp.APP_ORIGIN),
                         G6_IDENTITY_RECORD)

    def test_valid_fixture_passes_every_vector_check(self):
        results = self.checks()
        self.assertEqual([item.check_id for item in results], 
                         ["BH-14", "BH-15", "BH-16", "BH-17"])
        self.assertEqual([item.check_id for item in results if not item.ok], [])

    def test_valid_fixture_with_a_map_passes(self):
        results = self.checks(map_text=vector_map())
        self.assertEqual([item.check_id for item in results if not item.ok], [],
                         result("BH-17", results).detail)

    def test_slot_holding_arbitrary_code_is_rejected(self):
        text = vector_hex({7: b"\x1F" + b"\xFF" * 7})
        results = self.checks(text)
        detail = result("BH-14", results).detail
        self.assertFalse(result("BH-14", results).ok)
        self.assertIn("slot 7 (0xFF003B)", detail)
        self.assertIn("starts with 0x1F", detail)

    def test_slot_missing_from_the_hex_is_rejected(self):
        text = vector_hex()
        line = hex_record(0x00, vp.RESET_LJMP_BYTES + 8 * 5,
                          b"\x02\x03\x00" + b"\xFF" * 5)
        self.assertIn(line, text)
        results = self.checks(text.replace(line, ""))
        self.assertFalse(result("BH-14", results).ok)
        self.assertIn("slot 5 (0xFF002B)", result("BH-14", results).detail)
        self.assertIn("not fully present", result("BH-14", results).detail)

    def test_slot_ljmp_outside_the_image_is_rejected(self):
        text = vector_hex({3: bytes([0x02, 0xF9, 0x00]) + b"\xFF" * 5})
        results = self.checks(text)
        self.assertFalse(result("BH-14", results).ok)
        self.assertIn("slot 3 (0xFF001B)", result("BH-14", results).detail)
        self.assertIn("outside [0xFF0000, 0xFFF800)", 
                      result("BH-14", results).detail)

    def test_slot_ljmp_to_a_hole_is_rejected(self):
        # 0xFF0500 is inside the window but no record writes it, so the slot
        # would jump into an erased byte.
        text = vector_hex({3: bytes([0x02, 0x05, 0x00]) + b"\xFF" * 5})
        results = self.checks(text)
        self.assertFalse(result("BH-14", results).ok)
        self.assertIn("not image data", result("BH-14", results).detail)

    def test_reset_vector_outside_the_image_is_rejected(self):
        results = self.checks(vector_hex(reset=b"\x02\xF9\x00"))
        self.assertFalse(result("BH-15", results).ok)
        self.assertIn("inside_window=no", result("BH-15", results).detail)

    def test_reset_vector_that_is_not_an_ljmp_is_rejected(self):
        results = self.checks(vector_hex(reset=b"\x22\x00\x03"))
        self.assertFalse(result("BH-15", results).ok)
        self.assertIn("entry byte 0xFF0000=0x22",
                      result("BH-15", results).detail)

    def test_changed_identity_record_byte_is_rejected(self):
        record = bytearray(G6_IDENTITY_RECORD)
        record[13] ^= 0x01
        results = self.checks(vector_hex(record=bytes(record)))
        self.assertFalse(result("BH-16", results).ok)
        detail = result("BH-16", results).detail
        self.assertIn("+0x0D", detail)

    def test_identity_record_origin_drift_is_rejected(self):
        record = bytearray(G6_IDENTITY_RECORD)
        record[9] ^= 0x01
        results = self.checks(vector_hex(record=bytes(record)))
        self.assertFalse(result("BH-16", results).ok)
        self.assertIn("+0x09", result("BH-16", results).detail)

    def test_enabled_vector_holding_a_reti_stub_is_rejected(self):
        results = self.checks(vector_hex({4: b"\x32" + b"\xFF" * 7}))
        self.assertFalse(result("BH-17", results).ok)
        detail = result("BH-17", results).detail
        self.assertIn("vector 4", detail)
        self.assertIn("instead of an LJMP", detail)

    def test_enabled_vector_pointing_at_the_wrong_handler_is_rejected(self):
        self.assertTrue(result("BH-17", self.checks(map_text=vector_map())).ok)
        moved = vector_map().replace("FF%04XH   FF%04XH"
                                     % (handler_address(1),
                                        handler_address(1) + 5),
                                     "FF0490H   FF0495H")
        results = self.checks(map_text=moved)
        self.assertFalse(result("BH-17", results).ok)
        self.assertIn("vector 1 (TMR0_ISR) jumps to 0x%06X"
                      % (vp.APP_ORIGIN + handler_address(1)),
                      result("BH-17", results).detail)
        self.assertIn("handler section starts at", 
                      result("BH-17", results).detail)

    def test_enabled_vector_without_a_handler_section_in_the_map_is_rejected(self):
        results = self.checks(map_text=vector_map(handlers=False))
        self.assertFalse(result("BH-17", results).ok)
        self.assertIn("no ?PR?TMR0_ISR?_ section",
                      result("BH-17", results).detail)

    def test_hex_that_does_not_parse_fails_every_vector_check(self):
        results = self.checks("not a hex file\n")
        self.assertEqual([item.check_id for item in results],
                         ["BH-14", "BH-15", "BH-16", "BH-17"])
        self.assertEqual([item.check_id for item in results if item.ok], [])


class VectorTableSourceTests(TempFileMixin):
    """BP-21: the table source owns every slot and stops before the record."""

    def test_repository_vector_table_passes(self):
        self.assertTrue(vp.check_bootapp_vector_table().ok)

    def test_missing_vector_table_is_rejected(self):
        result_ = vp.check_bootapp_vector_table(
            str(self.directory / "absent.a51"))
        self.assertFalse(result_.ok)
        self.assertIn("missing", result_.detail)

    def test_vector_table_with_a_hole_is_rejected(self):
        text = vp._read(vp.BOOTAPP_VECTORS).replace(
            "?PR?IV?5      SEGMENT CODE AT 0FF002BH",
            "?PR?IV?6      SEGMENT CODE AT 0FF002BH")
        path = self.write_text("holes.a51", text)
        self.assertIn("missing=", vp.check_bootapp_vector_table(path).detail)

    def test_vector_table_with_a_moved_slot_is_rejected(self):
        text = vp._read(vp.BOOTAPP_VECTORS).replace(
            "SEGMENT CODE AT 0FF000BH", "SEGMENT CODE AT 0FF000CH")
        path = self.write_text("moved.a51", text)
        detail = vp.check_bootapp_vector_table(path).detail
        self.assertIn("slot 1 at 0xFF000C", detail)

    def test_vector_table_running_over_the_identity_record_is_rejected(self):
        text = vp._read(vp.BOOTAPP_VECTORS).replace(
            "BOOTAPP_VECTOR_TAIL SEGMENT CODE AT 0FF01FBH",
            "?PR?IV?63     SEGMENT CODE AT 0FF01FBH")
        path = self.write_text("toobig.a51", text)
        detail = vp.check_bootapp_vector_table(path).detail
        self.assertIn("extra=[63]", detail)


def result(check_id, results):
    for item in results:
        if item.check_id == check_id:
            return item
    raise AssertionError("missing check %s" % check_id)


def result_failed(results, check_id):
    return not result(check_id, results).ok


if __name__ == "__main__":
    unittest.main()