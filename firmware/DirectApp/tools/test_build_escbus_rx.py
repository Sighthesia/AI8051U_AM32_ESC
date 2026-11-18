#!/usr/bin/env python3
"""Host tests for the fixed ESC Bus compact-node build routes.

The builder is the only place the six node identities exist as data, so these
tests restate the physical mapping independently instead of reading
NODE_ROUTES back to itself: if the table is reordered, the test fails even
though the builder still agrees with itself.
"""
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import sys
import tempfile
import unittest
from unittest import mock

TOOLS = Path(__file__).resolve().parent
PROJ_DIR = TOOLS.parent
sys.path.insert(0, str(TOOLS))
spec = importlib.util.spec_from_file_location("build_escbus_rx",
                                              TOOLS / "build_escbus_rx.py")
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)

# HEXA X design doc, "现有软件映射": node n drives pictured motor n.
EXPECTED_NODES = {
    1: ("B", "CW"),
    2: ("E", "CCW"),
    3: ("F", "CW"),
    4: ("C", "CCW"),
    5: ("A", "CCW"),
    6: ("D", "CW"),
}

LEGACY_ROUTES = ("--pin16", "--pin16-v2", "--pin16-v3-compact", "--pin17")


def patch_build_env(temp):
    """Patch everything that would touch the Keil project or the archive root."""
    return (
        mock.patch.object(builder.variants, "OUTROOT", temp),
        mock.patch.object(builder.variants, "read_defines", return_value="ORIGINAL_DEFINES"),
        mock.patch.object(builder.variants, "set_defines"),
        mock.patch.object(builder.variants, "write_manifest"),
    )


class NodeRouteTableTest(unittest.TestCase):
    def test_all_six_routes_have_fixed_identity_and_physical_mapping(self):
        for node, (arm, spin) in EXPECTED_NODES.items():
            with self.subTest(node=node):
                name, defines, description = builder.node_route(node)
                self.assertEqual(name, "escbus_p16_node%d_compact" % node)
                self.assertIn("Node %d -> motor %d" % (node, node), description)
                self.assertIn("arm " + arm, description)
                self.assertIn(spin, description)

    def test_every_node_route_is_compact_only_and_sets_its_own_address(self):
        for node in EXPECTED_NODES:
            with self.subTest(node=node):
                _, defines, _ = builder.node_route(node)
                fields = defines.split(",")
                self.assertEqual(
                    sorted(fields),
                    sorted(["ESC_BUS_P16_RX=1", "ESC_BUS_COMPACT_CTRL=1",
                            "ESC_BUS_NODE_ADDRESS=%d" % node]))
                # One address, and no legacy P1.7 route or dual-format parser.
                self.assertEqual(defines.count("ESC_BUS_NODE_ADDRESS="), 1)
                self.assertNotIn("ESC_BUS_P17_RX_EXPERIMENT", defines)
                self.assertNotIn("ESC_BUS_ENABLED", defines)

    def test_node_names_and_defines_are_pairwise_distinct(self):
        names = [builder.node_route(node)[0] for node in EXPECTED_NODES]
        defines = [builder.node_route(node)[1] for node in EXPECTED_NODES]
        self.assertEqual(len(set(names)), 6)
        self.assertEqual(len(set(defines)), 6)

    def test_invalid_node_addresses_are_rejected(self):
        for node in (0, 7, -1, "1"):
            with self.subTest(node=node), self.assertRaises(ValueError):
                builder.node_route(node)


class LegacyRouteTest(unittest.TestCase):
    def test_compact_alias_is_the_node_one_route(self):
        name, defines, description = builder.ROUTES["pin16-v3-compact"]
        self.assertEqual(name, "escbus_p16_rx_v3_compact")
        self.assertIn("fixed Node 1 / motor 1", description)
        node_name, node_defines, _ = builder.node_route(1)
        self.assertEqual(defines + ",ESC_BUS_NODE_ADDRESS=1", node_defines)
        self.assertEqual(node_name, "escbus_p16_node1_compact")

    def test_legacy_routes_rely_on_the_targets_header_node_one_default(self):
        header = (PROJ_DIR.parent / "Inc/targets.h").read_text()
        m = re.search(r"#define\s+ESC_BUS_NODE_ADDRESS\s+(\d+)", header)
        self.assertIsNotNone(m, "ESC_BUS_NODE_ADDRESS default not found in targets.h")
        self.assertEqual(m.group(1), "1")
        for route, (_, defines, _) in builder.ROUTES.items():
            with self.subTest(route=route):
                # No legacy route may pin an address; the default is node 1.
                self.assertNotIn("ESC_BUS_NODE_ADDRESS=", defines)


class RouteSelectionTest(unittest.TestCase):
    def test_ambiguous_route_selection_is_rejected(self):
        for argv in (["--node1", "--node2"], ["--node1", "--pin16"],
                     ["--pin16", "--pin17"], ["--pin16", "--pin16"],
                     ["--node6", "--pin16-v3-compact"]):
            with self.subTest(argv=argv):
                self.assertEqual(builder.main(argv), 2)

    def test_out_of_range_and_unknown_options_exit_two(self):
        for option in ("--node0", "--node7", "--node-1", "--node01", "--node",
                       "--pin18"):
            with self.subTest(option=option):
                self.assertEqual(builder.main([option]), 2)


class NodeArchiveImmutabilityTest(unittest.TestCase):
    def test_existing_node_path_is_refused_even_when_empty(self):
        with tempfile.TemporaryDirectory() as temp:
            destination = Path(temp) / "escbus_p16_node3_compact"
            destination.mkdir()
            patches = patch_build_env(temp)
            with patches[0], patches[1], patches[2], patches[3], \
                    mock.patch.object(builder.variants, "build") as build:
                self.assertEqual(builder.main(["--node3"]), 1)
                build.assert_not_called()
            self.assertEqual(list(destination.iterdir()), [])

    def test_existing_node_path_is_refused_with_force_archive(self):
        with tempfile.TemporaryDirectory() as temp:
            destination = Path(temp) / "escbus_p16_node5_compact"
            destination.mkdir()
            (destination / "AI8051U_BenchRun_escbus_p16_node5_compact.hex").write_text("x")
            patches = patch_build_env(temp)
            with patches[0], patches[1], patches[2], patches[3], \
                    mock.patch.object(builder.variants, "build") as build:
                code = builder.main(["--node5",
                                     "--force-archive=escbus_p16_node5_compact"])
                self.assertEqual(code, 1)
                build.assert_not_called()
            # The archived bytes are still there, untouched.
            self.assertEqual(
                (destination / "AI8051U_BenchRun_escbus_p16_node5_compact.hex").read_text(),
                "x")

    def test_legacy_archive_still_obeys_force_archive(self):
        with tempfile.TemporaryDirectory() as temp:
            name = "escbus_p16_rx_v3_compact"
            destination = Path(temp) / name
            destination.mkdir()
            (destination / ("AI8051U_BenchRun_" + name + ".hex")).write_text("x")
            patches = patch_build_env(temp)
            with patches[0], patches[1], patches[2], patches[3], \
                    mock.patch.object(builder.variants, "build",
                                      return_value=False) as build:
                self.assertEqual(builder.main(["--pin16-v3-compact"]), 1)
                build.assert_not_called()
                self.assertEqual(
                    builder.main(["--pin16-v3-compact",
                                  "--force-archive=" + name]), 1)
                build.assert_called_once()


class BuildInvocationTest(unittest.TestCase):
    def test_node_define_string_reaches_the_build_and_defines_are_restored(self):
        with tempfile.TemporaryDirectory() as temp:
            patches = patch_build_env(temp)
            with patches[0], patches[1], patches[2] as set_defines, patches[3], \
                    mock.patch.object(builder.variants, "build",
                                      return_value=False) as build:
                self.assertEqual(builder.main(["--node4"]), 1)
            set_defines.assert_called_once_with("ORIGINAL_DEFINES")
            name, extra, description = build.call_args[0]
            self.assertEqual(name, "escbus_p16_node4_compact")
            self.assertEqual(
                extra,
                "ESC_BUS_ENABLED=1,ESC_BUS_P16_RX=1,ESC_BUS_COMPACT_CTRL=1,"
                "ESC_BUS_NODE_ADDRESS=4")
            self.assertIn("Node 4 -> motor 4", description)

    def test_provenance_records_the_built_node_address_and_hex_hash(self):
        with tempfile.TemporaryDirectory() as temp:
            name, extra, _ = builder.node_route(2)

            def fake_build(variant, defines, description, *args, **kwargs):
                out = Path(temp) / variant
                out.mkdir(parents=True)
                (out / ("AI8051U_BenchRun_" + variant + ".hex")).write_bytes(b":node2\r\n")
                return True

            patches = patch_build_env(temp)
            with patches[0], patches[1], patches[2], patches[3], \
                    mock.patch.object(builder.variants, "build", side_effect=fake_build):
                self.assertEqual(builder.main(["--node2"]), 0)
            destination = Path(temp) / name
            provenance = json.loads((destination / "provenance.json").read_text())
            digest = hashlib.sha256(b":node2\r\n").hexdigest()
            self.assertEqual(provenance["variant"], name)
            self.assertEqual(provenance["sha256"], digest)
            self.assertEqual(provenance["defines"],
                             builder.variants.BASE + ",ESC_BUS_ENABLED=1," + extra)
            self.assertIn("ESC_BUS_NODE_ADDRESS=2", provenance["defines"])
            self.assertEqual(provenance["hardware_verified"], False)
            self.assertEqual(provenance["flashed"], False)
            self.assertEqual((destination / "SHA256SUMS").read_text(),
                             digest + "  AI8051U_BenchRun_" + name + ".hex\n")
            self.assertIn("firmware/Inc/escbus.h", provenance["source_files_sha256"])


if __name__ == "__main__":
    unittest.main()
