---
name: stc-ai8051u-verify-irq-priority-register
description: On the STC AI8051U the vendor header gives priority-bit ADDRESSES but never says which source owns them — PX4 is INT4's (not TMR4's), PS3 is UART3's (not TMR3's), and Timer2/3/4 + INT2/INT3 have NO priority bit at all and are hardware-fixed at level 0.
---

# STC AI8051U: priority-bit ownership lives in the manual, not the header

## Context & Symptoms
- **Failure Cue**: you enable a peripheral interrupt, then "set its priority" by
  writing a plausible-looking `Px`/`PxH` pair. It compiles clean, has no effect
  on the source you care about, and silently reconfigures a *different*
  interrupt. Or: you think you have raised a bit-sampling timer's priority, but
  the timer has **no** priority bit at all and is hardware-fixed at level 0 —
  so it can never preempt the busy 20kHz loop and starves under load.
- **Trigger Scenario**: STC AI8051U-32Bit, Keil C251, vendor header
  `libraries/zf_common/stc8051u_32bit.h`.

## ⚠ This file used to assert the exact opposite. Read the manual, not the header.

An earlier revision of this skill claimed "`PX4/PX4H` are TMR4's and INT4 has no
priority bit". **That was wrong**, and it is what produced the software-UART
bug in this repo (2026-10-03). The vendor header does not say ownership at all:

```c
sbit PX4  = IP2^4;    sbit PX4H = IP2H^4;   /* header says only "IP2 bit 4" */
```

Ownership is in the manual, **§13.3** (中断向量地址及同级中断优先级中断查询次序表)
and **§13.4.3** (中断优先级寄存器). Verified table:

| bit | address | owner | NOT |
| --- | --- | --- | --- |
| `PX0/PX0H` | `IP^0 / IPH^0` | INT0 | |
| `PX1/PX1H` | `IP^1 / IPH^1` | INT1 | |
| `PT0/PT0H` | `IP^2 / IPH^2` | Timer0 | |
| `PT1/PT1H` | `IP^3 / IPH^3` | Timer1 | |
| `PS/PSH` | `IP^4 / IPH^4` | UART1 | |
| `PADC` | `IP^5` | ADC (single bit → always level 2) | |
| `PLVD/PLVDH` | `IP^6 / IPH^6` | LVD | |
| `PPCA/PPCAH` | `IP^7 / IPH^7` | PCA/CCP | |
| `PS2/PS2H` | `IP2^0 / IP2H^0` | UART2 | |
| `PSPI/PSPIH` | `IP2^1 / IP2H^1` | SPI | |
| `PPWMA/PPWMAH` | `IP2^2 / IP2H^2` | PWMA | |
| `PPWMB/PPWMBH` | `IP2^3 / IP2H^3` | PWMB | |
| **`PX4/PX4H`** | `IP2^4 / IP2H^4` | **INT4** (vector 16) | ~~Timer4~~ |
| `PCMP/PCMPH` | `IP2^5 / IP2H^5` | Comparator | |
| `PI2C/PI2CH` | `IP2^6 / IP2H^6` | I2C | |
| `PUSB/PUSBH` | `IP2^7 / IP2H^7` | USB | |
| **`PS3/PS3H`** | `IP3^0 / IP3H^0` | **UART3** (vector 17) | ~~Timer3~~ |
| **`PS4/PS4H`** | `IP3^1 / IP3H^1` | **UART4** (vector 18) | ~~Timer4~~ |
| `PRTC/PRTCH` | `IP3^2 / IP3H^2` | RTC | |
| `PI2S/PI2SH` | `IP3^3 / IP3H^3` | I2S | |

**Sources with NO priority bit — hardware fixed at level 0 (lowest):**
`INT2`, `INT3`, `Timer2`, **`Timer3`**, **`Timer4`**, plus every port-level
interrupt (those use the separate `PINIPL`/`PINIPH` registers, §14.1.4).

Note the trap: the "4" in `PX4`/`PS4`/`IP2^4` reads like a peripheral index but
is just a bit position in a byte shared by unrelated sources.

## Prescribed Pattern
- **Do**: open manual §13.3 + §13.4.3 and confirm (source → bit) before writing
  any `Px`/`PxH`. The header proves the bit *exists*, never what it drives.
- **Do**: if the source has no priority bit, plan around it structurally —
  register-bank isolation (`8051-isr-register-bank-sharing`), a hardware
  peripheral instead of a software one, or shorten the competing ISR below the
  victim's period.
- **Don't**: assume `Px` names the peripheral whose vector you just enabled.
- **Don't**: assume a number appearing in a peripheral's name ("Timer**3**")
  appears in its priority bit.

```c
/* WRONG — PS3/PS3H are UART3's; TMR3 has no priority bit at all. */
PS3H = 1;  PS3 = 0;      /* reconfigured an unused UART3; TMR3 stayed level 0 */

/* RIGHT — no priority bit exists; use the hardware UART and drop the
   software bit-pumper entirely. */
```

## Verification
For every interrupt you enable, tabulate `(source, vector, priority bit or
"none/fixed", value, register bank)` and check every "bit" entry against the
manual. Two traps this catches:
1. a bit that belongs to a different source, and
2. two interrupts sharing a register bank at *different* priorities — which
   silently corrupts registers even though nothing warns you.
