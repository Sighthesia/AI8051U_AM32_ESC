#!/usr/bin/env python3
"""Build and run the ESC bus receive-path tests on the host.

The tests compile `firmware/Src/escbus.c` itself - not a copy - so a bug in the
product code cannot hide behind a lookalike in the test tree.

ESC_BUS_HOST_TEST swaps the 8051 headers for real <stdint.h>. That is the only
difference between the two builds; no `#ifdef` exists inside the parser.

Usage:
    python3 tools/escbus/run_host_tests.py            # build + run
    python3 tools/escbus/run_host_tests.py --keep     # leave the binary behind
    python3 tools/escbus/run_host_tests.py --strict   # -std=c90 -pedantic

Exit code 0 on success, 1 on build failure or a failing assertion.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

TEST_C = os.path.join(HERE, "test_escbus.c")
SRC_C = os.path.join(REPO, "firmware", "Src", "escbus.c")
SRC_TX_C = os.path.join(REPO, "firmware", "Src", "escbus_tx.c")
INC = os.path.join(REPO, "firmware", "Inc")

# -std=c90 mirrors Keil C251's language level closely enough to catch C99-isms
# (declarations after statements, // in odd places, compound literals).
# -Wall -Wextra catch the arithmetic bugs that matter on an 8/16-bit target.
BASE_FLAGS = [
    "-std=c90",
    "-pedantic",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-Wconversion",
    "-Wno-sign-conversion",
    "-DESCBUS_HOST_TEST",
]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--keep", action="store_true",
                        help="keep the built binary in the repo")
    parser.add_argument("--strict", action="store_true",
                        help="add -Wcast-align etc (may trip on gcc itself)")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    args = parser.parse_args()

    for path in (TEST_C, SRC_C, SRC_TX_C):
        if not os.path.isfile(path):
            print("missing source: %s" % path)
            return 1

    if args.keep:
        out = os.path.join(HERE, "test_escbus")
    else:
        handle, out = tempfile.mkstemp(prefix="escbus_test_")
        os.close(handle)

    # The frame corpus comes from the shared generator, not from a copy here:
    # the flight-controller encoder asserts the same bytes this parser decodes.
    gen_dir = tempfile.mkdtemp(prefix="escbus_vectors_")
    gen_header = os.path.join(gen_dir, "escbus_generated_vectors.h")
    with open(gen_header, "wb") as handle:
        subprocess.run([sys.executable, os.path.join(HERE, "gen_vectors.py"), "--emit-c"],
                       check=True, stdout=handle)

    cmd = [args.cc] + BASE_FLAGS
    if args.strict:
        cmd += ["-Wcast-align=strict", "-Wshadow", "-Wstrict-prototypes"]
    cmd += ["-I", INC, "-I", gen_dir, "-o", out, TEST_C, SRC_C, SRC_TX_C]

    print(" ".join(cmd))
    result = subprocess.run(cmd)
    if result.returncode != 0:
        print("\nbuild failed")
        return 1

    print()
    run = subprocess.run([out])
    if not args.keep:
        try:
            os.unlink(out)
        except OSError:
            pass
    shutil.rmtree(gen_dir, ignore_errors=True)
    if run.returncode != 0:
        return run.returncode

    # Exercise the same SPSC queue that the opt-in UART ISR uses.
    with tempfile.TemporaryDirectory(prefix="escbus_ring_") as temp:
        ring_out = os.path.join(temp, "test_ring")
        ring_cmd = [args.cc] + BASE_FLAGS + [
            "-I", INC, "-o", ring_out, os.path.join(HERE, "test_ring.c")]
        built = subprocess.run(ring_cmd)
        if built.returncode != 0:
            return built.returncode
        ring_result = subprocess.run([ring_out])
        if ring_result.returncode:
            return ring_result.returncode
    for name in ("test_motor_state.py", "test_release_settings.py"):
        status = subprocess.run([sys.executable, os.path.join(HERE, name)]).returncode
        if status:
            return status
    return 0


if __name__ == "__main__":
    sys.exit(main())
