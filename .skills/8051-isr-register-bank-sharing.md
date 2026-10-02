---
name: 8051-isr-register-bank-sharing
description: 8051 ISRs sharing a register bank MUST have the same interrupt priority level; different levels corrupt each other because the bank is only pushed/popped on interrupt entry/exit.
---

# 8051: shared register banks require equal interrupt priority

## Context & Symptoms
- **Failure Cue**: Intermittent or total corruption that appears only when a *second* interrupt source is active. On the AI8051U ESC this manifested as a software UART whose start-bit edge detection never fired, so not even the first output byte went out — while the identical code worked with that other interrupt left uninitialised.
- **Trigger Scenario**: Any 8051/80251 project with more ISRs than register banks (classic: 4 banks, several interrupt sources). Keil C251 expresses this via `INTERRUPT(n) USING(bank)`.

## The Gotcha (Root Cause)
The 8051 pushes R0–R7 of the *currently selected* bank on interrupt entry and pops them on exit. That bracket makes same-bank nesting appear safe, but it does **not** save the interrupted ISR: when a higher-priority ISR that uses the *same* bank runs, it overwrites the very registers the lower-priority ISR is still using, and the pop on return restores garbage-derived values. Sharing a bank is safe **only** between ISRs of equal priority (where preemption cannot happen).

## Prescribed Pattern (Solution)
- **Do**: when N ISRs > 4 banks, assign banks so that **each bank holds only same-level ISRs**, promoting/demoting priorities as needed. Document the resulting table next to the ISR table.
- **Don't**: assume `USING(2)` twice means "it's fine because the hardware saves it".

```c
/* Example: 7 ISRs, 4 banks -> force same-level grouping, not arbitrary reuse. */
COM_TIMER_IRQHandler   USING(0)   /* level 3, alone                 */
ADC_IRQHandler         USING(1)   /* level 2                          */
CONTROL_UART_IRQHandler USING(1)  /* level 2 (same as ADC -> safe)  */
CMP_IRQHandler         USING(2)   /* level 3                          */
TWENTY_KHZ_IRQHandler  USING(2)   /* level 3 (same as CMP -> safe)   */
DEBUG_UART_TIMER_IRQHandler USING(3) /* level 2                       */
DEBUG_UART_EXTI_IRQHandler  USING(3) /* level 0 (see caveat below)    */
```

**Known exception**: on the STC AI8051U, `INT4` has **no priority bit defined** in
the vendor header (`stc8051u_32bit.h`), so it is stuck at its reset level 0 and
cannot be aligned with `TMR3` (level 2). This is only safe because a *lower*
priority ISR cannot preempt a higher one — so preemption can only run TMR3-over-INT4,
and both handlers are short, non-nesting, and never re-enable interrupts mid-handler.

## Verification
Cross-check every `USING(n)` against every interrupt's priority bits
(`PxH`/`Px`, e.g. `PX4`/`PX4H` for TMR4, `PS3`/`PS3H` for TMR3, `PADC` for ADC).
For each bank, assert all members share a level — or that any mismatch is provably
one-directional (only higher-priority-over-lower can happen) and both handlers are
leaf routines. Re-verify whenever an ISR is added or a priority changes.