---
name: 8051-isr-register-bank-sharing
description: 8051 nested ISRs sharing a register bank is SAFE (the hardware saves the bank on entry and restores it on RETI). On the AI8051U ESC a whole debugging round was lost by believing otherwise - the real fault was interrupt priority starvation, not bank sharing.
---

# 8051: nested ISRs may share a register bank

## ⚠ This skill previously asserted the OPPOSITE - read this first

The earlier version of this file claimed:

> "sharing a bank is safe **only** between ISRs of equal priority ... the pop on
> return restores garbage-derived values"

**That is wrong.** It was written while debugging the AI8051U ESC's silent
debug console, and it sent the investigation down the wrong path for several
rounds. It also recommended a concrete code change (`USING(2)` → `USING(3)`)
that would have been an unmotivated change to the motor-control path.

If you find a note anywhere claiming "shared register banks corrupt each
other", **discard it** and check `AGENTS.md` for the current statement.

## The mechanism (why nesting is safe)

On 8051/80251 interrupt entry the hardware pushes, in order:

1. the return address,
2. `PSW` (which carries `RS1:RS0`, i.e. the register-bank selection),
3. `R0–R7` **of the bank that was active at the moment of the interrupt**.

`RETI` pops them in reverse. So if ISR *A* (bank 2) is running and ISR *B*
(bank 2, higher priority) preempts it, *B*'s entry saves *A*'s live `R0–R7`,
and *B*'s `RETI` restores them. Keil C251/C51 additionally emits an explicit
`PUSH`/`POP` group in the ISR prologue, so the guarantee is doubled.

Different priorities, same bank, nested → **correct**.

## What actually caused the AI8051U console failure

`TWENTY_KHZ_IRQHandler` (`USING(2)`) and `CMP_IRQHandler` (`USING(2)`) share a
bank at different levels. That is **not** a bug and needs no change.

The real fault was **priority starvation**:

- `INT4` (software-UART start edge) and `TMR3` (software-UART bit sampling) have
  **no settable priority bit** on the AI8051U — the manual fixes them at level 0.
- `TMR4` (the 20 kHz loop) is **also** hardware-fixed at level 0.
- None of the three can preempt another, and the 20 kHz ISR occupies 27–55 µs of
  every 50 µs. The start edge was therefore delayed longer than one start bit
  (52 µs) → the console transmitted fine and **never received a byte**.

See `stc-ai8051u-verify-irq-priority-register` for the bit→source ownership
table, and `AGENTS.md` "Interrupt vectors" for the full 5-ISR table.

Two pieces of on-hardware evidence that bank 2 sharing is harmless: the
20 kHz loop's own counters increment monotonically (`tenk=1000`, `st=10001`)
while the comparator fires at zero-crossing rate, and battery voltage / cell
count read correctly.

## Prescribed pattern

- **Do** verify every `PxH`/`Px` priority bit against the **manual's**
  source→bit table. Bit *names* are misleading: `PX4/PX4H` is INT4's,
  `PS3/PS3H` is UART3's, `PS4/PS4H` is UART4's, and Timer2/3/4 + INT2/INT3
  have no priority bit at all. The vendor header gives the address, never the
  owner.
- **Do** keep the ISR table (vector, level, bank) written next to the code, and
  re-check it whenever an ISR is added or a priority changes.
- **Don't** move ISRs between register banks "for safety" — it is not a safety
  measure and it touches code paths you may not be able to test.
- **Do** care about a different, real hazard: an ISR that calls a function which
  enables interrupts. That re-entrancy window is worth auditing. (Upstream
  AM32's `playInputTune()` is safe precisely because its first line is
  `__disable_irq()`.)

## Verification

For each ISR record: vector number, priority bits and their **manual-verified**
owner, resulting level, and `USING(n)` bank. Then check only the two things
that can actually bite:

1. Does any ISR depend on a priority bit that does not exist (→ starvation)?
2. Does any ISR call a function that can enable interrupts?