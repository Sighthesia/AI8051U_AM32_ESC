#!/usr/bin/env python3
"""Build and run the pure update and host IAP-model tests.

The tests compile ``firmware/Src/escupdate_protocol.c`` itself, not a copy, so
the product state machine and manifest serializer are what is exercised.  The
maint-gate tests add ``firmware/Src/escupdate_maint.c``, the pure
maintenance-mode policy that sits between decoded requests and that session.
The adapter tests add ``firmware/Src/escupdate_maint_adapter.c`` and the real
legacy-frame decoders in ``firmware/Src/escbus.c``; the adapter is fed
pre-decoded ``escbus_frame_t`` values and never opens a UART.
The IAP tests additionally compile ``tools/escupdate/iap_model.c``, a host-only
RAM flash model; it never enters a firmware target.  The startup-window tests
compile ``firmware/Bootloader/Src/boot_window.c`` directly and use the IAP
model only as a fixture for read bytes; the firmware policy has no model
dependency.  The bootloader validation tests compile
``firmware/Bootloader/Src/bootloader_validation.c`` for its pure timer and
read-range helpers only; BOOTLOADER_HOST_TEST removes the TMR0 and far-read
half so no MCU register header is part of the host build.
ESCUPDATE_HOST_TEST swaps the 8051 headers for ``<stdint.h>``.

Neither window is duplicated here: this runner imports the Task 2a
``image_manifest`` window and compiles a small probe against
``escupdate_protocol.h``.  The header describes the archived loader's update
window and is only required to be self-consistent; the deployed image is the
whole code area below the settings page, so ``image_manifest`` must start at
the code bank.  No Intel HEX parsing lives in this directory.

The loader-transaction tests additionally compile
``tools/escupdate/loader_transaction.c``: a host-only composition of the real
legacy byte parser, the real typed maintenance adapter and gate, the real
startup window policy and the RAM IAP model.  Requests are fed as wire bytes and
replies are parsed back with a second real parser, so the ACK bytes are proven
end to end.  Nothing in ``firmware/Bootloader`` changes for that suite.

The BootApp-entry tests compile ``firmware/BootApp/Src/bootapp_maintenance.c``
itself, the C251-side boundary that the BootApp profile links, together with
the real parser, adapter, gate and protocol layer.  They prove that the entry
stays fail-closed with no injected durable callbacks and that no reply byte is
encoded or sent; the host RAM IAP model is not part of that build.

The bootloader-IAP tests compile ``firmware/Bootloader/Src/bootloader_iap.c``
itself with a RAM flash fixture behind the injected
``bootloader_iap_flash_t``.  They exercise the 24-bit range/overflow policy,
512-byte erase boundaries, manifest invalidate/commit order, torn programs,
failed readbacks and the zero-CRC value without touching an IAP register.

The node-identity tests compile ``firmware/Src/esc_node_config.c`` for its
encode/decode/validate half and its record-versus-page policy.  The pin tests
compile the same file with ``-DESCBUS_FIXED_NODE=1`` .. ``=6`` and require
``esc_node_config_load()`` to report exactly the value it was built with, then
require ``-DESCBUS_FIXED_NODE=0`` and ``=7`` to fail to compile: the pin is a
compile-time constant, so a compile is the only honest way to assert it.

The bootloader-runtime tests compile the C251 loader engine
(``firmware/Bootloader/Src/bootloader_runtime.c``) unchanged, with every
hardware action injected: the RAM flash fixture is the byte source, the frame
sink is a buffer and the hand-off is a callback counter.  They add the C251 IAP
backend's write-range half, the hand-off mailbox codec, the startup-window read
policy and the whole ESC Bus / maintenance stack.  Requests are wire bytes and
answers are parsed back with a second real parser.  Nothing in
``firmware/Bootloader/Src`` changes for that suite, and the C251-only halves of
``bootloader_iap_c251.c``, ``bootloader_hw_c251.c`` and
``bootloader_target_main.c`` stay out of the host build entirely.

Usage:
    python3 tools/escupdate/run_host_tests.py            # build + run
    python3 tools/escupdate/run_host_tests.py --keep     # keep the binary
    python3 tools/escupdate/run_host_tests.py --strict   # extra gcc warnings

Exit code 0 on success, 1 on build failure or a failing assertion.
"""

from __future__ import annotations

import argparse
import importlib.util
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

TEST_C = os.path.join(HERE, "test_escupdate_protocol.c")
TEST_IAP_C = os.path.join(HERE, "test_escupdate_iap.c")
TEST_MAINT_C = os.path.join(HERE, "test_escupdate_maint.c")
TEST_WINDOW_C = os.path.join(HERE, "test_escupdate_boot_window.c")
TEST_BOOTLOADER_C = os.path.join(HERE, "test_bootloader_validation.c")
TEST_MAINT_ADAPTER_C = os.path.join(HERE, "test_escupdate_maint_adapter.c")
TEST_LOADER_TRANSACTION_C = os.path.join(HERE, "test_loader_transaction.c")
TEST_BOOTAPP_MAINT_C = os.path.join(HERE, "test_bootapp_maintenance.c")
TEST_BOOTAPP_RUNTIME_MAINT_C = os.path.join(HERE,
                                            "test_bootapp_runtime_maint.c")
TEST_BOOTLOADER_IAP_C = os.path.join(HERE, "test_bootloader_iap.c")
TEST_BOOTLOADER_RUNTIME_C = os.path.join(HERE,
                                        "test_bootloader_runtime.c")
TEST_ESC_NODE_CONFIG_C = os.path.join(HERE, "test_esc_node_config.c")
TEST_ESC_NODE_FIXED_C = os.path.join(
    HERE, "test_esc_node_config_fixed_node.c"
)
SRC_C = os.path.join(REPO, "firmware", "Src", "escupdate_protocol.c")
MAINT_C = os.path.join(REPO, "firmware", "Src", "escupdate_maint.c")
MAINT_ADAPTER_C = os.path.join(REPO, "firmware", "Src",
                               "escupdate_maint_adapter.c")
ESCBUS_C = os.path.join(REPO, "firmware", "Src", "escbus.c")
IAP_MODEL_C = os.path.join(HERE, "iap_model.c")
LOADER_TRANSACTION_C = os.path.join(HERE, "loader_transaction.c")
BOOT_WINDOW_C = os.path.join(REPO, "firmware", "Bootloader", "Src",
                             "boot_window.c")
BOOTAPP_MAINT_C = os.path.join(REPO, "firmware", "BootApp", "Src",
                               "bootapp_maintenance.c")
BOOTAPP_RUNTIME_MAINT_C = os.path.join(REPO, "firmware", "BootApp", "Src",
                                       "bootapp_runtime_maint.c")
BOOTAPP_INC = os.path.join(REPO, "firmware", "BootApp", "Inc")
BOOTLOADER_VALIDATION_C = os.path.join(
    REPO, "firmware", "Bootloader", "Src", "bootloader_validation.c"
)
BOOTLOADER_IAP_C = os.path.join(
    REPO, "firmware", "Bootloader", "Src", "bootloader_iap.c"
)
BOOTLOADER_IAP_C251_C = os.path.join(
    REPO, "firmware", "Bootloader", "Src", "bootloader_iap_c251.c"
)
BOOTLOADER_HANDOFF_MAILBOX_C = os.path.join(
    REPO, "firmware", "Bootloader", "Src", "bootloader_handoff_mailbox.c"
)
BOOTLOADER_RUNTIME_C = os.path.join(
    REPO, "firmware", "Bootloader", "Src", "bootloader_runtime.c"
)
ESC_NODE_CONFIG_C = os.path.join(
    REPO, "firmware", "Src", "esc_node_config.c"
)
BOOTLOADER_INC = os.path.join(REPO, "firmware", "Bootloader", "Inc")
INC = os.path.join(REPO, "firmware", "Inc")
BOOT_WINDOW_INC = os.path.join(REPO, "firmware", "Bootloader", "Inc")
IMAGE_MANIFEST = os.path.join(
    REPO, "firmware", "DirectApp", "tools", "image_manifest.py"
)

# -std=c90 mirrors Keil C251's language level.  -Wconversion catches the
# 8/16-bit truncations that matter on the target.
BASE_FLAGS = [
    "-std=c90",
    "-pedantic",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-Wconversion",
    "-Wno-sign-conversion",
    "-DESCUPDATE_HOST_TEST",
    "-DBOOTLOADER_HOST_TEST",
    "-DESCBUS_HOST_TEST",
    "-DESC_NODE_CONFIG_HOST_TEST",
]

_LAYOUT_PROBE = """
#include <stdio.h>
#include "escupdate_protocol.h"

int main(void)
{
    printf("%lu %lu %lu\\n",
           (unsigned long)ESCUPDATE_APP_ORIGIN,
           (unsigned long)ESCUPDATE_APP_LIMIT,
           (unsigned long)ESCUPDATE_MAX_IMAGE_BYTES);
    return 0;
}
"""


def _load_image_manifest():
    spec = importlib.util.spec_from_file_location("image_manifest",
                                                  IMAGE_MANIFEST)
    if spec is None or spec.loader is None:
        raise RuntimeError("cannot load %s" % IMAGE_MANIFEST)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _build_and_run(cc, flags, workdir, name, test_c, extra_sources, keep,
                   extra_includes=()):
    if keep:
        out = os.path.join(HERE, name)
    else:
        out = os.path.join(workdir, name)

    command = [cc] + flags
    for include in (INC,) + tuple(extra_includes):
        command += ["-I", include]
    command += ["-o", out, test_c] + extra_sources
    print(" ".join(command))
    result = subprocess.run(command)
    if result.returncode != 0:
        print("\nbuild failed: %s" % name)
        return False

    print()
    ran = subprocess.run([out])
    return ran.returncode == 0


def _build_must_be_refused(cc, flags, workdir, define):
    """Require one build to fail on `define` and to name the macro.

    esc_node_config.h rejects a pin outside 1..6 with #error, and a preprocessor
    rejection is the only thing that can be asserted about it from the host: a
    build that succeeds would mean the guard was lost.
    """
    out = os.path.join(workdir, "refused_probe.o")
    command = [cc] + flags + [define, "-I", INC, "-c", ESC_NODE_CONFIG_C,
                              "-o", out]
    print(" ".join(command))
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode == 0:
        print("\n%s compiled; esc_node_config.h must refuse it" % define)
        return False
    combined = (result.stderr or "") + (result.stdout or "")
    if "ESCBUS_FIXED_NODE" not in combined:
        print("\n%s failed without naming ESCBUS_FIXED_NODE:\n%s"
              % (define, combined))
        return False
    print("%s refused by esc_node_config.h" % define)
    return True


def _run_fixed_node_tests(cc, flags, workdir, keep):
    """Assert the compile-time node pin, once per build of the same source.

    Seven builds: no define (the universal image), then 1..6.  Each must pass
    its own assertions, which are about the value *that* build reports.  Two
    more builds must be refused: node 0 is the "unassigned" state, never a pin,
    and 7 is outside the ESC Bus address range.
    """
    for node in (None, 1, 2, 3, 4, 5, 6):
        if node is None:
            name = "test_esc_node_config_fixed_node"
            pinned = []
        else:
            name = "test_esc_node_config_fixed_node_node%d" % node
            pinned = ["-DESCBUS_FIXED_NODE=%d" % node]
        if not _build_and_run(cc, flags + pinned, workdir, name,
                              TEST_ESC_NODE_FIXED_C, [ESC_NODE_CONFIG_C],
                              keep):
            return False
    for node in (0, 7):
        if not _build_must_be_refused(cc, flags, workdir,
                                      "-DESCBUS_FIXED_NODE=%d" % node):
            return False
    return True


def _checked_layout(cc, flags, workdir):
    """Compile the header probe and check both layout windows.

    ``escupdate_protocol.h`` is the archived loader's update contract: its
    window must still be internally consistent (``MAX_IMAGE_BYTES`` is
    ``APP_LIMIT - APP_ORIGIN``), but it is no longer the window the deployed
    image is linked into.  That image is the whole firmware, so the one thing
    asserted about ``image_manifest`` here is that it starts at the code bank --
    a validator still bound to the retired 0xFF5000 origin would refuse every
    image this tree now builds.
    """
    probe_c = os.path.join(workdir, "layout_probe.c")
    probe_bin = os.path.join(workdir, "layout_probe")
    with open(probe_c, "w", encoding="ascii") as handle:
        handle.write(_LAYOUT_PROBE)

    command = [cc] + flags + ["-I", INC, "-o", probe_bin, probe_c]
    built = subprocess.run(command)
    if built.returncode != 0:
        raise RuntimeError("layout probe build failed")

    output = subprocess.run([probe_bin], check=True,
                            capture_output=True, text=True).stdout.strip()
    try:
        origin, limit, max_image = (int(value) for value in output.split())
    except ValueError as error:
        raise RuntimeError("unexpected layout probe output: %r" % output) from error

    if max_image != limit - origin:
        raise RuntimeError(
            "escupdate_protocol.h declares MAX_IMAGE_BYTES=0x%X but its window "
            "0x%06X..0x%06X is 0x%X bytes" % (max_image, origin, limit,
                                              limit - origin)
        )
    manifest = _load_image_manifest()
    if manifest.APP_ORIGIN != manifest.APP_BANK:
        raise RuntimeError(
            "image_manifest.py APP_ORIGIN is 0x%06X, not the code bank 0x%06X: "
            "the deployed image is the whole firmware"
            % (manifest.APP_ORIGIN, manifest.APP_BANK)
        )
    print("layout: archived update window 0x%06X..0x%06X max_image=0x%X "
          "(escupdate_protocol.h)" % (origin, limit, max_image))
    print("layout: deployed image window 0x%06X..0x%06X max_image=0x%X "
          "(image_manifest.py)" % (manifest.APP_ORIGIN, manifest.APP_LIMIT,
                                   manifest.APP_LIMIT - manifest.APP_ORIGIN))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--keep", action="store_true",
                        help="keep the built binary in tools/escupdate")
    parser.add_argument("--strict", action="store_true",
                        help="add -Wcast-align=strict, -Wshadow and "
                             "-Wstrict-prototypes")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    args = parser.parse_args()

    for path in (TEST_C, TEST_IAP_C, TEST_MAINT_C, TEST_WINDOW_C,
                 TEST_BOOTLOADER_C, TEST_MAINT_ADAPTER_C,
                 TEST_LOADER_TRANSACTION_C, TEST_BOOTAPP_MAINT_C,
                 TEST_BOOTAPP_RUNTIME_MAINT_C,
                 TEST_BOOTLOADER_IAP_C, TEST_BOOTLOADER_RUNTIME_C,
                 TEST_ESC_NODE_CONFIG_C, TEST_ESC_NODE_FIXED_C, SRC_C,
                 MAINT_C, MAINT_ADAPTER_C, ESCBUS_C, IAP_MODEL_C,
                 LOADER_TRANSACTION_C, BOOT_WINDOW_C, BOOTAPP_MAINT_C,
                 BOOTAPP_RUNTIME_MAINT_C,
                 BOOTLOADER_VALIDATION_C, BOOTLOADER_IAP_C,
                 BOOTLOADER_IAP_C251_C, BOOTLOADER_HANDOFF_MAILBOX_C,
                 BOOTLOADER_RUNTIME_C, ESC_NODE_CONFIG_C, IMAGE_MANIFEST):
        if not os.path.isfile(path):
            print("missing source: %s" % path)
            return 1

    flags = list(BASE_FLAGS)
    if args.strict:
        flags += ["-Wcast-align=strict", "-Wshadow", "-Wstrict-prototypes"]

    with tempfile.TemporaryDirectory(prefix="escupdate_build_") as workdir:
        try:
            _checked_layout(args.cc, flags, workdir)
        except RuntimeError as error:
            print(error)
            return 1

        if not _build_and_run(args.cc, flags, workdir,
                              "test_escupdate_protocol", TEST_C,
                              [SRC_C], args.keep):
            return 1
        if not _build_and_run(args.cc, flags, workdir,
                              "test_escupdate_iap", TEST_IAP_C,
                              [IAP_MODEL_C, SRC_C], args.keep):
            return 1
        if not _build_and_run(args.cc, flags, workdir,
                              "test_escupdate_maint", TEST_MAINT_C,
                              [MAINT_C, SRC_C, IAP_MODEL_C], args.keep):
            return 1
        if not _build_and_run(args.cc, flags, workdir,
                              "test_escupdate_boot_window", TEST_WINDOW_C,
                              [BOOT_WINDOW_C, IAP_MODEL_C, SRC_C], args.keep,
                              extra_includes=[BOOT_WINDOW_INC]):
            return 1
        if not _build_and_run(args.cc, flags, workdir,
                              "test_bootloader_validation",
                              TEST_BOOTLOADER_C, [BOOTLOADER_VALIDATION_C],
                              args.keep, extra_includes=[BOOT_WINDOW_INC]):
            return 1
        if not _build_and_run(args.cc, flags, workdir,
                              "test_escupdate_maint_adapter",
                              TEST_MAINT_ADAPTER_C,
                              [MAINT_ADAPTER_C, MAINT_C, SRC_C, ESCBUS_C,
                               IAP_MODEL_C],
                              args.keep,
                              extra_includes=[BOOTLOADER_INC]):
            return 1
        if not _build_and_run(args.cc, flags, workdir,
                              "test_loader_transaction",
                              TEST_LOADER_TRANSACTION_C,
                              [LOADER_TRANSACTION_C, MAINT_ADAPTER_C, MAINT_C,
                               SRC_C, ESCBUS_C, IAP_MODEL_C, BOOT_WINDOW_C],
                              args.keep,
                              extra_includes=[BOOT_WINDOW_INC]):
            return 1
        if not _build_and_run(args.cc, flags, workdir,
                              "test_bootapp_maintenance",
                              TEST_BOOTAPP_MAINT_C,
                              [BOOTAPP_MAINT_C, MAINT_ADAPTER_C, MAINT_C,
                               SRC_C, ESCBUS_C],
                              args.keep,
                              extra_includes=[BOOTAPP_INC]):
            return 1
        if not _build_and_run(args.cc, flags, workdir,
                              "test_bootapp_runtime_maint",
                              TEST_BOOTAPP_RUNTIME_MAINT_C,
                              [BOOTAPP_RUNTIME_MAINT_C, ESCBUS_C],
                              args.keep,
                              extra_includes=[BOOTAPP_INC, BOOTLOADER_INC]):
            return 1
        if not _build_and_run(args.cc, flags, workdir,
                              "test_bootloader_iap", TEST_BOOTLOADER_IAP_C,
                              [BOOTLOADER_IAP_C, SRC_C], args.keep,
                              extra_includes=[BOOTLOADER_INC]):
            return 1
        if not _build_and_run(
                args.cc, flags, workdir, "test_bootloader_runtime",
                TEST_BOOTLOADER_RUNTIME_C,
                [BOOTLOADER_RUNTIME_C, BOOTLOADER_IAP_C,
                 BOOTLOADER_IAP_C251_C, BOOTLOADER_HANDOFF_MAILBOX_C,
                 BOOTLOADER_VALIDATION_C, BOOT_WINDOW_C, MAINT_ADAPTER_C,
                 MAINT_C, SRC_C, ESCBUS_C, ESC_NODE_CONFIG_C],
                args.keep, extra_includes=[BOOTLOADER_INC]):
            return 1

        if not _build_and_run(
                args.cc, flags, workdir, "test_esc_node_config",
                TEST_ESC_NODE_CONFIG_C,
                [ESC_NODE_CONFIG_C, SRC_C, BOOTLOADER_IAP_C251_C],
                args.keep, extra_includes=[BOOTLOADER_INC]):
            return 1
        if not _run_fixed_node_tests(args.cc, flags, workdir, args.keep):
            return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
