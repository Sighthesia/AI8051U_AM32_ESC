---
name: 8051-uart-send-order
description: 8051/80251 mode-0 TX must be "clear TI -> write SBUF -> wait TI"; waiting on TI before writing SBUF deadlocks silently and the TX pin stays at its idle level.
---

# 8051/80251 UART: send order is clear-TI, write-SBUF, wait-TI

## Context & Symptoms
- **Failure Cue**: TX pin sits permanently at its idle level (high), nothing is ever transmitted, no error, no timeout — the firmware just stops making progress. On the AI8051U bring-up image this looked exactly like "hardware not connected" or "firmware not running", and cost several days.
- **Trigger Scenario**: Any polled (non-DMA) UART write on 8051-family silicon, including the STC AI8051U in mode 0 (`SCON = 0x50`).

## The Gotcha (Root Cause)
`TI` is a hardware **completion** flag — it is only set *after* a frame finishes shifting out. Writing `SBUF` is what *starts* the transmission. So a wait loop placed *before* the `SBUF` write can never be satisfied if `TI` starts cleared, and it never starts a frame.

## Prescribed Pattern (Solution)
- **Do**: clear `TI`, then write `SBUF`, then wait for `TI`.
- **Don't**: wait for `TI` first. Also don't leave `TI` set from a previous frame and assume it means "ready".

```c
static void uart_bringupWriteByte(uint8_t b)
{
    TI = 0;          /* must precede SBUF, else you may drop the previous frame */
    SBUF = b;        /* this is what actually starts the transmission */
    while (!TI) { ; } /* now, and only now, waiting is meaningful */
}
```

## Verification
Scope the TX pin. Correct firmware shows one full frame per byte at the configured
baud. A pin parked at idle level means the loop never reached `SBUF` — check this
ordering before suspecting wiring, crystal, or baud rate.