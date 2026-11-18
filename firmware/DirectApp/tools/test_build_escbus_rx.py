#!/usr/bin/env python3
"""Host tests for fixed ESC Bus compact-node build identities."""
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
spec = importlib.util.spec_from_file_location("build_escbus_rx", TOOLS / "build_escbus_rx.py")
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)


class EscBusNodeRouteTest(unittest.TestCase):
    def test_all_six_routes_have_fixed_identity_and_physical_mapping(self):
        expected = {
            1: ("B", "CW"),
            2: ("E", "CCW"),
            3: ("F", "CW"),
            4: ("C", "CCW"),
            5: ("A", "CCW"),
            6: ("D", "CW"),
        }
        for node, (arm, spin) in expected.items():
            with self.subTest(node=node):
                name, defines, description = builder.node_route(node)
                self.assertEqual(name, "escbus_p16_node%d_compact" % node)
                self.assertIn("ESC_BUS_NODE_ADDRESS=%d" % node, defines)
                self.assertEqual(defines.count("ESC_BUS_NODE_ADDRESS="), 1)
                self.assertIn("ESC_BUS_P16_RX=1", defines)
                self.assertIn("ESC_BUS_COMPACT_CTRL=1", defines)
                self.assertIn("Node %d -> motor %d" % (node, node), description)
                self.assertIn("arm " + arm, description)
                self.assertIn(spin, description)

    def test_invalid_node_addresses_are_rejected(self):
        for node in (0, 7, -1, "1"):
            with self.subTest(node=node), self.assertRaises(ValueError):
                builder.node_route(node)
        for option in ("--node0", "--node7", "--node01", "--node-1"):
            with self.subTest(option=option):
                self.assertEqual(builder.main([option]), 2)

    def test_node_images_refuse_existing_paths_even_with_force_option(self):
        with tempfile.TemporaryDirectory() as temp:
            destination = Path(temp) / "escbus_p16_node1_compact"
            destination.mkdir()
            with mock.patch.object(builder.variants, "OUTROOT", temp), \
                    mock.patch.object(builder.variants, "build") as build:
                self.assertEqual(builder.main(["--node1", "--force-archive=escbus_p16_node1_compact"]), 1)
                build.assert_not_called()

    def test_legacy_compact_alias_remains_fixed_node_one(self):
        name, defines, description = builder.ROUTES["pin16-v3-compact"]
        self.assertEqual(name, "escbus_p16_rx_v3_compact")
        self.assertIn("ESC_BUS_COMPACT_CTRL=1", defines)
        self.assertNotIn("ESC_BUS_NODE_ADDRESS=", defines)
        self.assertIn("fixed Node 1 / motor 1", description)
        self.assertEqual(builder.main(["--pin16-v3-compact"]), 1)

    def test_ambiguous_route_selection_is_rejected(self):
        self.assertEqual(builder.main(["--node1", "--node2"]), 2)
        self.assertEqual(builder.main(["--node1", "--pin16"]), 2)


if __name__ == "__main__":
    unittest.main()
