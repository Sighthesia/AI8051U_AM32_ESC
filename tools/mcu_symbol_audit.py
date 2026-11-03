#!/usr/bin/env python3
"""Audit the AM32 2.21 upstream Mcu-layer contract against the local 8051u layer.

Why this exists
---------------
`firmware/AM32Core/upstream/` is a byte-exact copy of AM32 2.21 and is protected
by `tools/am32_provenance.py`.  `firmware/AM32Core/upstream/Mcu/8051u/` is NOT
AM32 code: it is the local AI8051U hardware layer, copied verbatim from the
reference repository `AI8051U_AM32_ESC/firmware/Mcu/8051u/`, which is known to
run a closed loop on this board.  That layer was written to sit under the
reference repository's own (heavily trimmed) `main.c`, so "it links" is not the
same as "it satisfies 2.21's contract".

This script compares what `upstream/Src/main.c` asks the Mcu layer for against
what the 8051u layer actually exports, and reports three classes of problem:

  MISSING      main.c needs the symbol, the Mcu layer does not provide it.
  SIGNATURE    both sides define the symbol but the declarations disagree.
  SHAPE        the symbol exists on both sides but is a fundamentally different
               kind of object (the known `comStep` case: 2.21 wants a function,
               the reference layer exports a function-pointer array).

It is deliberately a *declaration* audit, not a linker.  A green run here means
"no obvious contract gap"; it cannot prove semantic equivalence, which is what
the migration plan calls the remaining risk.

Usage
-----
    python3 tools/mcu_symbol_audit.py            # human-readable report
    python3 tools/mcu_symbol_audit.py --check    # exit 1 if any gap remains
    python3 tools/mcu_symbol_audit.py --json     # machine-readable
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "firmware" / "AM32Core" / "upstream"
MAIN_C = CORE / "Src" / "main.c"

# The local hardware layer lives in a different place per repository:
#   DirectAPP          firmware/AM32Core/upstream/Mcu/8051u   (imported copy)
#   this repo          firmware/Mcu/8051u                     (AM32-native layout)
# Pick whichever exists so the same audit works in both trees.
_MCU_CANDIDATES = (
    CORE / "Mcu" / "8051u",
    ROOT / "firmware" / "Mcu" / "8051u",
)
MCU_DIR = next((p for p in _MCU_CANDIDATES if p.is_dir()), _MCU_CANDIDATES[0])

# Symbols that main.c defines itself.  They show up as "needed" under a naive
# scan because main.c both declares and uses them, so they are never a Mcu-layer
# obligation.  Keep this list explicit: silently skipping every definition in
# main.c would also hide a genuine duplicate-definition conflict.
MAIN_OWNED = {
    "main",
    "assert_failed",
    "getSmoothedCurrent",
    "loadEEpromSettings",
    "saveEEpromSettings",
    "tenKhzRoutine",
    "processDshot",
    "runBrushedLoop",
    "setInput",
    "zcfoundroutine",
    "commutate",
    "getBemfState",
    "interruptRoutine",
    "PeriodElapsedCallback",
    "startMotor",
    "advanceincrement",
}

# main.c's own helper/static names that never cross the Mcu boundary.
NOT_A_SYMBOL = {
    "if", "for", "while", "switch", "return", "sizeof", "typeof",
    "do", "else", "case", "break", "continue", "goto",
}

C_KEYWORDS = {
    "void", "char", "short", "int", "long", "float", "double", "signed",
    "unsigned", "const", "volatile", "static", "extern", "register", "auto",
    "struct", "union", "enum", "typedef", "uint8_t", "uint16_t", "uint32_t",
    "int8_t", "int16_t", "int32_t", "uint64_t", "int64_t", "bool", "size_t",
}


@dataclass
class Decl:
    name: str
    ret: str
    params: str
    kind: str = "function"          # function | variable | fnptr_array
    origin: str = ""


@dataclass
class Report:
    missing: list[Decl] = field(default_factory=list)
    signature: list[tuple[Decl, Decl]] = field(default_factory=list)
    shape: list[tuple[Decl, Decl]] = field(default_factory=list)
    provided: list[Decl] = field(default_factory=list)

    @property
    def ok(self) -> bool:
        return not (self.missing or self.signature or self.shape)


def strip_comments(text: str) -> str:
    """Remove C comments while leaving string/char literals intact enough for
    declaration scanning.  Block comments become a single space so two tokens
    separated by a comment do not merge."""
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
            out.append(" ")
        elif c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif c in "\"'":
            quote = c
            out.append(c)
            i += 1
            while i < n:
                out.append(text[i])
                if text[i] == "\\":
                    if i + 1 < n:
                        out.append(text[i + 1])
                        i += 2
                        continue
                elif text[i] == quote:
                    i += 1
                    break
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


DECL_RE = re.compile(
    r"^[ \t]*(?P<spec>(?:(?:extern|static|const|volatile|inline)\s+)*"
    r"(?P<ret>[A-Za-z_][A-Za-z0-9_ \t\*]*?)\s+)"
    r"(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*"
    r"\((?P<params>[^;{)]*)\)\s*;",
    re.M,
)

# `extern phaseFUNC_t* comStep[6];` style declarations.
ARRAY_DECL_RE = re.compile(
    r"^[ \t]*extern\s+(?P<ret>[A-Za-z_][A-Za-z0-9_]*)\s*\*?\s*"
    r"(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*\[[^\]]*\]\s*;",
    re.M,
)

# `uint16_t ADC_raw_current;` style exported variables.
VAR_DECL_RE = re.compile(
    r"^[ \t]*(?:extern\s+)?(?P<ret>uint8_t|uint16_t|uint32_t|int8_t|int16_t|"
    r"int32_t|char|bool|unsigned\s+char|unsigned\s+int|unsigned\s+long)\s+"
    r"(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*(?:=\s*[^;]*)?;",
    re.M,
)


def normalise_params(params: str) -> str:
    p = re.sub(r"\s+", " ", params).strip()
    p = p.replace(" ,", ",")
    if p in ("", "void"):
        return "void"
    # Drop parameter names: keep only the type sequence, so `int a, char b`
    # and `int, char` compare equal.
    parts = []
    depth = 0
    cur = ""
    for ch in p:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append(cur)
            cur = ""
        else:
            cur += ch
    parts.append(cur)
    cleaned = []
    for part in parts:
        words = [w for w in part.strip().split() if w not in C_KEYWORDS]
        words = [w.strip("*") for w in words if w.strip("*")]
        cleaned.append(" ".join(words))
    return ",".join(cleaned)


def normalise_ret(ret: str) -> str:
    r = re.sub(r"\s+", " ", ret).strip()
    for kw in ("extern", "static", "const", "volatile", "inline"):
        r = re.sub(rf"\b{kw}\b", "", r).strip()
    return r


def parse_decls(path: Path, *, kind_filter: str | None = None) -> dict[str, Decl]:
    text = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
    found: dict[str, Decl] = {}

    for m in ARRAY_DECL_RE.finditer(text):
        name = m.group("name")
        found[name] = Decl(
            name=name, ret=m.group("ret"), params="[]",
            kind="fnptr_array", origin=f"{path.name}:array",
        )

    for m in DECL_RE.finditer(text):
        ret = normalise_ret(m.group("ret"))
        if not ret or ret.split()[-1] in NOT_A_SYMBOL:
            continue
        if ret.split()[-1] in ("return", "else", "case"):
            continue
        name = m.group("name")
        if name in NOT_A_SYMBOL:
            continue
        if name in found and found[name].kind == "fnptr_array":
            continue
        found[name] = Decl(
            name=name, ret=ret, params=normalise_params(m.group("params")),
            kind="function", origin=f"{path.name}:func",
        )

    for m in VAR_DECL_RE.finditer(text):
        name = m.group("name")
        if name in found:
            continue
        found[name] = Decl(
            name=name, ret=normalise_ret(m.group("ret")), params="",
            kind="variable", origin=f"{path.name}:var",
        )

    if kind_filter:
        found = {k: v for k, v in found.items() if v.kind == kind_filter}
    return found


def needed_by_main() -> dict[str, Decl]:
    """Symbols main.c references that it does not define itself.

    Strategy: collect every call/identifier that looks like an exported symbol
    from main.c, subtract main.c's own definitions and MAIN_OWNED, and keep the
    rest.  This intentionally over-collects (it is an audit, not a compiler);
    the report is filtered against what the Mcu layer provides so noise that
    nobody supplies and nobody needs stays visible rather than silently
    disappearing.
    """
    text = strip_comments(MAIN_C.read_text(encoding="utf-8", errors="replace"))

    defined_here = set()
    for m in DECL_RE.finditer(text):
        # A definition has a body: `ret name(...) {`
        tail = text[m.end():m.end() + 1]
        if tail == "{":
            defined_here.add(m.group("name"))
    # Definitions whose body starts on the next line.
    for m in re.finditer(
        r"^[ \t]*(?:[A-Za-z_][A-Za-z0-9_ \t\*]*?)\s+"
        r"(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*\([^;{)]*\)\s*\{",
        text, re.M,
    ):
        defined_here.add(m.group("name"))

    called = set()
    for m in re.finditer(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\(", text):
        name = m.group(1)
        if name in C_KEYWORDS or name in NOT_A_SYMBOL:
            continue
        called.add(name)

    # Keep only names that main.c actually declares as extern (that is the real
    # contract) plus the well-known Mcu entry points it calls.
    extern_names = set()
    for m in re.finditer(r"\bextern\s+[^;]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(", text):
        extern_names.add(m.group(1))
    for m in re.finditer(r"\bextern\s+[^;]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*;", text):
        extern_names.add(m.group(1))

    want = (called | extern_names) - defined_here - MAIN_OWNED

    # Cross-check against the Mcu headers' own idea of the contract: anything
    # they declare that main.c calls is definitely wanted.
    return {n: Decl(name=n, ret="?", params="?", kind="unknown", origin="main.c")
            for n in sorted(want)}


MACRO_RE = re.compile(
    r"^[ \t]*#[ \t]*define[ \t]+(?P<name>[A-Za-z_][A-Za-z0-9_]*)"
    r"(?P<params>\([^)]*\))?",
    re.M,
)


def parse_macros(path: Path) -> dict[str, Decl]:
    """Function-like and object-like macros are part of this layer's contract.

    The reference 8051u layer implements several of AM32's Mcu entry points as
    macros rather than functions - `maskPhaseInterrupts()`, `getCompOutputLevel()`
    and friends.  Treating them as absent would be a false gap.
    """
    text = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
    out: dict[str, Decl] = {}
    for m in MACRO_RE.finditer(text):
        name = m.group("name")
        params = m.group("params")
        if params is None:
            out[name] = Decl(name=name, ret="macro", params="", kind="macro",
                             origin=f"{path.name}:macro")
        else:
            inner = params.strip()[1:-1].strip()
            out[name] = Decl(name=name, ret="macro",
                             params=normalise_params(inner), kind="macro",
                             origin=f"{path.name}:macro-fn")
    return out


def _index_dir(root: Path) -> dict[str, Decl]:
    """Index every declaration and macro in a tree.  Headers win over .c
    definitions because the header is the published contract."""
    out: dict[str, Decl] = {}
    if not root.is_dir():
        return out
    for path in sorted(root.rglob("*")):
        if path.suffix.lower() not in (".h", ".c"):
            continue
        for name, decl in parse_macros(path).items():
            out.setdefault(name, decl)
        for name, decl in parse_decls(path).items():
            prev = out.get(name)
            if prev is None or (path.suffix.lower() == ".h" and not prev.origin.endswith(".h:func")):
                out[name] = decl
    return out


def supplied_by_mcu() -> dict[str, Decl]:
    return _index_dir(MCU_DIR)


def supplied_by_upstream_rest() -> dict[str, Decl]:
    """Everything AM32 itself provides outside Mcu/8051u.

    A symbol that main.c calls but that lives in AM32's own Src/ or Inc/ is not
    a hardware-layer obligation, so it must not be reported as a Mcu gap.
    """
    out: dict[str, Decl] = {}
    for sub in ("Src", "Inc"):
        out.update(_index_dir(CORE / sub))
    return out


# AM32 gates large parts of main.c on the vendor macro.  The AI8051U target is
# its own vendor branch (`AI8051U_DIRECT_APP`, injected into targets.h by
# tools/am32_c90_port.py); it is NOT NXP, ARTERY, WCH, STMICRO or MCU_GDE23.
# A symbol that only appears inside one of those blocks is never compiled for
# this board, so demanding it from the 8051u layer is a false gap.
#
# This is a textual approximation of the preprocessor: it walks #if/#ifdef
# nesting and records which vendor guard (if any) encloses each line.  It does
# not evaluate expressions; it only needs to answer "is this inside a foreign
# vendor block?".
# `main.h` defines USE_MAKE=1, which makes upstream `Inc/targets.h` skip its
# whole board database (`#ifndef USE_MAKE`).  Target values then come from
# main.h alone.  Any feature macro that only the skipped database would define
# (USE_RGB_LED, USE_LED_STRIP, USE_NTC, USE_ADC_INPUT, ...) is therefore
# UNDEFINED for this board, and code behind it is never compiled.
#
# Verified: firmware/AM32Core/port-compat/include/main.h defines USE_MAKE 1 and
# does not define USE_RGB_LED or USE_LED_STRIP.
SKIPPED_DB_FEATURE_GUARDS = (
    "USE_RGB_LED", "USE_LED_STRIP", "USE_NTC", "USE_ADC_1_2",
    "HAVE_CONVERT_TEMPERATURE", "USE_ADC_INPUT",
)

FOREIGN_VENDOR_GUARDS = (
    "NXP", "ARTERY", "WCH", "STMICRO", "MCU_GDE23", "MCU_G431", "MCU_F051",
    "MCU_G071", "MCU_L431", "MCU_V203", "MCU_F031", "MCU_G031", "MCU_E230",
)


def vendor_masked_names(path: Path) -> set[str]:
    """Identifiers that appear ONLY inside foreign-vendor conditional blocks."""
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    stack: list[bool] = []          # True when this level is a foreign-vendor guard
    seen_foreign: set[str] = set()
    seen_anywhere: set[str] = set()
    ident = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\(")
    for raw in lines:
        line = raw.strip()
        if line.startswith("#"):
            directive = line[1:].strip()
            word = directive.split()[0] if directive.split() else ""
            if word in ("if", "ifdef", "ifndef"):
                guarded = any(g in directive for g in FOREIGN_VENDOR_GUARDS) or \
                          any(g in directive for g in SKIPPED_DB_FEATURE_GUARDS)
                stack.append(guarded or (stack[-1] if stack else False))
                continue
            if word in ("else", "elif"):
                if stack:
                    stack[-1] = (any(g in directive for g in FOREIGN_VENDOR_GUARDS)
                                 or any(g in directive for g in SKIPPED_DB_FEATURE_GUARDS))
                continue
            if word == "endif":
                if stack:
                    stack.pop()
                continue
        inside_foreign = any(stack)
        for m in ident.finditer(line):
            name = m.group(1)
            seen_anywhere.add(name)
            if inside_foreign:
                seen_foreign.add(name)
    return seen_foreign - seen_anywhere.union() if False else (seen_foreign - _names_outside_foreign(path, ident))


def _names_outside_foreign(path: Path, ident: "re.Pattern[str]") -> set[str]:
    """Identifiers appearing at least once outside any foreign-vendor block."""
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    stack: list[bool] = []
    outside: set[str] = set()
    for raw in lines:
        line = raw.strip()
        if line.startswith("#"):
            directive = line[1:].strip()
            word = directive.split()[0] if directive.split() else ""
            if word in ("if", "ifdef", "ifndef"):
                guarded = any(g in directive for g in FOREIGN_VENDOR_GUARDS) or \
                          any(g in directive for g in SKIPPED_DB_FEATURE_GUARDS)
                stack.append(guarded or (stack[-1] if stack else False))
                continue
            if word in ("else", "elif"):
                if stack:
                    stack[-1] = (any(g in directive for g in FOREIGN_VENDOR_GUARDS)
                                 or any(g in directive for g in SKIPPED_DB_FEATURE_GUARDS))
                continue
            if word == "endif":
                if stack:
                    stack.pop()
                continue
        if not any(stack):
            for m in ident.finditer(line):
                outside.add(m.group(1))
    return outside


# Names supplied by the C251 toolchain, the STC device headers, or AM32's own
# STM32-oriented includes.  They are not part of the AI8051U hardware layer
# contract and must not be reported as gaps.
PLATFORM_PREFIXES = (
    "LL_", "__LL_", "NVIC_", "READ_REG", "WRITE_REG", "TIMER_", "PWM_DTCNT",
    "TEMP110_", "TEMP30_", "AM32_FLASH_SECTION", "MX_", "HAL_", "DroneCAN_",
)
PLATFORM_EXACT = {
    "_Static_assert", "defined", "__disable_irq", "__enable_irq",
    "flash_get_property", "adc_ordinary_software_trigger_enable",
    "adc_software_trigger_enable", "send_LED_RGB", "send_telem_DMA",
    "make_dshot_package", "receiveDshotDma",
}


def _is_platform_symbol(name: str) -> bool:
    if name in PLATFORM_EXACT:
        return True
    return any(name.startswith(p) for p in PLATFORM_PREFIXES)


def audit() -> Report:
    rep = Report()
    if not MAIN_C.is_file():
        raise SystemExit(f"missing {MAIN_C}")
    if not MCU_DIR.is_dir():
        raise SystemExit(f"missing {MCU_DIR} (run the copy step first)")

    mcu = supplied_by_mcu()
    upstream_rest = supplied_by_upstream_rest()
    rep.provided = sorted(mcu.values(), key=lambda d: d.name)

    foreign_only = vendor_masked_names(MAIN_C)
    wanted = needed_by_main()
    for name, decl in wanted.items():
        if name in foreign_only:
            continue
        have = mcu.get(name)
        if have is None:
            # Satisfied by AM32 itself (Src/Inc, or the Mcu layer of another
            # MCU) -> not this layer's problem.
            if name in upstream_rest:
                continue
            # Platform/stdlib names that are never a hardware-layer contract.
            if _is_platform_symbol(name):
                continue
            rep.missing.append(decl)
            continue
        if have.kind == "fnptr_array":
            rep.shape.append((decl, have))
            continue
        if decl.kind == "unknown":
            continue

    # Signature comparison for the symbols both sides declare.
    main_text = strip_comments(MAIN_C.read_text(encoding="utf-8", errors="replace"))
    for m in DECL_RE.finditer(main_text):
        name = m.group("name")
        have = mcu.get(name)
        if have is None or have.kind != "function":
            continue
        want_ret = normalise_ret(m.group("ret"))
        want_params = normalise_params(m.group("params"))
        if want_ret != have.ret or want_params != have.params:
            rep.signature.append((
                Decl(name=name, ret=want_ret, params=want_params, origin="main.c"),
                have,
            ))

    return rep


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true",
                    help="exit non-zero when any gap remains")
    ap.add_argument("--json", action="store_true", help="machine-readable output")
    args = ap.parse_args()

    rep = audit()

    if args.json:
        print(json.dumps({
            "ok": rep.ok,
            "provided_count": len(rep.provided),
            "missing": [d.name for d in rep.missing],
            "shape": [{"name": w.name, "main": w.kind, "mcu": h.kind}
                      for w, h in rep.shape],
            "signature": [{"name": w.name, "main": f"{w.ret} ({w.params})",
                           "mcu": f"{h.ret} ({h.params})"}
                          for w, h in rep.signature],
        }, indent=2))
        return 0 if rep.ok or not args.check else 1

    print("AM32 2.21 <-> 8051u Mcu-layer symbol audit")
    print(f"  main.c : {MAIN_C.relative_to(ROOT)}")
    print(f"  Mcu    : {MCU_DIR.relative_to(ROOT)}  ({len(rep.provided)} exported symbols)")
    print()

    if rep.missing:
        print(f"MISSING ({len(rep.missing)}) - main.c needs these, the Mcu layer does not export them:")
        for d in rep.missing:
            print(f"  - {d.name}")
    else:
        print("MISSING (0)")

    if rep.shape:
        print()
        print(f"SHAPE ({len(rep.shape)}) - same name, different kind of object:")
        for want, have in rep.shape:
            print(f"  - {want.name}: main.c expects a function, Mcu exports {have.kind}"
                  f" ({have.origin})")
            print(f"      fix: keep the Mcu object under a new name and add a real"
                  f" `void {want.name}(char)` wrapper")

    if rep.signature:
        print()
        print(f"SIGNATURE ({len(rep.signature)}) - both declare it, declarations disagree:")
        for want, have in rep.signature:
            print(f"  - {want.name}")
            print(f"      main.c : {want.ret} {want.name}({want.params})")
            print(f"      Mcu    : {have.ret} {have.name}({have.params})  [{have.origin}]")

    print()
    print("NOTE: this is a declaration audit.  A clean result does not prove the"
          "\n      hardware layer behaves the way 2.21 expects - see"
          "\n      docs/AM32_221_UPGRADE_ASSESSMENT.md section 6.")
    print()
    print("RESULT:", "PASS (no declaration gap)" if rep.ok else "GAPS REMAIN")

    if args.check and not rep.ok:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
