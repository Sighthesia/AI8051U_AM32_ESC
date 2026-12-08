#!/usr/bin/env python3
"""Build an opt-in ESC Bus receive image without pruning or replacing archives.

    python3 firmware/DirectApp/tools/build_escbus_rx.py            # P1.6, CN3.2
    python3 firmware/DirectApp/tools/build_escbus_rx.py --pin16    # same thing
    python3 firmware/DirectApp/tools/build_escbus_rx.py --pin17    # archived experiment
    python3 firmware/DirectApp/tools/build_escbus_rx.py --node3    # node 3 identity

--node1..--node6 build the fixed compact-only image for one ESC of the six-motor
HEXA X: same P1.6 compact CTRL parser as --pin16-v3-compact, but with
ESC_BUS_NODE_ADDRESS taken from the route instead of the targets.h default of 1.
Those archives are write-once (see the comment at the existence check).

P1.6 is the pin the netlist wires to CN3.2, i.e. the route a standard harness
reaches with ordinary 8-O-1 UART receive.  P1.7 is the HDSEL-on-TXD experiment
that is already archived; rebuilding it needs --pin17 and refuses to overwrite
the existing image unless --force-archive escbus_p17_rx is given, because a
rebuild from newer source is a different binary under the same name.

This sets the BenchRun Define field for one build and restores it afterwards.
It does not flash the board.
"""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

import build_variants as variants

# name -> (define, description)
ROUTES = {
    "pin16": ("escbus_p16_rx",
              "ESC_BUS_P16_RX=1",
              "ESC Bus receive only on P1.6/CN3.2 (ordinary 8-O-1 UART), external "
              "CTRL arming, no TEL; CN3 route not yet bench-verified"),
    "pin16-v2": ("escbus_p16_rx_v2",
                 "ESC_BUS_P16_RX=1",
                 "P1.6 RX only: first commutation fix, nonblocking arming tone, bus timeout recovery; 10% cap"),
    "pin16-v3-compact": ("escbus_p16_rx_v3_compact",
                         "ESC_BUS_P16_RX=1,ESC_BUS_COMPACT_CTRL=1",
                         "P1.6 RX only, 12-byte compact CTRL only (no legacy decode, no "
                         "dual-format unlock), fixed Node 1 / motor 1, arm B, CW; "
                         "10% cap, no TEL"),
    "pin17": ("escbus_p17_rx",
              "ESC_BUS_P17_RX_EXPERIMENT=1",
              "EXPERIMENTAL P1.7 HDSEL RX only, external CTRL arming, no TEL; "
              "route not bench verified"),
}

# Node identity is a build-time constant: a compact CTRL has no destination
# field, so the receiver picks its own thr[] slot through escbusAppAddress()
# (escbus_app.c -> escbus_compact_for_node).  One image per node, then.
#
# node -> (arm, spin) from the tilted HEXA X topology (hexa-x design doc):
# node n drives pictured motor n, so the arm letter and the spin direction are
# fixed per node and go into the archive description.  Do not reorder: the
# flight controller broadcasts thr[node1..node6] in slot order.
NODE_ROUTES = {
    1: ("B", "CW"),
    2: ("E", "CCW"),
    3: ("F", "CW"),
    4: ("C", "CCW"),
    5: ("A", "CCW"),
    6: ("D", "CW"),
}


def node_route(node):
    """(name, defines, description) for one fixed compact-only node image.

    Raises ValueError outside 1..6 so a caller cannot silently fall back to a
    node that does not exist; targets.h has the same compile-time bound.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node%d_compact" % node,
            "ESC_BUS_P16_RX=1,ESC_BUS_COMPACT_CTRL=1,ESC_BUS_NODE_ADDRESS=%d" % node,
            "P1.6 RX only, 12-byte compact CTRL only, fixed Node %d -> motor %d, "
            "arm %s, %s; 10%% cap, no TEL" % (node, node, arm, spin))


def node_tel_route(node):
    """(name, defines, description) for one fixed node image with telemetry.

    Legacy 16-byte CTRL (it is the only format with a poll field, so it is the
    only one that can ask for telemetry) plus the TEL transmit path compiled in.
    Whether a node actually answers is a runtime decision made by the flight
    controller through SERVO_ESCB_POLL; the image itself is never pruned.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node%d_tel" % node,
            "ESC_BUS_P16_RX=1,ESC_BUS_NODE_ADDRESS=%d" % node,
            "P1.6 RX, legacy 16-byte CTRL with poll, fixed Node %d -> motor %d, "
            "arm %s, %s; TEL compiled in (answered only when polled); "
            "10%% cap" % (node, node, arm, spin))


def node_tel_dma_route(node):
    """(name, defines, description) for one fixed node image with DMA telemetry.

    Same wire contract as node_tel_route, but the TEL frame leaves through
    UART1's TX DMA channel instead of one byte per 20 kHz tick: 484 us instead
    of 1.1 ms, so a reply fits back into a 1 ms superframe (docs, section
    9.2).  A separate variant name, not a rebuild of the archived tick image:
    the archive name has to keep saying which bytes it holds.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node%d_tel_dma" % node,
            "ESC_BUS_P16_RX=1,ESC_BUS_NODE_ADDRESS=%d" % node,
            "P1.6 RX, legacy 16-byte CTRL with poll, fixed Node %d -> motor %d, "
            "arm %s, %s; TEL sent by UR1T_DMA (484 us, answered only when "
            "polled); 10%% cap" % (node, node, arm, spin))


def node_tel_dma_high_route(node):
    """(name, defines, description) for one node image with full throttle travel.

    Same wire contract and DMA sender as node_tel_dma_route, but the bench duty
    ceiling is opened to 100 % so the motor can be measured at full throttle
    instead of only at the commutation floor.  A bench build keeps its stall,
    desync and low-voltage protections off, so the current-limited supply is the
    only thing between a mistake and a burnt winding: this image never flies.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node%d_tel_dma_high" % node,
            "ESC_BUS_P16_RX=1,ESC_BUS_NODE_ADDRESS=%d,"
            "DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,DIRECT_APP_BENCH_ALLOW_HIGH_SPEED=1,"
            "DIRECT_APP_BENCH_THROTTLE=2047,BENCH_DUTY_CEILING=2000,"
            "ESC_BUS_FINGERPRINT=2000,ESC_BUS_STARTUP_DUTY_CAP=2000,"
            "DIRECT_APP_ADC_ENABLE=1" % node,
            "P1.6 RX, legacy 16-byte CTRL with poll, fixed Node %d -> motor %d, "
            "arm %s, %s; TEL by UR1T_DMA; ADC_DMA cyclic scan on for voltage/current; "
            "bench duty ceiling 100%%, no stall/desync/low-voltage protection"
            % (node, node, arm, spin))


def node_adc_probe_route(node):
    """(name, defines, description) for one diagnostic image.

    Same hardware as node_tel_dma_high, but the TEL payload is replaced by the
    raw ADC numbers so a single read of the flight controller's node snapshot
    says what the ESC sampled, with no scaling in between.  Not a data-collection
    image: nothing in its payload is an engineering unit.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node3_adc_probe" if node == 3 else "escbus_p16_node%d_adc_probe" % node,
            "ESC_BUS_P16_RX=1,ESC_BUS_NODE_ADDRESS=%d,"
            "DIRECT_APP_ADC_ENABLE=1,ESC_BUS_TEL_RAW_ADC=1,"
            "DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,DIRECT_APP_BENCH_ALLOW_HIGH_SPEED=1,"
            "DIRECT_APP_BENCH_THROTTLE=2047,BENCH_DUTY_CEILING=2000" % node,
            "P1.6 RX, legacy CTRL with poll, Node %d; TEL payload carries RAW ADC "
            "numbers (status=raw volts, state=layout ok, erpm=raw current, "
            "current/voltage=slot channel words, consumed=avg word) - diagnostic "
            "only, not for data collection" % node)


def node_adc_dump_route(node):
    """(name, defines, description) for the ADC buffer dump image.

    Diagnostic only: the payload carries a sliding 8 byte window of the ADC DMA
    buffer plus DMA_ADC_DONE, so the real layout of the buffer can be read out
    instead of assumed.  Nothing in it is an engineering unit.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node3_adc_dump" if node == 3 else "escbus_p16_node%d_adc_dump" % node,
            "ESC_BUS_P16_RX=1,ESC_BUS_NODE_ADDRESS=%d,"
            "DIRECT_APP_ADC_ENABLE=1,ESC_BUS_TEL_RAW_ADC=2,"
            "DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,DIRECT_APP_BENCH_ALLOW_HIGH_SPEED=1,"
            "DIRECT_APP_BENCH_THROTTLE=2047,BENCH_DUTY_CEILING=2000" % node,
            "P1.6 RX, legacy CTRL with poll, Node %d; TEL payload is a sliding window "
            "of the ADC DMA buffer (33 blocks x 8 bytes) plus DMA_ADC_DONE - "
            "diagnostic only" % node)


# A release build must not inherit BASE: DIRECT_APP_BENCH_RUN pulls in
# bench_run.c, whose settings block turns stall protection, the current limit and
# the low-voltage cutoff off and caps the duty.  A release keeps every blocker
# acknowledgement and drops the bench.  Software current limiting defaults to 0
# (off) until mv_per_amp and current_offset are calibrated over the bus.
RELEASE_BASE = ("DIRECT_APP_MOTOR_ENABLE_ACK=1,"
                "DIRECT_APP_B2_CLOCK_CLOSED=1,DIRECT_APP_B3_INPUT_CLOSED=1,"
                "DIRECT_APP_B4_CURRENT_CLOSED=1,DIRECT_APP_B5_CN3_CLOSED=1")


def node_release_route(node):
    """(name, defines, description) for the single release image.

    No bench scaffolding at all: ESC bus input, telemetry, voltage/current
    acquisition, AM32 protections, runtime calibration, and persistent settings.
    Software current limiting starts off (current_limit=0) until mv_per_amp and
    current_offset are calibrated and current_limit is enabled over the bus.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node%d_release" % node,
            "ESC_BUS_P16_RX=1,ESC_BUS_NODE_ADDRESS=%d,DIRECT_APP_ADC_ENABLE=1,"
            "DIRECT_APP_RELEASE_DEFAULTS=1" % node,
            "release build, default node %d -> motor %d, arm %s, %s; ESC Bus, "
            "voltage/current monitoring, runtime calibration, persistent settings; "
            "motor gate open, software current_limit=0 until calibrated"
            % (node, node, arm, spin))


def node_bench_pin_route(node):
    """(name, defines, description) for the ss15hold bench image + bus receive.

    The point is to separate "the bus receive path exists" from "the bus owns
    the throttle": the motor is driven by bench_run's pinned 14.9 % exactly as
    in ss15hold, while the ESC Bus UART, parser and TEL run alongside it.  The
    frame handler only updates link/telemetry state (ESC_BUS_BENCH_PIN), so the
    two writers cannot fight.  If this spins, the receive path is harmless and
    the fault is in the throttle ownership; if it does not, the receive path is
    what breaks commutation.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node%d_bench_pin" % node,
            "ESC_BUS_ENABLED=1,DIRECT_APP_BENCH_RUN=1,"
            "DIRECT_APP_MOTOR_ENABLE_ACK=1,DIRECT_APP_B2_CLOCK_CLOSED=1,"
            "DIRECT_APP_B3_INPUT_CLOSED=1,DIRECT_APP_B4_CURRENT_CLOSED=1,"
            "DIRECT_APP_B5_CN3_CLOSED=1,DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1,"
            "DIRECT_APP_BENCH_THROTTLE=319,BENCH_DUTY_CEILING=298,"
            "DIRECT_APP_BENCH_SOFT_START=1,BENCH_SOFT_START_DUTY=298,"
            "ESC_BUS_P16_RX=1,ESC_BUS_NODE_ADDRESS=%d,ESC_BUS_BENCH_PIN=1"
            % node,
            "ss15hold bench image + ESC Bus receive path, node %d -> motor %d, "
            "arm %s, %s; bench pins throttle/armed at 14.9%%, bus only updates "
            "link and telemetry" % (node, node, arm, spin))


def node_release_diag_route(node):
    """(name, defines, description) for the release image with a diagnostic TEL.

    Same behaviour as node_release_route, byte for byte in the motor path; only
    the TEL payload changes, so a run says which internal condition keeps the
    motor from turning instead of only "it did not turn".  The numbers in the
    payload are not engineering units: see ESC_BUS_TEL_DIAG in targets.h.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node%d_release_diag" % node,
            "ESC_BUS_P16_RX=1,ESC_BUS_NODE_ADDRESS=%d,DIRECT_APP_ADC_ENABLE=1,"
            "DIRECT_APP_RELEASE_DEFAULTS=1,ESC_BUS_TEL_DIAG=1" % node,
            "release build, node %d -> motor %d, arm %s, %s; TEL payload carries "
            "AM32 internals (armed/running/old_routine/desync, input, "
            "duty_cycle_setpoint, duty_cycle_maximum, zero_crosses) - diagnostic "
            "only, not for data collection" % (node, node, arm, spin))


def node_release_sm_route(node):
    """(name, defines, description) for the release image with its own input SM.

    Same motor kernel, but arming and throttle publishing are owned by
    escbus_app.c instead of AM32's PWM/DShot-shaped state machine (targets.h,
    ESC_BUS_OWN_MOTOR_SM).  The startup duty cap is lifted so the measured
    clean-start window (11-15 %) is reachable, and the TEL payload carries the
    internals so a run says which state the machine is in.
    """
    if node not in NODE_ROUTES:
        raise ValueError("node must be in 1..6")
    arm, spin = NODE_ROUTES[node]
    return ("escbus_p16_node%d_release_sm_r38" % node,
            "ESC_BUS_P16_RX=1,ESC_BUS_NODE_ADDRESS=%d,DIRECT_APP_ADC_ENABLE=1,"
            "DIRECT_APP_RELEASE_DEFAULTS=1,ESC_BUS_OWN_MOTOR_SM=1,"
            "ESC_BUS_STARTUP_DUTY_CAP=298,ESC_BUS_DUTY_CEILING=298,ESC_BUS_START_DUTY=298,"
            "ESC_BUS_TEL_DIAG=1,"
            "ESC_BUS_TEL_GATE_COUNTS=65535,ESC_BUS_TEL_GATE_SLOW_TICKS=2000,"
            "ESC_BUS_FORCE_NODE_ADDRESS=%d" % (node, node),
            "release build + own input state machine, node %d -> motor %d, arm %s, "
            "%s; two-stage start at duty %d, startup cap 600; TEL carries "
            "AM32/state-machine internals (diagnostic payload)"
            % (node, node, arm, spin, 300))


def main(argv):
    force = None
    output_root = None
    route = "pin16"
    selected = False
    node = None
    node_options = {"--node%d" % address: address for address in NODE_ROUTES}
    tel_options = {"--node%d-tel" % address: address for address in NODE_ROUTES}
    tel_dma_options = {"--node%d-tel-dma" % address: address for address in NODE_ROUTES}
    tel_dma_high_options = {"--node%d-tel-dma-high" % address: address for address in NODE_ROUTES}
    adc_probe_options = {"--node%d-adc-probe" % address: address for address in NODE_ROUTES}
    adc_dump_options = {"--node%d-adc-dump" % address: address for address in NODE_ROUTES}
    release_options = {"--node%d-release" % address: address for address in NODE_ROUTES}
    release_diag_options = {"--node%d-release-diag" % address: address for address in NODE_ROUTES}
    release_sm_options = {"--node%d-release-sm" % address: address for address in NODE_ROUTES}
    bench_pin_options = {"--node%d-bench-pin" % address: address for address in NODE_ROUTES}
    tel = False
    tel_dma = False
    tel_dma_high = False
    adc_probe = False
    adc_dump = False
    release = False
    release_diag = False
    release_sm = False
    bench_pin = False
    for arg in argv:
        if arg in ("--pin16", "--pin17", "--pin16-v2", "--pin16-v3-compact"):
            if selected:
                print("select exactly one route")
                return 2
            route = arg[2:]
            selected = True
        elif arg in bench_pin_options:
            if selected:
                print("select exactly one route")
                return 2
            node = bench_pin_options[arg]
            bench_pin = True
            selected = True
        elif arg in release_sm_options:
            if selected:
                print("select exactly one route")
                return 2
            node = release_sm_options[arg]
            release_sm = True
            selected = True
        elif arg in release_diag_options:
            if selected:
                print("select exactly one route")
                return 2
            node = release_diag_options[arg]
            release_diag = True
            selected = True
        elif arg in release_options:
            if selected:
                print("select exactly one route")
                return 2
            node = release_options[arg]
            release = True
            selected = True
        elif arg in adc_dump_options:
            if selected:
                print("select exactly one route")
                return 2
            node = adc_dump_options[arg]
            adc_dump = True
            selected = True
        elif arg in adc_probe_options:
            if selected:
                print("select exactly one route")
                return 2
            node = adc_probe_options[arg]
            adc_probe = True
            selected = True
        elif arg in tel_dma_high_options:
            if selected:
                print("select exactly one route")
                return 2
            node = tel_dma_high_options[arg]
            tel_dma_high = True
            selected = True
        elif arg in tel_dma_options:
            if selected:
                print("select exactly one route")
                return 2
            node = tel_dma_options[arg]
            tel_dma = True
            selected = True
        elif arg in tel_options:
            if selected:
                print("select exactly one route")
                return 2
            node = tel_options[arg]
            tel = True
            selected = True
        elif arg.startswith("--node"):
            if selected:
                print("select exactly one route")
                return 2
            if arg not in node_options:
                print("%s: node must be in 1..6" % arg)
                return 2
            node = node_options[arg]
            selected = True
        elif arg.startswith("--force-archive="):
            force = arg.split("=", 1)[1]
        elif arg.startswith("--output-root="):
            output_root = Path(arg.split("=", 1)[1]).expanduser().resolve()
        else:
            print("usage: build_escbus_rx.py [--pin16|--pin17|--pin16-v2|"
                  "--pin16-v3-compact|--node1..--node6|--node1-tel..--node6-tel|"
                  "--node1-tel-dma..--node6-tel-dma|--node1-tel-dma-high.."
                  "--node6-tel-dma-high|--node3-release] [--force-archive=<variant>] "
                  "[--output-root=<dir>]")
            return 2

    if node is not None:
        try:
            name, define, description = (
                node_bench_pin_route(node) if bench_pin
                else node_release_sm_route(node) if release_sm
                else node_release_diag_route(node) if release_diag
                else node_release_route(node) if release
                else node_adc_dump_route(node) if adc_dump
                else node_adc_probe_route(node) if adc_probe
                else node_tel_dma_high_route(node) if tel_dma_high
                else node_tel_dma_route(node) if tel_dma
                else node_tel_route(node) if tel
                else node_route(node))
        except ValueError as exc:
            print(str(exc))
            return 2
    else:
        name, define, description = ROUTES[route]
    outroot = output_root if output_root is not None else Path(variants.OUTROOT)
    destination = outroot / name
    image = destination / ("AI8051U_BenchRun_" + name + ".hex")
    if node is not None and not release and destination.exists():
        # A node image is the identity of one physical ESC.  Once archived it is
        # never altered, not even by --force-archive and not even when the
        # directory is empty: an empty directory under this name means a build
        # started and did not finish, and reusing it would make the archive
        # name say nothing about which bytes it holds.
        print("%s archive path already exists and node images are never "
              "overwritten (no --force-archive applies): %s" % (name, destination))
        return 1
    if image.is_file() and force != name:
        print("%s already holds an archived image:\n  %s\n"
              "A rebuild from the current source is a different binary under the "
              "same variant name.\nRe-archiving it needs --force-archive=%s."
              % (name, image, name))
        return 1

    extra = "ESC_BUS_ENABLED=1," + define
    original = variants.read_defines()
    try:
        # Release-family routes must not inherit BASE: it carries
        # DIRECT_APP_BENCH_RUN=1, which routes the PWM release through
        # directAppBenchReleasePwm() and that is gated on bench_ready -- which is
        # 0 for every bus image, so PWMA->CR1/BKR stayed 0 and the bridge never
        # drove.  Only `release` was opting out; release_diag and release_sm
        # were still getting the bench base.
        release_family = release or release_diag or release_sm
        if not variants.build(name, extra, description,
                              base=RELEASE_BASE if release_family else None):
            return 1
    finally:
        variants.set_defines(original)

    digest = hashlib.sha256(image.read_bytes()).hexdigest()
    root = Path(variants.PROJ_DIR).parents[1]
    commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
    diff = subprocess.check_output(
        ["git", "diff", "HEAD", "--", "firmware",
         ":(exclude)firmware/DirectApp/bench-variants"], cwd=root)
    (destination / "source.patch").write_bytes(diff)
    (destination / "SHA256SUMS").write_text(digest + "  " + image.name + "\n")
    for source, output in [
        (Path(variants.PROJ_DIR) / "Listings/BenchRun/AI8051U_BenchRun.map", "firmware.map"),
        (Path("/tmp/opencode/build_" + name + ".log"), "build.log"),
    ]:
        if source.exists():
            shutil.copy2(source, destination / output)
    source_files = subprocess.check_output(
        ["git", "ls-files", "firmware", "tools/escbus"], cwd=root, text=True).splitlines()
    source_hashes = {
        path: hashlib.sha256((root / path).read_bytes()).hexdigest()
        for path in source_files
        if "/bench-variants/" not in path
        and path.endswith((".c", ".h", ".py", ".uvproj", ".a51", ".src")) and (root / path).is_file()
    }
    identity_node = node if node is not None else (1 if route == "pin16-v3-compact" else None)
    provenance = {
        "source_files_sha256": source_hashes,
        "variant": name, "source_commit": commit, "source_patch_sha256": hashlib.sha256(diff).hexdigest(),
        "hex": image.name, "sha256": digest,
        "defines": (RELEASE_BASE if release else variants.BASE) + "," + extra,
        # The wire contract lives in the protocol header; record it explicitly so
        # an image can be matched to the frame format it was built against.
        "protocol_header": {
            "path": "firmware/Inc/escbus.h",
            "sha256": hashlib.sha256((root / "firmware/Inc/escbus.h").read_bytes()).hexdigest(),
        },
        "hardware_verified": False, "flashed": False, "description": description,
    }
    if identity_node is not None:
        arm, spin = NODE_ROUTES[identity_node]
        provenance["node_identity"] = {
            "node": identity_node, "motor": identity_node, "arm": arm, "spin": spin,
            "compact_ctrl_has_node_field": False,
        }
    (destination / "provenance.json").write_text(json.dumps(provenance, indent=2) + "\n")
    # Recompute the shared manifest from the images on disk.  Appending one entry
    # by hand would leave every other entry's recorded size unverified.
    if output_root is None:
        variants.write_manifest()
    else:
        print("isolated candidate output; shared bench manifest left unchanged")
    print("HEX:", image)
    print("SHA256:", digest)
    print("commit:", commit)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
