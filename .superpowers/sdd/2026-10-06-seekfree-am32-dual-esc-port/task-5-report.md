# Task 5 Report: Broadcast Throttle and Addressed ASCII

## Status

Implemented the fixed 9-byte FC-to-ESC receiver, per-node slot selection,
counter/CRC validation, safe ASCII command routing, main-loop replies, host
protocol tests, console CLI, and protocol document. Task 6 profiles were not
implemented. The pre-existing deletion of
`docs/bringup/ai8051u-am32-validation.md` was preserved.

## Behavior

- Frame layout is `0x0F`, four one-byte eRPM slots, throttle, counter,
  `throttle ^ counter`, and X.25 CRC-8 polynomial `0x07` (initial 0) over
  bytes 0..7. Node 1 reads slot 0; node 2 reads slot 1.
- Sequence deltas 1..127 modulo 256 are accepted; duplicate, backward,
  ambiguous, XOR-invalid, CRC-invalid, incomplete, or overflow-interrupted
  candidates do not publish input or advance the accepted counter.
- Accepted throttle maps to 1000..2000 microseconds and enters AM32 only via
  `signalSetInput()`, preserving its critical section and timeout semantics.
- `@1`/`@2` are target-only; `@0`, `@*`, and bare commands execute only safe
  `stop` and remain silent. Targeted command replies include the node number.
  Reply code is controlled by the existing `ESC_DEBUG_UART_ENABLE` switch,
  whose production value remains 0; no profile table was added.
- Parsing and response construction occur in main-loop polling; TX uses the
  existing bounded UART ring and REN/TI state machine.

## Files

- Replaced `app/Src/esc_serial.c` and expanded `app/Inc/esc_serial.h`.
- Added AM32 safe-stop entry in `app/Src/main.c` and serial diagnostics in
  `app/Inc/common.h`.
- Added RX overflow count accessor in UART HAL; reply switch fallback remains
  explicitly off in production.
- Added `tools/verify-esc-protocol.py`, `tools/debug-uart-console.py`, and
  `docs/port/esc-serial-protocol.md`.
- The `.uvproj` already contained the serial source in both target groups.

## Verification

```text
python3 tools/verify-esc-protocol.py
OK: frame fields/CRC/slots/counter, streaming recovery, address routing

python3 -m py_compile tools/verify-esc-protocol.py tools/debug-uart-console.py
pass

python3 tools/debug-uart-console.py --help
pass

tools/build-app.sh
AM32:   0 Error(s), 37 Warning(s), code=9334
AM32_B: 0 Error(s), 37 Warning(s), code=9334
```

The compiler emitted zero C warnings; the 38 warnings are linker-level. Also
passed `verify-esc-build-contract.py --source-only`, `verify-app-project.py`,
`verify-isr-shared-state.py --selftest`, `verify-isr-shared-state.py`, and
`git diff --check`.

## Concerns

1. No hardware/UART bus validation was performed. REN timing and simultaneous
   two-node reception still need bench verification.
2. The supplied frame contract has four eRPM bytes, so node 1/2 slots are
   necessarily present; the brief's “missing slot means stop” condition cannot
   occur with this fixed frame and is documented as such in the implementation.
3. `ESC_DEBUG_UART_ENABLE` is currently production-off and Task 6 diagnostic
   profiles remain unavailable, so command replies are compiled out in the
   checked-in production build by design.
