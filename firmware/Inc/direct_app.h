/*
 * direct_app.h
 *
 * Safety gate for the AI8051U "Direct App" build (no bootloader).
 *
 * This board cannot run the AM32 sensorless control loop yet, see
 * firmware/DirectApp/README.md for the full list of unresolved blockers (B1..
 * B5).  Until every one of them is closed and verified on real hardware the
 * DRV8320H must stay disabled and the six gate inputs must stay low.
 *
 * The gate is enforced in three independent places:
 *   1. directAppSafeIdleLoop() never returns and holds everything off.
 *   2. armed can never become 1 because the 20 kHz loop interrupt is off.
 *   3. directAppEnableDriver() is the only code that can raise the DRIVER
 *      ENABLE pin and it refuses to do so while this gate is closed.
 */

#ifndef INC_DIRECT_APP_H_
#define INC_DIRECT_APP_H_

#include "mcu.h"
#include "targets.h"

/* --------------------------------------------------------------------------
 * Compile time blocker acknowledgements
 *
 * A blocker may only be closed after it was resolved and checked on hardware.
 * Clearing one of these is a claim of done work, so it must not be done
 * "to make it build".
 * ------------------------------------------------------------------------ */
/* B1  CLOSED on hardware (2026-10-19).  The virtual neutral network is on
 *     pin 30 and the comparator negative input (P4.4, bonded to the same pad
 *     as P4.5 on QFN48) does see it: hand spinning the motor with the bridge
 *     off makes the comparator output toggle (firmware/DirectApp/README.md
 *     section 6 B1).  CMP+ = P4.6 / P5.0 / P5.1 via CMPPS is unchanged.
 *
 *     This only enables the zero cross source.  The motor path itself is still
 *     blocked by B2..B5. */
#ifndef DIRECT_APP_B1_COMPARATOR_CLOSED
#define DIRECT_APP_B1_COMPARATOR_CLOSED 1
#endif
/* B2  configSystemClock() now programs the HIRC to 40 MHz from the factory
 *     CHIPID18/CHIPID24 trims, independently of the STC-ISP clock setting, but
 *     the resulting frequency has not been measured on hardware yet.  Keep this
 *     open until the MCLK test output (DIRECT_APP_MCLK_OUTPUT_DIV) or the PWM
 *     period has been verified with a scope. */
#ifndef DIRECT_APP_B2_CLOCK_CLOSED
#define DIRECT_APP_B2_CLOCK_CLOSED 0
#endif
/* B3  No throttle input is wired on this board (P1.1 unused, P1.6/P1.7 are the
 *     shared CN3 bus, P3.0/P3.1 are UART1).  Nothing can command a motor. */
#ifndef DIRECT_APP_B3_INPUT_CLOSED
#define DIRECT_APP_B3_INPUT_CLOSED 0
#endif
/* B4  The current sense amplifier is sampled asynchronously to the PWM and its
 *     gain/offset are not calibrated, so it is not a protection. */
#ifndef DIRECT_APP_B4_CURRENT_CLOSED
#define DIRECT_APP_B4_CURRENT_CLOSED 0
#endif
/* B5  CN3 CTRL_RX/CTRL_TX are shared by both MCUs on the board; the control
 *     protocol between them / with an adapter is unimplemented and unverified. */
#ifndef DIRECT_APP_B5_CN3_CLOSED
#define DIRECT_APP_B5_CN3_CLOSED 0
#endif

/* Master acknowledgement for motor operation.  Must stay 0 as long as any
 * blocker above is open.  It can be provided from the Keil project's Define
 * field instead of editing this file. */
#ifndef DIRECT_APP_MOTOR_ENABLE_ACK
#define DIRECT_APP_MOTOR_ENABLE_ACK 0
#endif

/* Optional UART status reporting for the 10% BenchRun diagnostic variant.
 * Default builds compile all reporting hooks out. */
#ifndef DIRECT_APP_BENCH_DIAG
#define DIRECT_APP_BENCH_DIAG 0
#endif

/* Runtime blocker report, also used for diagnostics. */
#define DIRECT_APP_BLOCKER_B1 0x01
#define DIRECT_APP_BLOCKER_B2 0x02
#define DIRECT_APP_BLOCKER_B3 0x04
#define DIRECT_APP_BLOCKER_B4 0x08
#define DIRECT_APP_BLOCKER_B5 0x10

#define DIRECT_APP_BLOCKERS_OPEN ( \
	(DIRECT_APP_B1_COMPARATOR_CLOSED ? 0 : DIRECT_APP_BLOCKER_B1) | \
	(DIRECT_APP_B2_CLOCK_CLOSED ? 0 : DIRECT_APP_BLOCKER_B2) | \
	(DIRECT_APP_B3_INPUT_CLOSED ? 0 : DIRECT_APP_BLOCKER_B3) | \
	(DIRECT_APP_B4_CURRENT_CLOSED ? 0 : DIRECT_APP_BLOCKER_B4) | \
	(DIRECT_APP_B5_CN3_CLOSED ? 0 : DIRECT_APP_BLOCKER_B5))

/* Safe idle only services the watchdog and status LED while DMA is disabled.
 *
 * The heartbeat is built on the TMR3 microsecond time base (which is derived
 * from CPU_FREQUENCY_MHZ) and *not* on a loop iteration counter: one pass of
 * the safe loop is only a few microseconds long, so a counter made the LED
 * toggle in the tens of kHz range, i.e. it looked almost constantly lit on
 * hardware (see firmware/DirectApp/README.md section 5.6).  The watchdog is fed
 * every DIRECT_APP_WDT_FEED_MS while a LED state is held, so the blink period
 * can be long and human readable without risking a watchdog reset.  Budget:
 * WDT_PS = 4 gives 12 x 32768 x 2^5 / SYSclk = ~315 ms at 40 MHz
 * (manual section 8.1.1), so 10 ms leaves a wide margin. */
#define DIRECT_APP_LED_BLINK_MS 250
#define DIRECT_APP_WDT_FEED_MS 10

/* --------------------------------------------------------------------------
 * B1 bench probe (bench-only build, default off)
 *
 * Verdict: B1 was closed on hardware with this probe on 2026-10-19 (the
 * comparator output toggles when the motor is turned by hand with the bridge
 * off, see firmware/DirectApp/README.md section 6).  The probe is kept for
 * re-verification, e.g. after a board revision.
 *
 * The AI8051U comparator can only use P4.4 or the internal 1.19 V reference as
 * its negative input, and manual section 19 claims the 48-pin packages have no
 * P4.4 (compare: the pin table for this package lists P4.4 together with P4.5
 * and CMP- on one pin, and the shipping SeekFree AI8051U34K ESC uses exactly
 * that pin as the comparator negative input).  DIRECT_APP_B1_PROBE=1 builds a
 * firmware that decides this on the board: the comparator runs with CMP- = P4.4
 * and CMP+ cycled over all three phase inputs (P4.6 / P5.0 / P5.1), its output
 * drives P4.1, which on this board is LED1, while the bridge stays disabled.
 * The probe sweeps CMPPS itself rather than taking it from a macro, so a wrong
 * per-phase mapping cannot hide the signal.  See firmware/DirectApp/README.md
 * section 6 (B1) for the measurement procedure.
 *
 * A probe build must never be shipped: it is mutually exclusive with motor
 * operation (directAppMotorEnablePermitted() returns 0) and it stops driving
 * the P4.1 heartbeat.
 * ------------------------------------------------------------------------ */
#ifndef DIRECT_APP_B1_PROBE
#define DIRECT_APP_B1_PROBE 0
#endif

extern uint8_t direct_app_blockers;        /* DIRECT_APP_BLOCKERS_OPEN */
extern uint8_t direct_app_nfault_asserted; /* 1 while DRV8320H nFAULT is low */

/* Early, minimal "nothing is driving the bridge" state.  Safe to call before
 * initCorePeripherals() because it only touches GPIOs. */
extern void directAppInit(void);
/* Re-assert the board safe pin modes after GPIO_Init() (or any other code) has
 * reconfigured port mode/speed registers.  Keeps P1.6/P1.7 and P3.7 high
 * impedance and P0.0-P0.5 plus DRIVER ENABLE low. */
extern void directAppReassertSafePins(void);
/* Idempotent emergency-off latch: PWM outputs low, gate inputs low, comparator
 * off, phase driving interrupts off, DRIVER ENABLE low.  Resuming motor
 * operation after this requires a full PWM re-initialisation. */
extern void directAppSafeOutputs(void);
extern uint8_t directAppMotorEnablePermitted(void);
/* Configure once, read many.  The read function must not touch the port mode:
 * it is called from the 20 kHz loop interrupt. */
extern void directAppFaultPinInit(void);
extern uint8_t directAppFaultPinAsserted(void);
extern void directAppEnableDriver(void);
extern void directAppDisableDriver(void);
#if defined(AI8051U_DIRECT_APP) && DIRECT_APP_B1_COMPARATOR_CLOSED
/* Only compiled when B1 is closed, and only called after the runtime gate has
 * let the motor path through.  Turns the comparator on (CMPEN=1) but leaves
 * its interrupt masked (PIE=NIE=0, armed later by PeriodElapsedCallback());
 * CMPOE stays 0, so P4.1 remains the status LED.  Vector 41 can never be
 * encoded by C251, so the zero cross uses the comparator's own vector 21.
 * CMPCR2 (LCDTY digital filter, analog filter) is not calibrated yet, see
 * firmware/DirectApp/README.md section 4.1.2. */
/* Route the comparator output to P4.1 (CMPOE=1) instead of the heartbeat.
 *
 * Diagnostic builds only.  On this board P4.1 is LED1, and the safe-idle loop
 * blinks it as a heartbeat -- so the comparator output and "the MCU is alive"
 * cannot share the pin.  That is why the skill's channel map lists C4 as
 * P4.1/CMP while a normal build shows a 1 Hz square wave there, not a zero
 * cross.
 *
 * With this on, CMPOE=1 and the scope can measure the comparator's actual
 * transition time, which is what calibrating CMPCR2's digital-filter delay
 * needs.  The heartbeat stops, so a dark LED is expected; the watchdog and the
 * safe-output re-assertion are unaffected.
 *
 * 0 = heartbeat on P4.1, comparator stays on vector 21 (default)
 * 1 = comparator output on P4.1, heartbeat off */
#ifndef DIRECT_APP_CMPO_ON_P41
#define DIRECT_APP_CMPO_ON_P41 0
#endif

/* LCDTY digital-filter length written to CMPCR2.
 *
 * The STC manual states the filter time is (n+2) system clocks for n != 0, and
 * n = 0 disables the filter.  At 40 MHz that makes 41 -> 1.075 us, 52 -> 1.35 us
 * and 63 -> 1.625 us.
 *
 * Measured on this board with the comparator routed to P4.1 (2026-11-04), the
 * output self-oscillates with a 1.30 us half period.  Raising LCDTY to 52 and
 * then to 63 -- a window longer than that half period -- did NOT change the
 * waveform on the pin at all.
 *
 * That is the open question this macro exists to settle, not something already
 * answered: if the pin carried the filtered result, 1.625 us would have frozen a
 * 1.3 us toggle.  So the pin most likely carries the comparator's raw output and
 * the digital filter only feeds CMPRES and the interrupt.  Under that reading
 * "the oscillation is still on the pin" says nothing about whether the filter
 * works, and the thing to measure is the zero-cross interrupt rate over the
 * serial link, not the pin.
 *
 * Bench calibration item: see README 4.1.2 / 4.1.4 and
 * bench/2026-11-04-CMPCR2延迟/README.md. */
#ifndef DIRECT_APP_CMPCR2_LCDTY
#define DIRECT_APP_CMPCR2_LCDTY 41
#endif
#if DIRECT_APP_CMPCR2_LCDTY > 63
#error "CMPCR2 LCDTY is 6 bits: 0..63"
#endif

#if DIRECT_APP_CMPO_ON_P41 && !DIRECT_APP_BENCH_DIAG
#error "DIRECT_APP_CMPO_ON_P41 needs DIRECT_APP_BENCH_DIAG: it is a bench instrument, not a flight build."
#endif

/* DIRECT_APP_CMPO_ON_P41 also compiles out every firmware write to P4.1.
 *
 * This is not a style preference.  bench_run.c drives STATUS_LED_PIN from the
 * 20 kHz loop (1 Hz heartbeat), from the start-sequence and fault flashes, from
 * the sweep read-out and from the EEPROM-failure blink.  CMPOE=1 hands the pad
 * to the comparator's hardware output driver, so each of those writes fights
 * it: a scope on P4.1 then shows firmware toggling with the comparator on top,
 * and the measurement is meaningless.
 *
 * The first CMPCR2 experiment was invalid for exactly this reason -- "the LED
 * blinks and the probe matches it" was read as proof the comparator reached the
 * pin, when it was the firmware's own heartbeat.  The gating lives in targets.h
 * (see DIRECT_APP_STATUS_LED) because this header is included after it.  With
 * the diagnostic on, LED1 is dark by design; use the serial link to tell
 * whether the board is alive. */

extern void directAppEnableComparatorZeroCross(void);
#endif
/* Never returns. Keeps the bridge disabled, services the watchdog, and blinks
 * the status LED during bring-up. DMA diagnostics remain disabled pending map
 * and hardware verification. */
extern void directAppSafeIdleLoop(void);
#if DIRECT_APP_B1_PROBE
/* Bench-only (see the B1 probe note above): never returns.  Keeps the bridge
 * disabled but enables the comparator so that its output can be observed on
 * P4.1 (LED1).  Does not drive P4.1 from the port. */
extern void directAppB1ProbeLoop(void);
#endif

#endif /* INC_DIRECT_APP_H_ */
