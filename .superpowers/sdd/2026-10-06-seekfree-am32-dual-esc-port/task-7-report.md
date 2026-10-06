# Task 7 Report: Final Dual-Target Image Gates and Port Documentation

Date: 2026-10-07

## Outcome

Implemented a strict Intel HEX/MAP gate in `tools/verify-esc-image.py`, added the netlist pin map, synchronized the protocol/function matrices, and updated `AGENTS.md` and the spec contract. Existing hardware safety constraints and all prior source/profile/protocol assertions were retained. `verify-esc-build-contract.py` was not weakened or modified.

The image gate parses Intel HEX framing/checksums and rejects extended-address records, requires the reset LJMP at relative offset 0, checks only vectors 1/4/5/20/21 at `base + 8*n + 3`, verifies erased vector slot padding, enforces the 34KB IROM bound, pairs HEX data size to MAP `code + const`, checks profile symbols/selector and can require canonical target filenames with `--target AM32|AM32_B`.

Documentation now records MCU package pads, package pin numbers, net names, functions, firmware owners and validation methods. It explicitly calls out comparator-only BEMF, P3.0/P3.1 remaining ISP, nine-byte throttle frames, addressed-only replies and silent broadcasts. The function matrix includes AM32 source and destination ranges. Repository instructions no longer present `build-bench.sh` as a fixed-duty motor-test image; bench and full-bringup remain service console aliases only.

## Verification

All requested automated checks passed:

- `tools/build-app.sh`: AM32 and AM32_B each built with 0 errors.
- `python3 tools/verify-app-project.py`
- `python3 tools/verify-esc-build-contract.py --source-only`
- `python3 tools/verify-esc-build-contract.py --build-log AM32=app/Objects/AM32_AI8051U.build_log.htm --build-log AM32_B=app/Objects/AM32_AI8051U_b.build_log.htm`
- `python3 tools/verify-esc-image.py --target AM32 app/Objects/AM32_AI8051U.hex app/Listings/AM32_AI8051U.map`
- `python3 tools/verify-esc-image.py --target AM32_B app/Objects/AM32_AI8051U_b.hex app/Listings/AM32_AI8051U_b.map`
- `python3 tools/verify-isr-vectors.py`
- `python3 tools/verify-isr-shared-state.py --selftest` and baseline
- `python3 tools/verify-esc-protocol.py`
- `python3 tools/verify-am32-function-matrix.py`
- `python3 tools/verify-image-profile.py`
- `python3 tools/test-build-profile.py`
- `python3 -m py_compile tools/*.py`
- `git diff --check`

Each target emitted 37 linker warnings: 32 L16 uncalled segments and 5 L30 vector-slot overlap warnings. The build log parser verified zero C compiler warnings for both targets. Each production HEX contained 9706 data bytes, reached relative offset `0x35DB`, remained inside the 34KB region, and passed reset/vector/slot-tail/MAP pairing checks. Both targets had the expected canonical output and production profile. `app/Objects/` and `app/Listings/` are ignored and were not staged.

## Physical Validation Not Performed

No hardware measurements were available in this task. External crystal startup/frequency; UART signal levels and REN recovery; single-node replies and two-node silent-broadcast behavior; PWM waveforms, dead time and COM timing; P4.5 virtual-neutral/comparator operation; ADC current/voltage scaling; 20kHz CPU load; physical nFAULT lockout; and motor behavior remain unverified. Static checks and host protocol tests do not establish these electrical/runtime properties.

## Preserved Workspace State

The pre-existing deletion `D docs/bringup/ai8051u-am32-validation.md` was preserved. No files under `docs/ref/**` were changed. The pre-existing SDD `progress.md` modification was left intact and excluded from this task commit.
