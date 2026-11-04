/*
 * bench_run.h
 *
 * Optional bench run mode for the AI8051U Direct App target.
 *
 * Everything here is compiled out unless DIRECT_APP_BENCH_RUN is 1.  See
 * bench_run.c for what the mode does, in which order, and why it must never be
 * used with a prop fitted.
 */

#ifndef INC_BENCH_RUN_H_
#define INC_BENCH_RUN_H_

#include "mcu.h"
#include "targets.h"
#include "direct_app.h"

/* DIRECT_APP_BENCH_DIAG is defaulted in direct_app.h, not here.  It used to be
 * defaulted in both headers; two places to change one knob is how they end up
 * disagreeing. */

#ifndef DIRECT_APP_BENCH_RUN
#define DIRECT_APP_BENCH_RUN 0
#endif

/* The diagnostic hooks are called from main.c and commutate.c under
 * `#if DIRECT_APP_BENCH_DIAG` alone, but their bodies live in bench_run.c
 * inside `#if DIRECT_APP_BENCH_RUN`.  Asking for the diagnostics without the
 * bench run mode therefore produced calls to functions that were never
 * compiled -- and, worse, whose declarations were also hidden here, so the
 * compiler only reported an implicit declaration far from the real cause.
 * Reject the combination at the source instead. */
#if DIRECT_APP_BENCH_DIAG && !DIRECT_APP_BENCH_RUN
#error "DIRECT_APP_BENCH_DIAG needs DIRECT_APP_BENCH_RUN=1 (the diagnostic bodies live in bench_run.c)"
#endif

/* Declarations are guarded by the same condition as the call sites, so a
 * definition and its prototype can never disagree about whether they exist. */
#if DIRECT_APP_BENCH_DIAG
uint8_t directAppBenchReady(void);
uint8_t directAppBenchStarted(void);
uint8_t directAppBenchStopped(void);
void directAppBenchDiagInit(void);
void directAppBenchDiagStage(const char *stage);
/* Poll one RX byte if available.  Never blocks, never enables the UART
 * interrupt; call once per main-loop pass. */
void directAppBenchDiagRxPoll(void);
void directAppBenchDiagPoll(void);
void directAppBenchDiagReportNow(void);
void directAppBenchDiagStartMotor(void);
void directAppBenchDiagCommutate(void);
void directAppBenchDiagComparatorIsr(void);
void directAppBenchDiagTimer0Isr(void);
#endif

#if DIRECT_APP_BENCH_RUN

/* Write a minimal settings block if (and only if) the EEPROM sector is blank.
 * Returns 1 when a usable block is present afterwards.  A 0 means every later
 * step of this mode is skipped and the image stays in safe idle. */
uint8_t directAppBenchEnsureSettings(void);

/* Hand the six gate pins back to PWMA and start the counter.  Must run after
 * the DRV8320H is out of shutdown and before either the tune or the motor. */
void directAppBenchReleasePwm(void);

/* Publish the fixed throttle and arm.  Call after the startup tune, never
 * before, or the 20 kHz loop would start the motor mid-tune. */
void directAppBenchInit(void);

/* Drive the AM32 input path at 20 kHz and hold armed/throttle/signaltimeout.
 * Called from tenKhzRoutine(). */
void directAppBenchTick(void);

/* Incremented on every directAppBenchTick() entry, i.e. once per 20 kHz
 * interrupt.  Read from main() to tell "the interrupt never ran" apart from
 * "the interrupt ran but did nothing".  Always compiled, not diag-only. */
extern volatile uint16_t bench_tick_count;

/* Blink the reset cause (RSTFLAG) on the status LED, once, at the top of
 * main().  Used to tell a watchdog reset from a low-voltage or software one
 * without a debugger. */
void directAppBenchReportResetCause(void);

#endif /* DIRECT_APP_BENCH_RUN */

#endif /* INC_BENCH_RUN_H_ */
