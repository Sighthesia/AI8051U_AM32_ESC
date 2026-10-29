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

#ifndef DIRECT_APP_BENCH_RUN
#define DIRECT_APP_BENCH_RUN 0
#endif

#ifndef DIRECT_APP_BENCH_DIAG
#define DIRECT_APP_BENCH_DIAG 0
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

/* Blink the reset cause (RSTFLAG) on the status LED, once, at the top of
 * main().  Used to tell a watchdog reset from a low-voltage or software one
 * without a debugger. */
void directAppBenchReportResetCause(void);

#if DIRECT_APP_BENCH_DIAG
uint8_t directAppBenchReady(void);
uint8_t directAppBenchStarted(void);
uint8_t directAppBenchStopped(void);
void directAppBenchDiagInit(void);
void directAppBenchDiagStage(const char *stage);
void directAppBenchDiagPoll(void);
void directAppBenchDiagReportNow(void);
void directAppBenchDiagStartMotor(void);
void directAppBenchDiagCommutate(void);
void directAppBenchDiagComparatorIsr(void);
void directAppBenchDiagTimer0Isr(void);
#endif
#endif /* DIRECT_APP_BENCH_RUN */

#endif /* INC_BENCH_RUN_H_ */
