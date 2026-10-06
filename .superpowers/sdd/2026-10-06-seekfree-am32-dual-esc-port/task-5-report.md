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

## Initial Verification (Superseded)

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

## Review Round 1 Fixes

- Added a per-node stop latch. Any addressed or broadcast `stop` invokes the
  AM32 safe shutdown and prevents subsequent throttle frames from being
  submitted until a targeted `@<node> resume`; resume is accepted only while
  input remains zero and nFAULT is inactive. Resume does not mark input present
  or clear signal timeout; a fresh valid throttle frame is required before
  AM32's normal arming checks can proceed. `resume` is never broadcast.
- Binary candidates now consume exactly nine bytes from the idle-state `0x0F`
  header. Payload `0x0F`, CR, and LF do not resynchronize or truncate a frame.
- UART RX overflow count is a 16-bit saturating counter with an IRQ-protected
  snapshot. Polling checks before and after consuming the ring; any new loss
  discards parser state and flushes RX.
- Each validated frame is published immediately through `signalSetInput()`;
  there is no single pending-input slot that can collapse multiple accepted
  frames. Counter advances only after publication, and frames arriving during
  stop do not advance the accepted counter.
- Host checks now cover special payload bytes, contiguous frame publication,
  overflow reset, and stop latch/resume. The CLI supports silent `@0`/`@* stop`
  and targeted `resume`; protocol semantics are documented.

Round 1 verification was rerun after the resume/lockout tightening:

```text
python3 tools/verify-esc-protocol.py                         PASS
python3 -m py_compile tools/verify-esc-protocol.py tools/debug-uart-console.py PASS
python3 tools/debug-uart-console.py --help                  PASS
python3 tools/verify-esc-build-contract.py --source-only     PASS; 8 production switches off
python3 tools/verify-app-project.py                          PASS; both target settings/source groups
python3 tools/verify-isr-shared-state.py                     PASS; 34 shared variables
tools/build-app.sh                                           PASS; both targets, 0 errors
git diff --check                                             PASS
```

Both target builds report 35 linker warnings (30 L16 unused segments and 5
L30 vector-slot overlaps), with no C251 `warning C` diagnostics; code size is
9355 bytes per target. Hardware UART/bus behavior remains unverified on a board.

## Review Round 2 Fixes

- Added an IRQ-safe sticky RX overflow indication independent of the saturating
  diagnostic counter. Main-loop polling atomically takes it before and after RX
  draining, resetting parser state and flushing the ring for every observed
  loss, including repeated overflow at a saturated count.
- Removed the unused CRLF swallow state. A targeted resume now also invalidates
  the frame counter baseline so the next valid frame resynchronizes after a long
  stop; it leaves signal timeout/input/AM32 arming state untouched.
- Expanded the host state-machine checks for stop latch, nonzero input, nFAULT,
  wrong-node and broadcast resume, unchanged timeout, fresh throttle, and AM32
  zero-throttle arming qualification. A source-contract assertion ties the
  tested gates to the C implementation's actual fields and conditions.
- Task 6 profiles remain unimplemented; the user's pre-existing validation-doc
  deletion remains untouched.

Round 2 verification:

```text
python3 tools/verify-esc-protocol.py                         PASS
python3 -m py_compile tools/verify-esc-protocol.py tools/debug-uart-console.py PASS
python3 tools/debug-uart-console.py --help                  PASS
python3 tools/verify-esc-build-contract.py --source-only     PASS; 8 production switches off
python3 tools/verify-app-project.py                          PASS; both targets
python3 tools/verify-isr-shared-state.py                     PASS; 34 shared variables
tools/build-app.sh                                           PASS; both targets, 0 errors
git diff --check                                             PASS
```

Both target builds report 36 linker warnings and zero C251 `warning C`
diagnostics; code size is 9352 bytes each. Hardware UART/bus behavior remains
unverified on a board.

## Review Round 2 Re-review Finding

- **Important:** If RX overflow occurred during a single `escSerialPoll()` drain,
  the sticky flag was not checked until the drain ended. Remaining bytes could
  complete and execute an ASCII command or publish a throttle frame before the
  parser reset. Sticky notification itself remained IRQ-safe and independent of
  the saturating diagnostic counter.

## Review Round 3 Fixes

- `escSerialPoll()` now takes the sticky overflow flag before and after every
  popped byte, in addition to its start/end checks. On observation it clears
  parser state, flushes RX and returns immediately; no command is dispatched
  after an overflow is observed. No extended interrupt-disabled region was
  added.
- An already-popped byte is checked for overflow before it is parsed, so a
  loss signalled between `uartRxPop()` and parser dispatch also aborts before
  that byte can complete a frame or line.
- Host tests model overflow after partial command/frame bytes and assert that
  the interrupted drain neither executes a command nor publishes input, while
  the next poll recovers from a new frame or command. Source-contract checks
  assert the C polling-loop check order and abort path.
- Task 6 profiles remain unimplemented, and the pre-existing validation-doc
  deletion remains untouched.

Round 3 verification:

```text
python3 tools/verify-esc-protocol.py                         PASS
python3 -m py_compile tools/verify-esc-protocol.py tools/debug-uart-console.py PASS
python3 tools/debug-uart-console.py --help                  PASS
python3 tools/verify-esc-build-contract.py --source-only     PASS
python3 tools/verify-app-project.py                          PASS
python3 tools/verify-isr-shared-state.py                     PASS
tools/build-app.sh                                           PASS; AM32 and AM32_B, 0 errors each, `warning C` count=0
git diff --check                                             PASS
```

Build output: AM32 and AM32_B each report 36 linker warnings and code=9376
bytes. `rg -c 'warning C[0-9]+' /tmp/opencode/task5-round3-build.log` found no
C251 warning lines. Hardware UART/bus behavior remains unverified on a board.

## Review Round 4 Fixes

- Made RX overflow validation and its consequential commits atomic against the
  UART ISR. A valid frame now takes the sticky overflow flag inside a short
  `ESC_IRQ_SAVE/RESTORE` section immediately before publishing input and
  advancing its accepted counter; an observed loss resets parser state and
  aborts without publishing.
- Command parsing and dispatch perform an atomic overflow validation before
  action. Stop/resume latch changes are committed under the same short critical
  section; motor shutdown and all reply formatting/TX remain outside it.
- Added deterministic host interleaving checks for overflow at the final-check /
  commit boundary for both a complete throttle frame and a stop command. They
  verify no input publication/counter advance or command execution, followed by
  successful recovery on a subsequent clean frame/command. Source-contract
  checks bind these assertions to the actual C critical sections and verify TX
  and delay calls are absent from protected regions.
- Task 6 profiles remain unimplemented; the pre-existing validation-doc
  deletion remains untouched.

Round 4 verification:

```text
python3 tools/verify-esc-protocol.py                         PASS
python3 -m py_compile tools/verify-esc-protocol.py tools/debug-uart-console.py PASS
python3 tools/debug-uart-console.py --help                  PASS
python3 tools/verify-esc-build-contract.py --source-only     PASS
python3 tools/verify-app-project.py                          PASS
python3 tools/verify-isr-shared-state.py                     PASS
tools/build-app.sh                                           PASS; AM32 and AM32_B, 0 errors each, `warning C` count=0
git diff --check                                             PASS
```

Both target builds report 36 linker warnings and code=9673 bytes; no C251
`warning C` diagnostics. Hardware UART/bus behavior remains unverified on a
board.

## Review Round 5 Fixes (Final)

- Replaced check-then-act command paths with one `commitCommand()` linearization
  section for `stop`, `resume`, `ping`, `status`, `report`, and `?`. It saves IRQ
  state, takes sticky overflow, validates eligibility, commits stop/resume state,
  and stores a bounded result/reply intent and status snapshot before restoring
  IRQ state. Overflow clears both parser candidates, marks the drain aborted, and
  produces no command result or reply intent.
- `stop` commits the latch and zero input inside the section; AM32 motor shutdown,
  response formatting, and UART TX occur outside it. `resume` eligibility,
  latch release, and counter re-baselining are committed together. Status/report
  values are snapshotted atomically. No TX, string formatting, delay, or blocking
  operation is in the command commit section.
- Documented the linearization rule: overflow after IRQ restoration does not
  revoke the accepted command; it invalidates later parser work. Extended the
  host model with commit-boundary overflow and clean-commit cases for all six
  commands, asserting unchanged state/no reply intent on failure and reply intent
  on successful targeted commands. The source-contract gate binds each command
  dispatch branch to the single commit call and checks the protected region.
- Task 6 profiles remain unimplemented. The pre-existing deletion of
  `docs/bringup/ai8051u-am32-validation.md` remains untouched.

Round 5 verification:

```text
python3 tools/verify-esc-protocol.py                         PASS
python3 -m py_compile tools/verify-esc-protocol.py tools/debug-uart-console.py PASS
python3 tools/debug-uart-console.py --help                  PASS
python3 tools/verify-esc-build-contract.py --source-only     PASS
python3 tools/verify-app-project.py                          PASS
python3 tools/verify-isr-shared-state.py                     PASS
tools/build-app.sh                                           PASS; AM32 and AM32_B, 0 errors each
rg 'warning C[0-9]+' /tmp/opencode/task5-round5-final-build.log NO MATCH
git diff --check                                             PASS
```

Both target builds report 36 linker warnings and code=9879 bytes; the build log
contains zero C251 `warning C` diagnostics. Hardware UART/REN timing and
simultaneous two-node bus behavior remain unverified on hardware.
