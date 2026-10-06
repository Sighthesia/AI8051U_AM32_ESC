#!/usr/bin/env python3
"""Verify the checked-in AM32 ESC image profile.

tools/verify-esc-build-contract.py guards the *hardware* contract: PWM mux,
dead time, COM vs UG events, the three-line UART pin contract, vector
addresses, project settings.  It reads app/Inc/targets.h.

This script guards the *profile* contract.  It reads
app/Inc/esc_image_profile.h, resolves the flag values that each profile
actually compiles, and asserts:

  1. The checked-in selector is PRODUCTION.  A profile left behind by an
     interrupted `tools/build-profile.sh` is exactly the failure that
     silently ships a bench image as the factory firmware.
  2. The production profile compiles every diagnostic / write / bench
     switch to 0.
  3. The service profile compiles exactly the console, runtime config, reset
     diagnostics and boot trace on -- and in particular keeps motor test,
     power stage, telemetry, the LED beacon and the raw UART diagnostics
     off.  The bench profile is service plus motor test, and nothing else.
  4. No profile anywhere turns on ESC_POWER_STAGE_ENABLE (power stage
     auto-enable).  See the header for why that one is a hard stop.
  5. The header's own `#error` invariants hold for every profile, so the
     structural constraints are checked here and not only at compile time.
  6. app/Inc/targets.h does not hard-define any profile-owned switch
     outside a `#ifndef` guard.  The guards are dead code (the profile
     header is included first); an unguarded `#define` would silently beat
     the profile, which is precisely the class of silent override this
     whole mechanism exists to remove.

It evaluates the profile header rather than pattern-matching it: a
commented-out `#define`, a duplicate that re-opens a switch, or a value
written in a branch that does not apply all fail here.
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROFILE_H = ROOT / "app" / "Inc" / "esc_image_profile.h"
TARGETS_H = ROOT / "app" / "Inc" / "targets.h"
BUILD_PROFILE_SH = ROOT / "tools" / "build-profile.sh"

# Every switch the profile header owns.  targets.h must not hard-define
# any of these outside an `#ifndef` guard.
PROFILE_OWNED = (
    "ESC_DEBUG_UART_ENABLE",
    "ESC_RUNTIME_CONFIG_ENABLE",
    "ESC_MOTOR_TEST_ENABLE",
    "ESC_BRINGUP_LED",
    "ESC_RESET_DIAG_ENABLE",
    "ESC_BOOT_TRACE",
    "ESC_SERIAL_TELEMETRY_ENABLE",
    "ESC_POWER_STAGE_ENABLE",
    "ESC_IMAGE_ISOLATED_UART_LOOP",
    "ESC_UART_BRINGUP",
    "ESC_UART_BRINGUP_P1",
    "ESC_UART_RAW_RX_ACK",
    "ESC_UART_RX_PROBE",
    "ESC_UART_SOFT_TEST",
    "ESC_ISR_TIMING_PROBE",
)

# Expected effective flag values, per profile.
#
# These are assertions about what each image *actually compiles*, not about
# which lines happen to be present in the header.  `resolve()` evaluates the
# conditional structure, so a value moved into a branch that does not apply,
# a commented-out `#define`, or a duplicate that re-opens a switch all fail
# here rather than passing on a text match.
#
# The production / service / bench rows are the three profiles that decide
# what ships and what a technician may do to a board, so they are pinned
# explicitly instead of being derived.  A profile that is not listed here is
# still structurally checked by `check_every_profile` (every switch defined
# and plain 0/1, power stage off, own `#error` guards satisfied).
#
# Semantics of each column, from the brief:
#   production  KISS receive + AM32 control loop, and nothing else
#   service     production + the reply-only P1.6/P1.7 console and runtime
#               node configuration; power stage and motor test still off
#   bench       service + the fixed-duty test command; still boots with the
#               power stage disabled

# Switches that must be 0 in production.  This is the whole point of the
# profile split: the factory image carries KISS receive and the AM32 control
# loop and nothing else.
PRODUCTION_ALL_OFF = PROFILE_OWNED

# Switches that may be non-zero in production.  Empty on purpose: nothing
# in the profile list belongs in the factory image.
PRODUCTION_ALLOWED_NONZERO = ()

# The four switches service adds on top of production: the reply-only
# console, the runtime node configuration, and the two RAM diagnostics that
# only the console can read back (`@1 status` prints rst= and trace=).
SERVICE_ON = (
    "ESC_DEBUG_UART_ENABLE",
    "ESC_RUNTIME_CONFIG_ENABLE",
    "ESC_RESET_DIAG_ENABLE",
    "ESC_BOOT_TRACE",
)

# Everything else must stay 0 in service -- in particular the power stage
# and the motor test.  This is the safety half of the service mapping: a
# service image may be talked to, but it must not be made to spin a motor by
# anything short of a bench image's explicit test command.
SERVICE_OFF = tuple(n for n in PROFILE_OWNED if n not in SERVICE_ON)

# Bench is service plus exactly one switch.
BENCH_EXTRA_ON = ("ESC_MOTOR_TEST_ENABLE",)
BENCH_OFF = tuple(n for n in PROFILE_OWNED
                  if n not in SERVICE_ON and n not in BENCH_EXTRA_ON)

# The timing profile: the 20kHz ISR entry/exit probe on P3.0.
#
#   ESC_ISR_TIMING_PROBE  the probe itself (entry/exit toggle in the ISR)
#   ESC_BRINGUP_LED       required *because of* the probe, not for its own
#                         sake: escHeartbeatInit() is what drives P3.0/P3.1 as
#                         push-pull outputs and holds P3.1 idle high, and it is
#                         compiled under ESC_BRINGUP_LED. With the probe on and
#                         the beacon off, P3.0 would stay a quasi-bidirectional
#                         pin and the scope would read the weak pull-up, not
#                         the ISR.
#
# Everything else stays off, console included: this image exists to answer
# "how much of the 50us window does tenKhzRoutine() use", and a console
# answering on the same UART would corrupt the very KISS timing being measured.
TIMING_ON = ("ESC_ISR_TIMING_PROBE", "ESC_BRINGUP_LED")
TIMING_OFF = tuple(n for n in PROFILE_OWNED if n not in TIMING_ON)

DEFINE_RE = re.compile(r"^\s*#\s*define\s+([A-Za-z_]\w*)\s+(.*?)\s*$")


def fail(message):
    raise AssertionError(message)


def read(path):
    if not path.exists():
        fail("missing file: %s" % path.relative_to(ROOT))
    return path.read_text(encoding="utf-8", errors="replace")


def strip_c_comments(text):
    """Blank out C comments, preserving line structure.

    String and character literals are tracked so a `//` inside a string
    cannot desynchronise the scanner; bodies become spaces and newlines
    are kept, so a fragment can never match a comment.
    """
    out = []
    i = 0
    n = len(text)
    state = "code"
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state == "code":
            if ch == "/" and nxt == "*":
                state = "block"
                out.append("  ")
                i += 2
                continue
            if ch == "/" and nxt == "/":
                state = "line"
                out.append("  ")
                i += 2
                continue
            if ch == '"':
                state = "str"
            elif ch == "'":
                state = "chr"
            out.append(ch)
            i += 1
            continue
        if state == "block":
            if ch == "*" and nxt == "/":
                state = "code"
                out.append("  ")
                i += 2
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
            continue
        if state == "line":
            if ch == "\n":
                state = "code"
                out.append("\n")
            else:
                out.append(" ")
            i += 1
            continue
        out.append(ch)
        if ch == "\\" and nxt:
            out.append(nxt)
            i += 2
            continue
        if (state == "str" and ch == '"') or (state == "chr" and ch == "'"):
            state = "code"
        i += 1
    return "".join(out)


def join_continuations(lines):
    """[lineno, text] with backslash-newline continuations merged."""
    joined = []
    for lineno, line in enumerate(lines, 1):
        if joined and joined[-1][1].endswith("\\"):
            joined[-1][1] = joined[-1][1][:-1] + line
            continue
        joined.append([lineno, line])
    return joined


TOKEN_RE = re.compile(r"[A-Za-z_]\w*|\d+|&&|\|\||==|!=|!|[()]")


def eval_expr(expr, env):
    """Evaluate a small C integer expression against `env`.

    Supports exactly what esc_image_profile.h uses: identifiers, decimal
    integers, `!`, `&&`, `||`, `==`, `!=` and parentheses.  Anything else
    raises, so a new construct cannot slip past silently as "false".

    The expression is tokenised rather than regex-substituted: a textual
    `!` -> `not` rewrite would then match its own `not`, `and` and `or`.
    """
    tokens = TOKEN_RE.findall(expr)
    # Everything except whitespace must have been consumed, otherwise the
    # header uses syntax this checker does not model and would silently
    # evaluate as something else.
    if "".join(tokens) != re.sub(r"\s+", "", expr):
        fail("cannot tokenise profile expression %r: unsupported syntax" % expr)

    out = []
    for token in tokens:
        if token == "&&":
            out.append(" and ")
        elif token == "||":
            out.append(" or ")
        elif token == "!=":
            out.append(" != ")
        elif token == "==":
            out.append(" == ")
        elif token == "!":
            out.append(" not ")
        elif token in ("(", ")"):
            out.append(token)
        elif re.fullmatch(r"\d+", token):
            out.append(token)
        elif re.match(r"[A-Za-z_]", token):
            if token not in env:
                fail("profile expression references unknown symbol %r: %s"
                     % (token, expr))
            out.append("(%d)" % int(env[token]))
        else:
            fail("unsupported token %r in profile expression %r" % (token, expr))

    try:
        return bool(eval("".join(out), {"__builtins__": {}}, {}))
    except SyntaxError as exc:
        fail("cannot evaluate profile expression %r: %s" % (expr, exc))


def parse_constants(lines):
    """Numeric profile constants, before any conditional block."""
    consts = {}
    for _lineno, line in lines:
        match = DEFINE_RE.match(line)
        if not match:
            continue
        name, value = match.group(1), match.group(2).strip()
        if name.startswith("ESC_IMAGE_PROFILE_") and name != "ESC_IMAGE_PROFILE":
            if re.fullmatch(r"-?\d+", value):
                consts[name] = int(value)
    return consts


def active_selector(lines):
    """The one `#define ESC_IMAGE_PROFILE ESC_IMAGE_PROFILE_<X>` line."""
    found = []
    for lineno, line in lines:
        match = DEFINE_RE.match(line)
        if match and match.group(1) == "ESC_IMAGE_PROFILE":
            found.append((lineno, match.group(2).strip()))
    if not found:
        fail("esc_image_profile.h: no `#define ESC_IMAGE_PROFILE ...` at all")
    if len(found) > 1:
        fail("esc_image_profile.h: ESC_IMAGE_PROFILE defined more than once "
             "(lines %s) -- a later definition silently beats the first"
             % ", ".join(str(ln) for ln, _v in found))
    lineno, value = found[0]
    if not value.startswith("ESC_IMAGE_PROFILE_"):
        fail("esc_image_profile.h:%d: selector must name a profile constant, "
             "got %r" % (lineno, value))
    return lineno, value


def resolve(profile_const, consts, text=None):
    """Flag values and fired `#error` guards for one profile.

    Walks the header the way the preprocessor would: keeps a stack of
    (branch_already_taken, currently_active) and only records `#define`s
    that survive the guards.

    `text` overrides the on-disk header.  tools/verify-esc-build-contract.py
    imports this evaluator and evaluates *mutated copies* of the header in its
    selftest, so a gate must be able to ask "what would this header compile to
    if this one `#define` were 1?" without the mutation having to touch the
    working tree.
    """
    env = dict(consts)
    env["ESC_IMAGE_PROFILE"] = consts[profile_const]
    defines = {}
    errors = []
    # One frame per open #if: [some_branch_already_taken, currently_active].
    stack = []
    source = read(PROFILE_H) if text is None else text
    lines = join_continuations(strip_c_comments(source).splitlines())
    consts = parse_constants(lines)

    def active():
        return all(frame[1] for frame in stack)

    def profile_condition(body, lineno):
        """`ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_X` -> bool."""
        name = body.split("==", 1)[1].strip()
        if name not in consts:
            fail("esc_image_profile.h:%d: #if on unknown profile %r"
                 % (lineno, name))
        return env["ESC_IMAGE_PROFILE"] == consts[name]

    for lineno, line in lines:
        stripped = line.strip()
        # `#ifndef` must be matched before `#if`: the latter is a prefix of
        # the former, so the include guard at the top of the header would
        # otherwise be evaluated as the expression `ndef INC_...`.
        if stripped.startswith("#ifndef "):
            name = stripped[len("#ifndef "):].strip()
            stack.append([False, active() and name not in env])
            continue
        if stripped.startswith("#if "):
            body = stripped[4:].strip()
            parent = active()
            if body.startswith("ESC_IMAGE_PROFILE =="):
                cond = profile_condition(body, lineno)
            else:
                cond = eval_expr(body, env) if parent else False
            stack.append([cond, parent and cond])
            continue
        if stripped.startswith("#elif "):
            if not stack:
                fail("esc_image_profile.h:%d: #elif without #if" % lineno)
            body = stripped[5:].strip()
            parent_ok = all(f[1] for f in stack[:-1])
            if body.startswith("ESC_IMAGE_PROFILE =="):
                cond = profile_condition(body, lineno)
            else:
                cond = eval_expr(body, env) if parent_ok else False
            taken = stack[-1][0]
            stack[-1] = [taken or cond, parent_ok and not taken and cond]
            continue
        if stripped == "#else":
            if not stack:
                fail("esc_image_profile.h:%d: #else without #if" % lineno)
            parent_ok = all(f[1] for f in stack[:-1])
            taken = stack[-1][0]
            stack[-1] = [True, parent_ok and not taken]
            continue
        if stripped.startswith("#endif"):
            if not stack:
                fail("esc_image_profile.h:%d: #endif without #if" % lineno)
            stack.pop()
            continue
        if stripped.startswith("#error"):
            if active():
                errors.append((lineno, stripped[6:].strip()))
            continue
        if not active():
            continue
        match = DEFINE_RE.match(line)
        if match:
            name = match.group(1)
            value = match.group(2).strip()
            defines[name] = value
            # Feed plain integer defines back into the environment so a
            # later `#if` in the same header can test them, exactly as the
            # preprocessor would. Sections 4 and 5 do precisely that
            # (e.g. `#if ESC_IMAGE_ISOLATED_UART_LOOP` is only meaningful
            # once the profile block above has defined it).
            if re.fullmatch(r"-?\d+", value):
                env[name] = int(value)

    if stack:
        fail("esc_image_profile.h: %d unterminated #if block(s)" % len(stack))
    return defines, errors


def require_off(value, name, profile, where):
    if value is None:
        fail("%s: %s does not define %s at all" % (where, profile, name))
    if not re.fullmatch(r"\d+", value) or int(value) != 0:
        fail("%s: profile %s must compile %s to 0, got %r"
             % (where, profile, name, value))


def check_production(consts):
    selector_line, selector = active_selector(
        join_continuations(strip_c_comments(read(PROFILE_H)).splitlines()))
    if selector != "ESC_IMAGE_PROFILE_PRODUCTION":
        fail("esc_image_profile.h:%d: the checked-in selector is %s. The source "
             "tree must be left on PRODUCTION -- a profile left behind by an "
             "interrupted tools/build-profile.sh is how a bench image gets "
             "flashed as the factory firmware. Run tools/build-profile.sh "
             "<profile>, or restore the selector by hand."
             % (selector_line, selector))

    defines, _errors = resolve("ESC_IMAGE_PROFILE_PRODUCTION", consts)
    for name in PRODUCTION_ALL_OFF:
        require_off(defines.get(name), name, "production", "esc_image_profile.h")
    for name in PRODUCTION_ALLOWED_NONZERO:
        if name in defines and re.fullmatch(r"\d+", defines[name]) \
                and int(defines[name]) != 0:
            fail("esc_image_profile.h: production sets %s=%s, which is not "
                 "allowed in the factory image" % (name, defines[name]))
    return defines


def check_no_dead_isolated_decls(consts):
    """Flag isolated-UART switches declared inside a *non*-isolated profile.

    Section 4 of the header ends with `#undef` plus a forced `#define 0` for
    ESC_UART_BRINGUP and friends whenever ESC_IMAGE_ISOLATED_UART_LOOP is 0.
    That is deliberate: those switches physically move UART1 onto P3.0/P3.1,
    so a normal profile must never carry them, and the forced 0 makes that
    true no matter what a profile block says.

    The downside is that a typo -- `ESC_UART_BRINGUP 1` typed into the bench
    block -- is then *silently neutralised* instead of reported. Safety holds,
    but the author gets no signal at all. This check restores the signal.
    """
    lines = join_continuations(strip_c_comments(read(PROFILE_H)).splitlines())
    # join_continuations yields [lineno, text] pairs; keep only the text.
    texts = [text for _lineno, text in lines]
    isolated_switches = ("ESC_UART_BRINGUP", "ESC_UART_BRINGUP_P1",
                         "ESC_UART_RAW_RX_ACK", "ESC_UART_RX_PROBE",
                         "ESC_UART_SOFT_TEST")
    for name in sorted(consts):
        defines, _errors = resolve(name, consts)
        if defines.get("ESC_IMAGE_ISOLATED_UART_LOOP") != "0":
            continue
        short = name[len("ESC_IMAGE_PROFILE_"):]
        # Re-walk only this profile's own block to see what it *declared*,
        # as opposed to what survived section 4.
        start = None
        for index, text in enumerate(texts):
            if text.strip().startswith(("#if ", "#elif ")) and \
                    ("ESC_IMAGE_PROFILE == %s" % name) in text:
                start = index
                break
        if start is None:
            continue
        for text in texts[start + 1:]:
            # The profile blocks are ONE `#if` / `#elif` chain closed by a
            # single `#endif`, so a block ends at the next `#elif`/`#else` just
            # as much as at `#endif`. Stopping only at `#endif` would sweep the
            # following blocks' declarations into this one -- which is exactly
            # how BENCH ended up "declaring" ESC_UART_BRINGUP from the
            # UART_BRINGUP block below it.
            if text.strip().startswith(("#elif ", "#else", "#endif")):
                break
            match = DEFINE_RE.match(text)
            if not match or match.group(1) not in isolated_switches:
                continue
            value = match.group(2).strip()
            if value.isdigit() and int(value) != 0:
                fail("esc_image_profile.h: profile %s declares %s=%s, but %s "
                     "is not an isolated-UART profile, so section 4 `#undef`s "
                     "it back to 0. The declaration has no effect and hides "
                     "the mistake -- use an isolated profile, or delete the line."
                     % (short, match.group(1), value, short))


def check_every_profile(consts):
    """Power-stage auto-enable and the header's own guards, for all profiles."""
    rows = []
    for name in sorted(consts):
        defines, errors = resolve(name, consts)
        short = name[len("ESC_IMAGE_PROFILE_"):]
        if errors:
            raise AssertionError(
                "esc_image_profile.h: profile %s trips its own #error guards:\n"
                "  line %d: %s" % (short, errors[0][0], errors[0][1]))
        if defines.get("ESC_POWER_STAGE_ENABLE") != "0":
            fail("esc_image_profile.h: profile %s sets "
                 "ESC_POWER_STAGE_ENABLE=%s. No profile may enable the power "
                 "stage at boot."
                 % (short, defines.get("ESC_POWER_STAGE_ENABLE")))
        for switch in PROFILE_OWNED:
            if switch not in defines:
                fail("esc_image_profile.h: profile %s never defines %s; it "
                     "would silently fall back to the `#ifndef` guard in "
                     "targets.h" % (short, switch))
            if not re.fullmatch(r"\d+", defines[switch]):
                fail("esc_image_profile.h: profile %s defines %s as %r, which "
                     "is not a plain 0/1" % (short, switch, defines[switch]))
        rows.append((short, defines))
    return rows


def require_exact(profile_const, consts, on, off):
    """Assert one profile's effective flag values are exactly `on` / `off`.

    `resolve()` is what makes this an assertion about the compiled image
    rather than about the text: it walks the header's conditionals, so a
    value sitting in a branch that does not apply for this profile does not
    count, and a duplicate `#define` later in the active branch wins (and
    therefore fails here when it disagrees).
    """
    short = profile_const[len("ESC_IMAGE_PROFILE_"):]
    defines, _errors = resolve(profile_const, consts)
    for name in on:
        value = defines.get(name)
        if value != "1":
            fail("esc_image_profile.h: profile %s must compile %s to 1, got %r. "
                 "That switch is part of this profile's documented purpose."
                 % (short, name, value))
    for name in off:
        require_off(defines.get(name), name, short, "esc_image_profile.h")
    return defines


def check_service_and_bench(consts):
    """Pin the service and bench mappings from the brief.

    production being all-off is not sufficient.  These two profiles are
    where a mistake actually hurts: a service image that quietly gained
    ESC_MOTOR_TEST_ENABLE would give a technician a motor-test build with no
    bench marking, and a bench image that lost ESC_POWER_STAGE_ENABLE=0
    semantics would enable the gate drivers at boot on an un-propelled
    board.  Both are asserted explicitly here.
    """
    service = require_exact("ESC_IMAGE_PROFILE_SERVICE", consts,
                            on=SERVICE_ON, off=SERVICE_OFF)
    bench = require_exact("ESC_IMAGE_PROFILE_BENCH", consts,
                          on=SERVICE_ON + BENCH_EXTRA_ON, off=BENCH_OFF)
    timing = require_exact("ESC_IMAGE_PROFILE_TIMING", consts,
                           on=TIMING_ON, off=TIMING_OFF)

    # Belt and braces: bench must be service plus motor test, never service
    # minus something.  This catches a future edit that, say, drops
    # ESC_BOOT_TRACE from bench while leaving every individual pin satisfied.
    #
    # The timing profile is pinned for the same reason: it is the image the
    # 20kHz load budget gets read off, so both its probe switch and the
    # console it must *not* have are assertions, not suggestions.
    drift = sorted(n for n in SERVICE_ON
                   if service.get(n) == "1" and bench.get(n) != "1")
    if drift:
        fail("esc_image_profile.h: bench is defined as service plus %s, but "
             "bench drops %s relative to service"
             % (", ".join(BENCH_EXTRA_ON), ", ".join(drift)))
    return service, bench, timing


def check_targets_unguarded(consts):
    """targets.h must not hard-define a profile-owned switch."""
    lines = join_continuations(strip_c_comments(read(TARGETS_H)).splitlines())
    guards = []          # names currently under an `#ifndef <name>`
    guarded_defines = {}  # name -> [values]
    for lineno, line in lines:
        stripped = line.strip()
        if stripped.startswith("#ifndef "):
            guards.append(stripped[len("#ifndef "):].strip())
            continue
        if stripped.startswith("#if"):
            guards.append(None)
            continue
        if stripped.startswith("#endif"):
            if guards:
                guards.pop()
            continue
        match = DEFINE_RE.match(line)
        if not match or match.group(1) not in PROFILE_OWNED:
            continue
        name = match.group(1)
        # Only the innermost open guard decides. targets.h nests every
        # switch inside the file's own `#ifndef INC_TARGET_H_` and then
        # inside `#ifdef AM32REF_8051U`, so the stack is naturally deeper
        # than one; what matters is that the *nearest* enclosing guard is
        # `#ifndef <same name>`, i.e. a redefinition can only happen when
        # the profile header did not define it.
        expected_guard = bool(guards) and guards[-1] == name
        guarded_defines.setdefault(name, []).append((lineno, match.group(2),
                                                      expected_guard))
    for name, entries in sorted(guarded_defines.items()):
        for lineno, value, expected_guard in entries:
            if not expected_guard:
                fail("targets.h:%d: `#define %s %s` is not inside an "
                     "`#ifndef %s` guard. esc_image_profile.h is included at the "
                     "top of targets.h, so any unguarded define here would "
                     "silently beat the profile."
                     % (lineno, name, value, name))


def check_build_helper(consts):
    """Every profile constant must be reachable from build-profile.sh."""
    text = read(BUILD_PROFILE_SH)
    # Matches the `case` arms in profile_const(), e.g.
    #     production)        echo PRODUCTION ;;
    mapping = dict(re.findall(
        r"^\s+([a-z0-9-]+)\)\s+echo\s+([A-Z0-9_]+)\s*;;\s*$", text, re.M))
    if not mapping:
        fail("build-profile.sh: could not find the profile mapping table")
    # build-profile.sh stores the bare suffix (PRODUCTION, BENCH, ...);
    # the header defines the full constant name.
    full = {"ESC_IMAGE_PROFILE_" + suffix: name for name, suffix in mapping.items()}
    for name, suffix in sorted(mapping.items()):
        if "ESC_IMAGE_PROFILE_" + suffix not in consts:
            fail("build-profile.sh maps %r to ESC_IMAGE_PROFILE_%s, which "
                 "esc_image_profile.h does not define" % (name, suffix))
    missing = sorted(name[len("ESC_IMAGE_PROFILE_"):] for name in consts
                     if name not in full)
    if missing:
        fail("build-profile.sh cannot build profile(s) %s; add them to the "
             "mapping table so every profile stays reachable"
             % ", ".join(missing))
    return mapping


def main():
    parser = argparse.ArgumentParser(
        description="Verify the checked-in AM32 ESC image profile.")
    parser.add_argument("--quiet", action="store_true",
                        help="only print the verdict line")
    args = parser.parse_args()

    lines = join_continuations(strip_c_comments(read(PROFILE_H)).splitlines())
    consts = parse_constants(lines)

    production = check_production(consts)
    service, bench, timing = check_service_and_bench(consts)
    rows = check_every_profile(consts)
    check_no_dead_isolated_decls(consts)
    check_targets_unguarded(consts)
    mapping = check_build_helper(consts)

    if not args.quiet:
        print("profile header: %s" % PROFILE_H.relative_to(ROOT))
        print("  checked-in selector: PRODUCTION (required)")
        print("  locked profiles (effective values, not header text):")
        for label, values, on in (("production", production, ()),
                                  ("service", service, SERVICE_ON),
                                  ("bench", bench,
                                   SERVICE_ON + BENCH_EXTRA_ON),
                                  ("timing", timing, TIMING_ON)):
            on_txt = ",".join(on) if on else "(none)"
            print("    %-10s on: %-96s off: all others"
                  % (label, on_txt))
        print("  profiles resolved: %s" % ", ".join(short for short, _ in rows))
        print("  build-profile.sh entries: %s"
              % ", ".join("%s->%s" % (k, v) for k, v in sorted(mapping.items())))
        header = "  %-22s %s" % ("flag", " ".join("%-9s" % s for s, _ in rows))
        print(header)
        for name in PROFILE_OWNED:
            cells = " ".join("%-9s" % d.get(name, "?") for _s, d in rows)
            print("  %-22s %s" % (name, cells))

    print("image-profile checks: PASS")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as exc:
        print("image-profile checks: FAIL: %s" % exc, file=sys.stderr)
        raise SystemExit(1)
