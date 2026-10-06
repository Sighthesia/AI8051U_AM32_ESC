# Task 7 Report: Final Dual-Target Image Gates and Port Documentation

Date: 2026-10-07

## Outcome

Implemented a strict Intel HEX/MAP gate in `tools/verify-esc-image.py`, added the netlist pin map, synchronized the protocol/function matrices, and updated `AGENTS.md` and the spec contract. Existing hardware safety constraints and all prior source/profile/protocol assertions were retained. `verify-esc-build-contract.py` was not weakened or modified.

The image gate parses Intel HEX framing/checksums and rejects extended-address records, duplicate and zero-length data records, malformed/repeated/early EOF, requires the reset LJMP at relative offset 0, checks only vectors 1/4/5/20/21 at `base + 8*n + 3`, verifies erased vector slot padding, enforces the 34KB IROM bound, and requires exact equality between MAP loadable CODE/HCONST address sets and rebased HEX data addresses. Required `--target` checks the MAP linker output and canonical HEX/MAP filenames; the active source selector/profile contract is checked separately. The HEX has no embedded node identity marker, so node identity is not claimed from HEX contents. MAP symbols establish only the production-versus-debug-console capability, not the identity of every non-production profile.

Documentation now records MCU package pads, package pin numbers, net names, functions, firmware owners and validation methods. It explicitly calls out comparator-only BEMF, P3.0/P3.1 remaining ISP, nine-byte throttle frames, addressed-only replies and silent broadcasts. The function matrix includes AM32 source and destination ranges. Repository instructions no longer present `build-bench.sh` as a fixed-duty motor-test image; bench and full-bringup remain service console aliases only.

## Verification

All requested automated checks passed:

- `tools/build-app.sh`: AM32 and AM32_B each built with 0 errors.
- `python3 tools/verify-app-project.py`
- `python3 tools/verify-esc-build-contract.py --source-only`
- `python3 tools/verify-esc-build-contract.py --build-log AM32=app/Objects/AM32_AI8051U.build_log.htm --build-log AM32_B=app/Objects/AM32_AI8051U_b.build_log.htm`
- `python3 tools/verify-esc-image.py --target AM32 app/Objects/AM32_AI8051U.hex app/Listings/AM32_AI8051U.map`
- `python3 tools/verify-esc-image.py --target AM32_B app/Objects/AM32_AI8051U_b.hex app/Listings/AM32_AI8051U_b.map`
- `python3 tools/test-verify-esc-image.py` (HEX/MAP negative selftests)
- `python3 tools/verify-isr-vectors.py`
- `python3 tools/verify-isr-shared-state.py --selftest` and baseline
- `python3 tools/verify-esc-protocol.py`
- `python3 tools/verify-am32-function-matrix.py`
- `python3 tools/verify-image-profile.py`
- `python3 tools/test-build-profile.py`
- `python3 -m py_compile tools/*.py`
- `git diff --check`

Each target emitted 37 linker warnings: 32 L16 uncalled segments and 5 L30 vector-slot overlap warnings. The build log parser verified zero C compiler warnings for both targets. Each production HEX contained 9706 data bytes, reached relative offset `0x35DB`, remained inside the 34KB region, and passed reset/vector/slot-tail/address-exact MAP pairing checks. Both targets had the expected canonical output and production profile. `app/Objects/` and `app/Listings/` are ignored and were not staged.

## Task 7 Round 1 Review Fixes

1. AC-06 is split: AC-06a records completed parser/invalid-frame host validation;
   AC-06b remains unchecked for physical two-node broadcast/electrical testing.
2. HEX/MAP pairing compares the complete set of loadable CODE/HCONST MAP
   addresses with every HEX data address rebased by `0xFF0000`, after checking
   segment ranges, overlap, extent, and agreement with Program Size totals.
   Canonical target names, linker output target identity, active profile selector
   and linked console marker are checked. Existing checksum, relative-address,
   reset, vector, slot-tail and IROM checks remain.
3. The new image-verifier host suite checks same-size wrong-address pairings,
   duplicate addresses, zero-length data records, duplicate/invalid/missing EOF,
   data after EOF, bad checksums and overlapping MAP segments.
4. The design status is “confirmed, implementation in progress”; physical
   hardware validation remains explicitly incomplete. Repository guidance was
   checked against the current tree; the user deletion and `docs/ref/**` were
   preserved.

## Round 1 Verification

Round 1 gates completed:

- `verify-app-project.py`: PASS.
- `verify-esc-build-contract.py --source-only`: PASS; 14 production switches off.
- `verify-esc-build-contract.py --build-log ...`: PASS for A/B; compile warnings 0, L16=32, L30=5 per target.
- `verify-esc-image.py --target AM32|AM32_B`: PASS; 9706 HEX data addresses, exact CODE/HCONST address set, reset/vector/slot-tail/IROM checks, output target and production marker.
- `verify-esc-protocol.py`, `verify-am32-function-matrix.py`, `verify-image-profile.py`, `test-build-profile.py`: PASS.
- `verify-isr-vectors.py`, shared-state baseline and `--selftest`: PASS; 10 mutations rejected.
- `test-verify-esc-image.py`: PASS; 10 positive/negative parser and pairing cases.
- `python3 -m py_compile tools/*.py`: PASS.
- `git diff --check`: PASS.

Complete build logs are retained at:

- `.superpowers/sdd/2026-10-06-seekfree-am32-dual-esc-port/task-7-round1-AM32.log`
- `.superpowers/sdd/2026-10-06-seekfree-am32-dual-esc-port/task-7-round1-AM32_B.log`

## Physical Validation Not Performed

No hardware measurements were available in this task. External crystal startup/frequency; UART signal levels and REN recovery; single-node replies and two-node silent-broadcast behavior; PWM waveforms, dead time and COM timing; P4.5 virtual-neutral/comparator operation; ADC current/voltage scaling; 20kHz CPU load; physical nFAULT lockout; and motor behavior remain unverified. Static checks and host protocol tests do not establish these electrical/runtime properties.

## Preserved Workspace State

The pre-existing deletion `D docs/bringup/ai8051u-am32-validation.md` was preserved. No files under `docs/ref/**` were changed. The pre-existing SDD `progress.md` modification was left intact and excluded from this task commit.

## Round 1 Review Fixes

- `--target AM32|AM32_B` is now mandatory. The gate rejects an invocation without it, validates the canonical filename pair, and checks the MAP's linker output name against the requested target.
- The gate no longer describes HEX as carrying node/profile identity. HEX validation covers content/address/layout/vector correctness; target identity is jointly checked using the MAP linker output, canonical filenames, and source selector/profile capability.
- The linked `debugUartPoll` marker now asserts only production versus service-console capability. Bench/full-bringup aliases are not inferred to be identical profiles; their selected profile and switches are validated through the active source selector.
- Added CLI negatives for omitted target, AM32 MAP paired with AM32_B target files, and incorrect MAP linker output. Existing 10 HEX/MAP boundary cases remain.

Round 1 verification: image tests PASS (13 positive/negative cases); both required-target image gates PASS; app/project, source build-contract, ISR vectors, ISR shared-state baseline and selftest, protocol, function matrix, profile, Python compilation, and `git diff --check` PASS. Generated `app/Objects` and `app/Listings` remain ignored. Existing user deletion and `progress.md` changes are preserved and excluded from the fix commit.
