---
name: stc-ai8051u-verify-irq-priority-register
description: On the STC AI8051U, PX4/PX4H belong to TMR4 and INT4 has NO priority bit in the vendor header — writing PX4 to "set INT4 priority" silently reconfigures the 20kHz timer instead.
---

# STC AI8051U: INT4 has no priority bit; PX4 is TMR4's

## Context & Symptoms
- **Failure Cue**: Enabling an external interrupt on P3.0 (INT4) and then setting "its priority" via `PX4 = 1; PX4H = 0;` compiles cleanly, has no error, and appears to work — while actually (a) changing the priority of TMR4 (the 20kHz control loop) and (b) leaving INT4 at its reset priority 0. Peripheral using that interrupt then fails intermittently or totally once other interrupts are enabled.
- **Trigger Scenario**: STC AI8051U / AI8051U-32Bit, Keil C251, vendor header `libraries/zf_common/stc8051u_32bit.h`.

## The Gotcha (Root Cause)
The vendor header names priority bits per *source*, and there is a set for TMR4 (`PX4 = IP2^4`, `PX4H = IP2H^4`) but **none for INT4** (`IP3/IP3H` only expose `PI2S/PRTC/PS4/PS3`). The `P*` bits for external interrupts `INT0..INT3` live in `P3`, and INT4 has no `PX`/`PxH` alias at all. So assigning `PX4` believing it is "INT4" silently retargets TMR4.

## Prescribed Pattern (Solution)
- **Do**: grep the vendor header for the exact bit before assigning any `Px`/`PxH`; if the source has no priority bit (INT4 on AI8051U), leave its priority at reset and control interaction purely via **register-bank isolation** (see `8051-isr-register-bank-sharing`).
- **Don't**: assume `Px` names the peripheral you are enabling.

```c
/* WRONG - PX4/PX4H are TMR4's priority (IP2^4 / IP2H^4), NOT INT4's. */
/* INT4IF = 0; EX4 = 1; PX4 = 1; PX4H = 0;   <-- reconfigures the 20kHz timer */

/* RIGHT - enable INT4, but do NOT pretend to set its priority. */
INT4IF = 0;
EX4 = 1;
/* INT4 has no priority bit; keep it in a bank that is safe by isolation. */
```

## Verification
For every interrupt you enable, list (source, priority register/bit, value) and
confirm the bit belongs to that source per the vendor header. After enabling a
timer or comparator, re-read the priority registers you expect to be unchanged and
assert they still hold their init-time values.