---
name: bisect-image-must-be-true-subset
description: A bisection/fault-injection image must be a faithful subset of the target firmware; if it omits mandatory init (like watchdog feeding or loadEEpromSettings), it measures your own harness, not the code under test.
---

# Bisection images must be true subsets of the target firmware

## Context & Symptoms
- **Failure Cue**: You add a compile-time flag that short-circuits `main()` after a subset of the real startup, to isolate a subsystem. The reduced image fails (or passes) for reasons that have nothing to do with the subsystem, and you draw a confident, wrong conclusion. On the AI8051U port this happened three times in a row.
- **Trigger Scenario**: Any "minimal test image" / "bisection build" / bring-up image that reorders or skips the normal firmware's initialization to isolate one peripheral.

## The Gotcha (Root Cause)
The normal firmware keeps invariants that are invisible at the call site:
- A subsystem's interrupt handler assumes **earlier init ran**. The 20kHz loop
  (`tenKhzRoutine()`) reads `eepromBuffer`; if `loadEEpromSettings()` was skipped,
  it runs on uninitialized memory and misbehaves — and the subsystem under test
  appears broken.
- Anything the real loop does **as a side effect** must still happen. Skipping the
  motor loop also skipped `RELOAD_WATCHDOG_COUNTER()`, so the board rebooted every
  ~314 ms (the WDT timeout) and the test image "produced nothing" — a harness
  artifact, not a firmware bug.

So the reduced image is no longer testing the target's code; it's testing a
different program. Every "surprising" result is suspect until proven otherwise.

## Prescribed Pattern (Solution)
- **Do**: build the bisection image by **replicating the real startup line-for-line**,
  and divert only at the very last decision point (e.g. replace only the final
  `while(1){ motorLoop(); }` with the test loop). Keep every global invariant and
  periodic side-effect (watchdog feed, fault gates, param load) intact.
- **Do**: keep each level's delta to exactly **one** variable, and write down in a
  comment what that single delta is.
- **Don't**: call only the init you think is relevant ("just `initCorePeripherals()`").
- **Don't**: treat a silent reduced image as evidence about the real image before
  ruling out that the reduced image itself is under-initialised.

```c
/* BAD - a subset that skips loadEEpromSettings and the loop's WDT feed. */
initCorePeripherals();
softUartTestRun();

/* GOOD - faithful prefix of the real startup; only the last block diverges. */
initCorePeripherals();
debugUartWriteText("AM32 debug UART ready\r\n");
enableCorePeripherals();
runtimeConfigLoad();
loadEEpromSettings();      /* the ISR depends on this */
escSerialBootReport();
softUartTestRun();         /* replaces ONLY the motor loop; still feeds the WDT */
```

## Verification
Before trusting a reduced image's result:
1. Diff its startup sequence against the real `main()` line-by-line; anything skipped
   that the running subsystem reads is a red flag.
2. Confirm all real-time side effects still occur (e.g. watchdog stays fed — else the
   board reboots on a timer and you misread it as "no output").
3. Sanity-check the reduced image against an even smaller variant that *should*
   definitely work, to confirm the harness itself is sound before interpreting a
   failure.