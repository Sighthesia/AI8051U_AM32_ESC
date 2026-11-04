/*
 * bench_run.c
 *
 * Bench-only "power on, beep, self-arm, open loop start, hand over to closed
 * loop, never stop" runner for the AI8051U Direct App target.
 *
 * WHY THIS FILE EXISTS
 * --------------------
 * The default Direct App image is a safe-idle image: it never returns from
 * directAppSafeIdleLoop(), it never enables the DRV8320H, its PWM outputs stay
 * released (ENO=0, MOE=0, CR1 stopped) and it has no throttle input path.
 * Those properties are deliberate and are documented in
 * firmware/DirectApp/README.md (blockers B2..B5).
 *
 * This file adds an OPTIONAL, compile-time gated bench mode on top of that
 * image.  It drives the bridge, so it must only be used on a bench with the
 * prop removed, a current limited supply and the motor free to spin.
 *
 * Enable it in the Keil target Define field with:
 *
 *   DIRECT_APP_BENCH_RUN=1,
 *   DIRECT_APP_MOTOR_ENABLE_ACK=1,
 *   DIRECT_APP_B2_CLOCK_CLOSED=1,DIRECT_APP_B3_INPUT_CLOSED=1,
 *   DIRECT_APP_B4_CURRENT_CLOSED=1,DIRECT_APP_B5_CN3_CLOSED=1
 *
 * The header defaults in Inc/direct_app.h stay untouched (all blockers open,
 * ACK=0), so a plain rebuild of the default target can never run the motor.
 *
 * SEQUENCE, AND WHY IT IS IN THIS ORDER
 * -------------------------------------
 *  1. directAppBenchEnsureSettings()  - a blank part is disarmed by design, so
 *     write one minimal settings block into 0xFFF800 first (once only).
 *  2. main(): directAppEnableDriver() - ENABLE (P3.5) high.  The DRV8320H must
 *     be awake before anything can drive the MOSFETs, so the tune has to come
 *     AFTER this, not before it.
 *  3. directAppBenchReleasePwm()      - hand the six gate pins back to PWMA
 *     (ENO, MOE, counter).  The Direct App default never does this.
 *  4. main(): playStartupTune()       - the stock AM32 three note beep on the
 *     windings, unchanged.
 *  5. directAppBenchInit()            - play the AM32 arming confirmation
 *     (playInputTune(), see DIRECT_APP_BENCH_ARM_TONE), then publish the
 *     throttle and arm.
 *  6. directAppBenchTick() at 20 kHz  - keep throttle/armed pinned and run
 *     setInput(), which is the AM32 state machine entry point.  Without this
 *     the loop would never start the motor: the input capture unit is disabled
 *     (blocker B3), so setInput() has no other caller.
 *
 * OPEN LOOP -> CLOSED LOOP
 * ------------------------
 * The hand-over is not implemented here.  It is the existing AM32 state
 * machine: startMotor() commutates once and enables the comparator interrupt;
 * while old_routine is set the zero cross is found by polling in the 20 kHz
 * loop (getBemfState()/zcfoundroutine()), and once commutation_interval drops
 * below 2000 us that code clears old_routine and stays on the comparator
 * interrupt path.  This module only keeps supplying throttle so that can
 * happen, and keeps doing it if it never happens, which is what "do not stop,
 * keep retrying" means on the bench.
 *
 * WHAT IT CANNOT DO
 * -----------------
 *  - It cannot protect the motor.  No current measurement is enabled (the ADC
 *    DMA target address is still out of 16 bit range), so there is no
 *    over-current trip.  The bench supply limit is the only protection.
 *  - The throttle is a fixed step, not a curve.
 *  - It does not validate the per-phase CMP+ mapping or the comparator timing.
 */

#include "main.h"
#include "commutate.h"
#include "direct_app.h"
#include "bench_run.h"
#include "eeprom.h"
#include "input.h"
#include "targets.h"
#include "version.h"
#include "peripherals.h"
#include "functions.h"
#include "sounds.h"
#include "phaseouts.h"

#if DIRECT_APP_BENCH_RUN





/* ------------------------------------------------------------------------- */
/* Compile-time contract                                                      */
/* ------------------------------------------------------------------------- */

#if !DIRECT_APP_MOTOR_ENABLE_ACK
#error "DIRECT_APP_BENCH_RUN needs DIRECT_APP_MOTOR_ENABLE_ACK=1"
#endif

#if !DIRECT_APP_B3_INPUT_CLOSED
#error "DIRECT_APP_BENCH_RUN needs DIRECT_APP_B3_INPUT_CLOSED=1, otherwise main() never leaves safe idle"
#endif

#if DIRECT_APP_BLOCKERS_OPEN != 0
#error "DIRECT_APP_BENCH_RUN needs every blocker closed, otherwise directAppEnableDriver() refuses"
#endif

#ifndef BENCH_DIAG_NFAULT_CONFIRM_TICKS
#define BENCH_DIAG_NFAULT_CONFIRM_TICKS 20
#endif

/* A/B control for the nFAULT debounce above.
 *
 * 0 = require BENCH_DIAG_NFAULT_CONFIRM_TICKS (20 = 1 ms) of continuous low
 *     before the run is stopped.  Default; a reconfiguration glitch is 1-2
 *     samples and must not end the power cycle.
 * 1 = stop on the first low sample, i.e. the behaviour before the debounce
 *     existed.  Only for the comparison experiment. */
#ifndef BENCH_NFAULT_SINGLE_SAMPLE
#define BENCH_NFAULT_SINGLE_SAMPLE 0
#endif


/* nFAULT debounce state.  Unconditional, not diag-only: the debounce itself is
 * what the default bench image needs, see the guard in directAppBenchTick(). */
static uint16_t bench_nfault_streak = 0;
static uint16_t bench_nfault_longest = 0;

#if DIRECT_APP_BENCH_DIAG
/* The normal UART1 target uses 9-bit odd parity at 500 kBd.  This opt-in image
 * reconfigures only UART1 to PC-friendly 8N1 after the peripherals have been
 * initialised; the base image remains byte-for-byte unaffected. */
/* 230400 Bd, not 460800 and not 115200.
 *
 * The divisor is computed with C integer division:
 *     N = 40000000 / 4 / BAUD
 * so the achievable rates are 10 MHz / N for integer N.  Rounding matters:
 *
 *     BAUD     N    actual     error     byte time
 *     115200   86   116279    +0.94%     86.0 us
 *     230400   43   232558    +0.94%     43.0 us
 *     460800   21   476190    +3.34%     21.0 us   <- outside 8N1 tolerance
 *
 * 460800 was tried first and produced garbled output on the bench: 21.70
 * truncates to 21, which is 3.34% fast.  An earlier calculation for this
 * constant used the floating-point value (21.70) instead of the truncated
 * integer and claimed -1.36%, which is why the error was not caught before
 * flashing.  Both 115200 and 230400 land on +0.94%, which the UART
 * tolerates comfortably.
 *
 * 230400 is chosen because 43.0 us per byte leaves the 20 kHz loop (50 us)
 * usable for foreground transmission, while 115200 at 86.0 us does not.
 * Nothing may transmit from an ISR either way. */
#ifndef BENCH_DIAG_UART_BAUD
#define BENCH_DIAG_UART_BAUD 230400UL
#endif

/* Output format.  0 = binary frames (default), 1 = the original text line.
 *
 * The text line costs about 1.1 kB of code (base_diag minus base) because of
 * the string literals and the decimal formatter.  The binary frame carries the
 * same fields at fixed offsets, which the host decodes without parsing.  Text
 * is kept because BENCHRUN.md and bench-variants/README.md quote the text
 * format in recorded bench sessions, and a sample that cannot be reproduced is
 * worse than no sample. */
#ifndef BENCH_DIAG_TEXT_MODE
#define BENCH_DIAG_TEXT_MODE 0
#endif

/* Suppress the periodic L1 frame while the RX channel is in use.
 *
 * A 33-byte frame is ~1.4 ms of foreground blocking every poll, and it shares
 * the wire with the request/response traffic.  When the host is polling memory
 * at 100 ms intervals the frames are pure interference: they cost bandwidth and,
 * before the L2 magic was separated, they corrupted responses outright.
 *
 * 0 = send frames (default, keeps the existing base_diag behaviour)
 * 1 = no periodic frames; the RX channel owns the link.  The boot banner and
 *     the stage lines are still printed, so "did it get past the EEPROM" is
 *     still answerable.
 *
 * Override per build: python3 tools/build_variants.py ... with
 * DIRECT_APP_BENCH_DIAG_NO_FRAMES=1 in the Define field. */
#ifndef DIRECT_APP_BENCH_DIAG_NO_FRAMES
#define DIRECT_APP_BENCH_DIAG_NO_FRAMES 0
#endif

/* Binary frame layout.  Fixed length, little endian, so the host indexes it
 * instead of parsing it.  Field table (offsets in bytes):
 *
 *    0  2  magic 0xA5 0xC3
 *    2  1  version (BENCH_DIAG_FRAME_VERSION)
 *    3  1  flags: bit0 ready, bit1 started, bit2 stopped, bit3 armed,
 *                  bit4 running, bit5 old_routine, bit6 nfault released
 *    4  1  step + 1
 *    5  1  PWMA_ENO
 *    6  1  PWMA_CCER1
 *    7  1  PWMA_CCER2
 *    8  1  PWMA_BKR
 *    9  1  stop reason
 *   10  2  zero_crosses
 *   12  2  commutation_interval
 *   14  2  waitTime
 *   16  2  duty_cycle_setpoint
 *   18  2  duty_cycle
 *   20  2  start count
 *   22  2  commutate count
 *   24  2  comparator ISR count
 *   26  2  TMR0 ISR count
 *   28  2  nfault longest streak
 *   30  2  reserved (0)
 *   32  1  CRC-8 over bytes 0..31 (poly 0x07, seed 0)
 *
 * 33 bytes at 454545 Bd is 726 us of foreground blocking per frame, which is
 * why the poll interval is ~0.5 s rather than "as fast as possible". */
#define BENCH_DIAG_FRAME_VERSION 1
#define BENCH_DIAG_FRAME_LEN 33
static volatile uint16_t bench_diag_tmr0_count = 0;
static volatile uint16_t bench_diag_cmp_count = 0;
static volatile uint16_t bench_diag_commutate_count = 0;
static volatile uint16_t bench_diag_start_count = 0;
static volatile uint8_t bench_diag_stop_reason = 0;

static uint16_t bench_diag_last_report_tick = 0;
static uint8_t bench_diag_uart_ready = 0;

static void bench_diag_putc(char c)
{
	uint32_t guard = 100000UL;
	SBUF = c;
	while (!TI && guard != 0UL) {
		guard--;
	}
	TI = 0;
}

static void bench_diag_puts(const char *s)
{
	while (*s != '\0') {
		bench_diag_putc(*s++);
	}
}

static void bench_diag_u16(uint16_t v)
{
	char d[5];
	uint8_t n = 0;
	if (v == 0) { bench_diag_putc('0'); return; }
	while (v != 0 && n < 5) { d[n++] = (char)('0' + (v % 10)); v /= 10; }
	while (n != 0) { bench_diag_putc(d[--n]); }
}

static void bench_diag_hex8(uint8_t v)
{
	static const char h[] = "0123456789ABCDEF";
	bench_diag_putc(h[(v >> 4) & 0x0F]);
	bench_diag_putc(h[v & 0x0F]);
}

static void bench_diag_pair(const char *name, uint16_t v)
{
	bench_diag_puts(name);
	bench_diag_u16(v);
}

static void bench_diag_uart_init(void)
{
	uint16_t reload = (uint16_t)(65536UL -
		((uint32_t)CPU_FREQUENCY_MHZ * 1000000UL / 4UL / BENCH_DIAG_UART_BAUD));
	/* P3.1 is UART1 TX on the local U4 header; Timer2 remains the baud source. */
	P3 |= 0x03U;
	P3M0 = (P3M0 & (uint8_t)~0x03U) | 0x02U; /* TX push-pull, RX high-Z */
	P3M1 = (P3M1 & (uint8_t)~0x03U) | 0x01U;
	P_SW1 &= (uint8_t)~0xC0U;    /* UART1 on P3.0/P3.1 */
	/* REN=1 so the RX command channel (directAppBenchDiagRxPoll) can read
	 * requests.  Polled only: ES stays 0, so a received byte can never
	 * preempt the 20 kHz loop.  The RX pin is already a high-Z input above. */
	SCON = 0x50U;                 /* mode 1, 8 data bits, RX enabled (polled) */
	USARTCR2 = 0x00U;             /* disable parity extension: 8N1 */
	AUXR |= 0x01U | 0x04U;
	AUXR &= (uint8_t)~0x10U;
	T2H = (uint8_t)(reload >> 8);
	T2L = (uint8_t)reload;
	TI = 0;
	RI = 0;
	AUXR |= 0x10U;
	bench_diag_uart_ready = 1;
}

void directAppBenchDiagStage(const char *stage)
{
	if (bench_diag_uart_ready != 0) {
		bench_diag_puts("stage=");
		bench_diag_puts(stage);
		bench_diag_puts("\r\n");
	}
}

void directAppBenchDiagInit(void)
{
	bench_diag_uart_init();
	/* Banner stays text on purpose: it is the one line a human reads before a
	 * capture starts, and it tells the operator which baud rate to configure.
	 * Everything after it is either a stage line or a binary frame. */
	bench_diag_puts("BENCHDIAG base10 230400 8N1 TX=P3.1");
#if !BENCH_DIAG_TEXT_MODE
	bench_diag_puts(" binary v");
	bench_diag_putc((char)('0' + BENCH_DIAG_FRAME_VERSION));
#endif
	bench_diag_puts("\r\nstage=periph enable=");
	bench_diag_putc(P35 ? '1' : '0');
	bench_diag_puts(" nfault=");
	bench_diag_putc(directAppFaultPinAsserted() ? '0' : '1');
	bench_diag_puts("\r\n");
}

void directAppBenchDiagStartMotor(void) { bench_diag_start_count++; }
void directAppBenchDiagCommutate(void) { bench_diag_commutate_count++; }
void directAppBenchDiagComparatorIsr(void) { bench_diag_cmp_count++; }
void directAppBenchDiagTimer0Isr(void) { bench_diag_tmr0_count++; }
#endif

/* 10 % of the AM32 throttle travel.  AM32 maps input 47..2047 onto
 * minimum_duty_cycle..2000, so 247 lands on 227/2000 and the ceiling below
 * trims that to exactly 200.  Clamped here, next to the code that uses it, so
 * no caller can quietly raise it.
 *
 * Both the throttle and the ceiling are overridable from the Keil Define
 * field, but only together with DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1.  The
 * default target keeps the 10 % contract: raising one number alone leaves the
 * other clamp in place and the bench silently does nothing. */
#ifndef DIRECT_APP_BENCH_THROTTLE
#define DIRECT_APP_BENCH_THROTTLE 247
#endif

/* Hard duty ceiling in the same units main() uses: 0..2000 where 2000 is full.
 * With PWM_MAX_ARR 1665, 200/2000 also equals 10 % of the PWM period (166). */
#ifndef BENCH_DUTY_CEILING
#define BENCH_DUTY_CEILING 200
#endif

/* High-speed experiments (90 % and the high->low / braking tests) need the
 * ceiling above 20 %, and that ceiling is the only thing between the bench and
 * an over-current event, so it gets its own opt-in.  Reaching 90 % therefore
 * takes three separate defines, none of which is set by default:
 *
 *     DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1
 *     DIRECT_APP_BENCH_ALLOW_HIGH_SPEED=1
 *     BENCH_DUTY_CEILING=<up to 2000>
 *
 * Why a second gate rather than just raising the first limit: 90 % on a 25.2 V
 * bus is about 22.7 V of drive, i.e. tens of thousands of rpm on this motor,
 * and the bench firmware has no over-current, no stall protection and no
 * temperature action.  Keeping it behind a named define means a build log
 * states the intent.
 */
#ifndef DIRECT_APP_BENCH_ALLOW_HIGH_SPEED
#define DIRECT_APP_BENCH_ALLOW_HIGH_SPEED 0
#endif

/* Two-stage throttle ("spin up on a known-good duty, then hand over to the
 * target").
 *
 * WHY: the bench is non-monotonic.  10 % rattles, 11.2-15 % starts cleanly on
 * the first try, 20 % usually stalls at power-up and can pull the supply into
 * CC.  A single fixed throttle therefore cannot both start the motor and test
 * a high duty.  The observation is that the failure is in the *start*, not in
 * the run, so the start is done at a duty that is known to work and the target
 * duty is applied only after the loop is actually closed.
 *
 * This is not a ramp inside setInput(); it switches the value this module
 * publishes, which is what the AM32 state machine reads.  AM32's own
 * RAMP_SPEED_STARTUP still limits how fast duty_cycle itself may move.
 *
 * Stage 1 (spinning): throttle = BENCH_START_THROTTLE, i.e. base
 *                     DIRECT_APP_BENCH_THROTTLE.
 * Stage 2 (closed):   throttle = target, once the loop has been closed and
 *                     stable for BENCH_SOFT_START_SETTLE_MS.
 * Stage 3 (fault):    motor stopped or desynced -> back to stage 1, so a
 *                     relapse does not leave the large duty applied.
 *
 * Set DIRECT_APP_BENCH_SOFT_START=0 to get the old single-value behaviour.
 */
#ifndef DIRECT_APP_BENCH_SOFT_START
#define DIRECT_APP_BENCH_SOFT_START 0
#endif

/* Duty used for the start itself, in the same 0..2000 units.  The default is
 * the base throttle (10 %); the sweep built this variant at 298 = 14.9 %,
 * which is inside the window that was measured to start cleanly. */
#ifndef BENCH_SOFT_START_DUTY
#define BENCH_SOFT_START_DUTY 200
#endif

/* How long the loop must stay closed before the target duty is applied.
 * 120 ms at the measured 541 us electrical period is about 222 commutations,
 * i.e. roughly 37 electrical revolutions -- long enough that the duty is not
 * being raised during the first few commutations, short enough that the bench
 * does not wait seconds for every point. */
#ifndef BENCH_SOFT_START_SETTLE_MS
#define BENCH_SOFT_START_SETTLE_MS 120
#endif

#if DIRECT_APP_BENCH_SOFT_START
#if BENCH_SOFT_START_DUTY > BENCH_DUTY_CEILING
#error "BENCH_SOFT_START_DUTY must not exceed BENCH_DUTY_CEILING"
#endif
#endif

/* Duty sweep.
 *
 * WHY: the bench is non-monotonic -- 10 % rattles, ~15 % runs, 20 % trips
 * nFAULT -- and every point so far needed a separate flash.  A sweep walks the
 * duty up and then back down on one image and logs where it trips, which turns
 * a long flash-and-listen loop into one power-up.
 *
 * It is a linear sweep in eight steps, independent of the soft-start stage
 * machine: the sweep owns bench_active_throttle while it runs, so
 * DIRECT_APP_BENCH_SOFT_START is ignored in sweep builds.
 *
 * DOWN is deliberate, not an afterthought: drivetrain losses heat the board
 * during the up-sweep, so a purely rising sweep cannot tell "this duty is
 * unsafe" from "this duty is unsafe once warm".  The falling pass separates
 * the two: a point that trips on the way up but not on the way down is a
 * thermal or latch effect, not a duty limit.
 *
 * Every flash/variant so far has needed the operator to notice something on a
 * bench test; keep BENCH_SWEEP_CYCLES small so a bad point cannot burn the
 * bridge before power is removed. */
#ifndef DIRECT_APP_BENCH_SWEEP
#define DIRECT_APP_BENCH_SWEEP 0
#endif

/* Milliseconds held at each step, at both ends of the range. */
#ifndef BENCH_SWEEP_STEP_MS
#define BENCH_SWEEP_STEP_MS 1000
#endif

/* Number of steps in the ramp, 0..BENCH_SWEEP_STEPS inclusive. */
#ifndef BENCH_SWEEP_STEPS
#define BENCH_SWEEP_STEPS 8
#endif

/* 0 = sweep up then down forever; N = stop after N complete up+down cycles,
 * leaving the bridge off.  A finite default is safer: an unattended board
 * should not sit at the top of the range indefinitely. */
#ifndef BENCH_SWEEP_CYCLES
#define BENCH_SWEEP_CYCLES 3
#endif

#if DIRECT_APP_BENCH_SWEEP
#if BENCH_SWEEP_STEPS < 1 || BENCH_SWEEP_STEPS > 32
#error "BENCH_SWEEP_STEPS must stay within 1..32"
#endif
#if BENCH_SWEEP_STEP_MS < 200
#error "BENCH_SWEEP_STEP_MS below 200 ms cannot be observed on the bench"
#endif
#endif

/* Runaway guard.
 *
 * At 90 % the electrical period is about 90 us and a single missed zero cross
 * costs torque, not safety -- but an unloaded motor on a 25.2 V bus with no
 * load at all can keep accelerating past what the windings or the rotor will
 * take.  This bench has no over-current, no stall protection and no
 * temperature action, so the only thing that can stop it is the firmware
 * noticing that the speed is beyond a limit.
 *
 * The limit is expressed in commutation interval, not rpm: that is the
 * variable the firmware already has, and 1 us resolution.  Set to 0 to
 * disable the guard.
 *
 * interval = 60e6 / (rpm * pole_pairs * 6) -> for 7 pole pairs, 40000 rpm is
 * about 36 us.  The default is deliberately inside what 90 % could reach.
 */
#ifndef BENCH_MAX_SPEED_INTERVAL_US
#define BENCH_MAX_SPEED_INTERVAL_US 0
#endif

/* How long the overspeed condition must persist before the run is stopped.
 * 20 kHz ticks; 200 ticks = 10 ms.  Long enough to reject a single bad zero
 * cross, short enough that a genuine runaway is still caught. */
#ifndef BENCH_OVERSPEED_DEBOUNCE_TICKS
#define BENCH_OVERSPEED_DEBOUNCE_TICKS 200
#endif

/* Stop the run on nFAULT.
 *
 * The Direct App path only reads nFAULT before enabling the driver; nothing
 * polls it while the bridge is switching.  A latched DRV8320 fault therefore
 * leaves the firmware driving gate signals into a device that has shut its
 * outputs off, which is exactly the "motor coasts, LED still blinking" state
 * already seen on the bench.  When this is on, a low nFAULT stops the motor
 * and leaves the bridge released so the fault is not driven into.
 *
 * Set to 0 to keep the old behaviour (useful when a known-good run should not
 * be interrupted by a transient). */
#ifndef BENCH_STOP_ON_NFAULT
#define BENCH_STOP_ON_NFAULT 1
#endif

/* High/low duty profile with a brake window.
 *
 * Purpose: high -> low transition quality, and whether the active brake works.
 * Nothing here is a fixed duty, so this is a separate mode from the sweep.
 */
#ifndef DIRECT_APP_BENCH_PROFILE
#define DIRECT_APP_BENCH_PROFILE 0
#endif

#ifndef BENCH_PROFILE_HIGH_DUTY
#define BENCH_PROFILE_HIGH_DUTY 900     /* 45 % */
#endif

#ifndef BENCH_PROFILE_LOW_DUTY
#define BENCH_PROFILE_LOW_DUTY 200      /* 10 % */
#endif

/* 0 = coast in the third phase, which is the reference for the brake run. */
#ifndef BENCH_PROFILE_BRAKE_DUTY
#define BENCH_PROFILE_BRAKE_DUTY 1500   /* 75 % brake strength */
#endif

#ifndef BENCH_PROFILE_HIGH_MS
#define BENCH_PROFILE_HIGH_MS 2000
#endif

#ifndef BENCH_PROFILE_LOW_MS
#define BENCH_PROFILE_LOW_MS 2000
#endif

#ifndef BENCH_PROFILE_BRAKE_MS
#define BENCH_PROFILE_BRAKE_MS 1500
#endif

/* Coast gap between the brake and the next drive phase.
 * Restarting while the rotor is still turning bounces it: startMotor() resets
 * commutation_interval to 10000 us and pushes the open-loop sequence from step
 * 0, so the kick lands out of phase and the rotor kicks back or reverses.
 *
 * The gap cannot be closed by waiting for commutation_interval to rise -- with
 * the bridge floating AM32 stops updating it, and a stopped rotor has no
 * interval at all.  It is therefore a fixed coast, and it has to be long: a
 * prop-less 5-inch rotor coasts with a time constant of roughly 1-2 s, so
 * 500 ms leaves 60-80 % of the speed and is not enough after a 90 % run.
 * 2000 ms brings it to roughly 15-40 %, which is slow enough for the open-loop
 * start to take over. */
#ifndef BENCH_PROFILE_SETTLE_MS
#define BENCH_PROFILE_SETTLE_MS 2000
#endif

/* Soft start for the drive phases.
 *
 * A profile image used to publish HIGH (45 % / 90 %) on its very first tick.
 * AM32's own ramp does not help: RAMP_SPEED_STARTUP is 2 counts per 20 kHz
 * tick, so 30 -> 1800 takes ~44 ms, which a current-limited supply sees as a
 * step and answers by tripping its over-current protection before the rotor
 * has turned at all.
 *
 * The commanded throttle now ramps from BENCH_PROFILE_START_DUTY up to the
 * phase target over BENCH_PROFILE_RAMP_MS.  It is a throttle ramp, not a
 * duty_cycle ramp, so it does not fight AM32's own limiter.  It restarts after
 * every brake, because a re-drive has the same inrush as the first start.
 *
 * START_DUTY should sit inside the range that was measured to start cleanly
 * (11-15 %); the ramp then does the rest. */
#ifndef BENCH_PROFILE_START_DUTY
#define BENCH_PROFILE_START_DUTY 200    /* 10 % */
#endif

#ifndef BENCH_PROFILE_RAMP_MS
#define BENCH_PROFILE_RAMP_MS 1500
#endif

/* 0 = repeat forever. */
#ifndef BENCH_PROFILE_CYCLES
#define BENCH_PROFILE_CYCLES 3
#endif

#if DIRECT_APP_BENCH_PROFILE
#if BENCH_PROFILE_START_DUTY >= BENCH_PROFILE_HIGH_DUTY
#error "BENCH_PROFILE_START_DUTY must be below BENCH_PROFILE_HIGH_DUTY"
#endif
#if BENCH_PROFILE_RAMP_MS < 200
#error "BENCH_PROFILE_RAMP_MS below 200 ms cannot be observed on the bench"
#endif
#if BENCH_PROFILE_HIGH_DUTY > BENCH_DUTY_CEILING
#error "BENCH_PROFILE_HIGH_DUTY must not exceed BENCH_DUTY_CEILING"
#endif
#if BENCH_PROFILE_HIGH_MS < 200 || BENCH_PROFILE_LOW_MS < 200 || BENCH_PROFILE_BRAKE_MS < 200
#error "each profile phase needs at least 200 ms to be observable"
#endif
#endif

/* Inverse of input.c's map(input, 47, 2047, minimum_duty_cycle, 2000).
 * minimum_duty_cycle is startup_power / 2, i.e. 30 for BENCH_STARTUP_POWER 60.
 * Used to turn a requested start duty into the throttle the state machine
 * expects.  Kept in the range map() is fed so the result is exact. */
static int32_t benchDutyToThrottle(uint16_t duty)
{
	uint16_t out_lo = (uint16_t)minimum_duty_cycle;

	if (duty <= out_lo) {
		return 47;
	}
	if (duty >= 2000) {
		return 2047;
	}
	return (int32_t)47 + ((int32_t)(duty - out_lo) * (2047 - 47)) / (2000 - out_lo);
}

/* Throttle to publish during stage 0 (the start).
 *
 * This used to special-case BENCH_SOFT_START_DUTY == 200 by returning the
 * *target* throttle, on the theory that 200 was "the base throttle".  That is
 * wrong whenever the target is above the base: ss20s10 asked for a 10 % start
 * and silently got 20 %, so it started at the very duty it was meant to avoid
 * and could not answer the question it was built for.  200 is simply 10 % and
 * benchDutyToThrottle(200) already returns the right value. */
static int32_t benchStartThrottle(void)
{
	return benchDutyToThrottle(BENCH_SOFT_START_DUTY);
}

#ifndef DIRECT_APP_BENCH_ALLOW_OVER_10PCT
#define DIRECT_APP_BENCH_ALLOW_OVER_10PCT 0
#endif

/* AM32 plays a short three note confirmation (playInputTune()) at the moment it
 * arms.  The bench has no throttle input, so main()'s arming handshake
 * (!armed -> adjusted_input == 0 for 1 s) never runs and that tone would never
 * be heard.
 *
 * OFF BY DEFAULT.  It costs 300 ms of silence before every start and the bench
 * is run many times per session; the startup tune already confirms the board is
 * alive and the LED shows the state.  Set to 1 to make the bench sound like
 * AM32. */
#ifndef DIRECT_APP_BENCH_ARM_TONE
#define DIRECT_APP_BENCH_ARM_TONE 0
#endif

#if !DIRECT_APP_BENCH_ALLOW_OVER_10PCT
#if DIRECT_APP_BENCH_THROTTLE < 47 || DIRECT_APP_BENCH_THROTTLE > 247
#error "DIRECT_APP_BENCH_THROTTLE must stay within 47..247 (0..10 % travel) unless DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1"
#endif
#if BENCH_DUTY_CEILING > 200
#error "BENCH_DUTY_CEILING must stay <= 200 (10 %) unless DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1"
#endif
#else
/* 20 % travel is 423: map(423, 47, 2047, 30, 2000) = 400/2000.  The hard stop
 * is 20 %, not "whatever": the bench supply is the only protection on this
 * board and the prop-less 12N14P motor already draws ~0.4 A at 10 %.
 *
 * With DIRECT_APP_BENCH_ALLOW_HIGH_SPEED the throttle range opens up to the
 * full travel, because 90 % duty needs throttle 1843 and the 430 cap would
 * reject it.  The ceiling check below still bounds the actual duty. */
#if !DIRECT_APP_BENCH_ALLOW_HIGH_SPEED
#if DIRECT_APP_BENCH_THROTTLE < 47 || DIRECT_APP_BENCH_THROTTLE > 430
#error "DIRECT_APP_BENCH_THROTTLE must stay within 47..430 (0..20 % travel) unless DIRECT_APP_BENCH_ALLOW_HIGH_SPEED=1"
#endif
#endif
#if DIRECT_APP_BENCH_THROTTLE < 47 || DIRECT_APP_BENCH_THROTTLE > 2047
#error "DIRECT_APP_BENCH_THROTTLE must stay within 47..2047"
#endif
#if !DIRECT_APP_BENCH_ALLOW_HIGH_SPEED && BENCH_DUTY_CEILING > 400
#error "BENCH_DUTY_CEILING above 400 (20 %) needs DIRECT_APP_BENCH_ALLOW_HIGH_SPEED=1"
#endif
#if BENCH_DUTY_CEILING > 2000
#error "BENCH_DUTY_CEILING must stay <= 2000"
#endif
#endif

/* Values written on a blank part.  A bench configuration, not a flight one. */
/* MUST track firmware/Inc/version.h's EEPROM_VERSION.
 *
 * main.c disarms when `eeprom_layout_version > eepromBuffer.eeppack.eeprom_version`,
 * so a block written with a lower version is rejected on the next boot and the
 * motor path is closed.  Stage C raised EEPROM_VERSION 2 -> 4 when the settings
 * struct adopted the 2.21 field layout but left this at 1, which disarmed every
 * bench image: three startup beeps, then no heartbeat and no motor, because
 * directAppBenchTick() returns early on bench_ready == 0.
 *
 * Spelled as EEPROM_VERSION rather than a literal so the two cannot drift
 * apart again; verify_direct_app.py asserts they agree. */
#define BENCH_EEPROM_VERSION      EEPROM_VERSION
#define BENCH_INPUT_TYPE          AUTO_IN
#define BENCH_MOTOR_POLES         14   /* 12N14P = 7 pole pairs */
/* 1700 KV, 12N14P.  loadEEpromSettings() computes
 *     motor_kv = (eeppack.motor_kv * 40) + 20
 * so 42 gives 1700.  This is cosmetic on this bench: it derives
 * low_rpm_level = 8 and high_rpm_level = 70, and the resulting
 * duty_cycle_maximum is 1483..5354 over the whole measured speed range, i.e.
 * far above the 200 the bench commands.  The low-rpm limit therefore never
 * binds here and changing motor_kv cannot affect the rattle.  Measured, not
 * assumed: see BENCHRUN.md 7.7.  Set it to the real value anyway so the
 * derived numbers are not nonsense if the throttle ceiling is ever raised. */
#define BENCH_MOTOR_KV            42
#define BENCH_PWM_FREQUENCY       24
#define BENCH_STARTUP_POWER       60   /* 60 -> min_startup_duty 120 of 1665 */
/* Commutation advance, 7.5 degree steps: advance = (interval >> 3) * level.
 * 0 = 0 deg, 1 = 7.5, 2 = 15 (AM32 default), 3 = 22.5.
 * Overridable from the Keil Define field so the advance sweep is one rebuild
 * per point.  loadEEpromSettings() clamps anything > 3 back to 2, so the
 * compile-time check below and the runtime clamp agree. */
#ifndef DIRECT_APP_BENCH_ADVANCE_LEVEL
#define DIRECT_APP_BENCH_ADVANCE_LEVEL 2
#endif

#if DIRECT_APP_BENCH_ADVANCE_LEVEL < 0 || DIRECT_APP_BENCH_ADVANCE_LEVEL > 3
#error "DIRECT_APP_BENCH_ADVANCE_LEVEL must stay within 0..3 (0..22.5 deg)"
#endif

#define BENCH_ADVANCE_LEVEL       DIRECT_APP_BENCH_ADVANCE_LEVEL
#define BENCH_BEEP_VOLUME         5
#define BENCH_SINE_CHANGEOVER     5
#define BENCH_DRAG_BRAKE          10
#define BENCH_DRIVING_BRAKE       10
#define BENCH_SINE_MODE_POWER     5
#define BENCH_TEMP_LIMIT          255
#define BENCH_CURRENT_LIMIT       0    /* 0 = do not enable the current limiter */

/* Settings revision.  Stored in the reserved byte at offset 2, which nothing
 * else reads.
 *
 * Bumping this is no longer required when a BENCH_* value changes:
 * benchSettingsMatch() compares the stored fields against the current macros,
 * so any difference triggers a rewrite.  The revision is kept as a coarse
 * "this block came from a bench build" marker and for the rare case where a
 * change would otherwise be invisible (for example the meaning of a field
 * changing without its value changing).  Bump it in that case. */
#define BENCH_SETTINGS_REV        2

static uint8_t bench_ready = 0;
static uint8_t bench_started = 0;


/* delayMillis() with the watchdog fed along the way.
 *
 * The watchdog period here is 12 * 32768 * 2^(WDT_PS+1) / 40 MHz = 314.6 ms
 * for WDT_PS = 4, so any single delayMillis() longer than about 300 ms resets
 * the part.  The diagnostic blink patterns below use 700 ms on-times, which
 * silently turned a "4 flashes" report into "one ~300 ms flash, then reboot"
 * and made the answer unreadable.  Feed the dog every 100 ms instead of
 * remembering to keep every delay short. */
static void benchDelayMs(uint16_t ms)
{
	while (ms > 100) {
		delayMillis(100);
		RELOAD_WATCHDOG_COUNTER();
		ms = (uint16_t)(ms - 100);
	}
	if (ms != 0) {
		delayMillis(ms);
		RELOAD_WATCHDOG_COUNTER();
	}
}
/* Counts every entry into directAppBenchTick(), i.e. every 20 kHz interrupt.
 * Not behind DIRECT_APP_BENCH_DIAG on purpose: "did the interrupt run at all"
 * is the first question on a board whose only output is one LED, and the diag
 * build is a whole extra flash cycle. */
volatile uint16_t bench_tick_count = 0;
/* Failure blink state for the `!bench_ready` path in directAppBenchTick().
 * Counts half-periods (100 ms each) so the pattern needs no timer of its own. */
static uint8_t bench_diag_blink_left = 0;
static uint8_t bench_diag_blink_pause = 0;
#if DIRECT_APP_BENCH_DIAG
static uint8_t bench_stopped_diag = 0;

uint8_t directAppBenchReady(void)
{
	return bench_ready;
}

uint8_t directAppBenchStarted(void)
{
	return bench_started;
}

uint8_t directAppBenchStopped(void)
{
	return bench_stopped_diag;
}

/* Record the reason, then stop.  Only the diagnostic image carries a reason
 * code; the production call sites expand to a plain benchStopMotor() so the
 * base HEX stays byte-identical. */
#define BENCH_STOP_MOTOR(reason) do { bench_diag_stop_reason = (reason); benchStopMotor(); } while (0)
#else
#define BENCH_STOP_MOTOR(reason) benchStopMotor()
#endif

#if DIRECT_APP_BENCH_DIAG
#if !BENCH_DIAG_TEXT_MODE
/* Binary frame transmitter.
 *
 * Fixed 33 byte layout so the host can index it without parsing; see the
 * BENCH_DIAG_FRAME_LEN comment block above for the field table.  Built in a
 * local buffer first, because the CRC covers the whole frame and cannot be
 * computed while streaming.
 *
 * Called from the foreground only.  33 bytes at 454545 Bd is 726 us of blocking
 * time; putting that in an ISR would destroy the 20 kHz loop, which is why this
 * is a foreground function and why the poll interval is ~0.5 s. */
static void bench_diag_send_frame(void)
{
	uint8_t f[BENCH_DIAG_FRAME_LEN];
	uint8_t i;
	uint8_t flags;
	uint16_t tmr0;
	uint16_t cmp;
	uint16_t comm;
	uint16_t start;
	uint8_t reason;

	/* Snapshot the ISR counters with interrupts masked: each is 16 bit and is
	 * incremented from an ISR, so an unmasked read can tear. */
	__disable_irq();
	tmr0 = bench_diag_tmr0_count;
	cmp = bench_diag_cmp_count;
	comm = bench_diag_commutate_count;
	start = bench_diag_start_count;
	reason = bench_diag_stop_reason;
	__enable_irq();

	flags = 0;
	if (bench_ready) {
		flags |= 0x01U;
	}
	if (bench_started) {
		flags |= 0x02U;
	}
	if (bench_stopped_diag) {
		flags |= 0x04U;
	}
	if (armed) {
		flags |= 0x08U;
	}
	if (running) {
		flags |= 0x10U;
	}
	if (old_routine) {
		flags |= 0x20U;
	}
	if (!directAppFaultPinAsserted()) {
		flags |= 0x40U;   /* 1 = released, i.e. no fault */
	}

	f[0] = 0xA5U;
	f[1] = 0xC3U;
	f[2] = BENCH_DIAG_FRAME_VERSION;
	f[3] = flags;
	f[4] = (uint8_t)(step + 1);
	f[5] = PWMA_ENO;
	f[6] = PWMA_CCER1;
	f[7] = PWMA_CCER2;
	f[8] = PWMA_BKR;
	f[9] = reason;
	f[10] = (uint8_t)zero_crosses;
	f[11] = (uint8_t)(zero_crosses >> 8);
	f[12] = (uint8_t)commutation_interval;
	f[13] = (uint8_t)(commutation_interval >> 8);
	f[14] = (uint8_t)waitTime;
	f[15] = (uint8_t)(waitTime >> 8);
	f[16] = (uint8_t)duty_cycle_setpoint;
	f[17] = (uint8_t)(duty_cycle_setpoint >> 8);
	f[18] = (uint8_t)duty_cycle;
	f[19] = (uint8_t)(duty_cycle >> 8);
	f[20] = (uint8_t)start;
	f[21] = (uint8_t)(start >> 8);
	f[22] = (uint8_t)comm;
	f[23] = (uint8_t)(comm >> 8);
	f[24] = (uint8_t)cmp;
	f[25] = (uint8_t)(cmp >> 8);
	f[26] = (uint8_t)tmr0;
	f[27] = (uint8_t)(tmr0 >> 8);
	f[28] = (uint8_t)bench_nfault_longest;
	f[29] = (uint8_t)(bench_nfault_longest >> 8);
	f[30] = 0U;
	f[31] = 0U;

	f[BENCH_DIAG_FRAME_LEN - 1] = get_crc8(f, BENCH_DIAG_FRAME_LEN - 1);

	for (i = 0; i < BENCH_DIAG_FRAME_LEN; i++) {
		bench_diag_putc((char)f[i]);
	}
}

#endif /* !BENCH_DIAG_TEXT_MODE */

void directAppBenchDiagReportNow(void)
{
	uint16_t tmr0;
	uint16_t cmp;
	uint16_t comm;
	uint16_t start;
	uint8_t reason;

#if !BENCH_DIAG_TEXT_MODE
	/* Binary is the default: same fields, fixed offsets, 33 bytes, and no
	 * string literals or decimal formatter in the image. */
	bench_diag_send_frame();
	return;
#else
	__disable_irq();
	tmr0 = bench_diag_tmr0_count;
	cmp = bench_diag_cmp_count;
	comm = bench_diag_commutate_count;
	start = bench_diag_start_count;
	reason = bench_diag_stop_reason;
	__enable_irq();

	/* Leading CRLF resynchronises the terminal: the first byte of a report can
	 * otherwise be lost while the previous line is still draining. */
	bench_diag_puts("\r\nstate ready=");
	bench_diag_putc(bench_ready ? '1' : '0');
	bench_diag_puts(" started=");
	bench_diag_putc(bench_started ? '1' : '0');
	bench_diag_puts(" stopped=");
	bench_diag_putc(bench_stopped_diag ? '1' : '0');
	bench_diag_puts(" armed=");
	bench_diag_putc(armed ? '1' : '0');
	bench_diag_puts(" running=");
	bench_diag_putc(running ? '1' : '0');
	bench_diag_puts(" old=");
	bench_diag_putc(old_routine ? '1' : '0');
	bench_diag_pair(" step=", (uint16_t)(step + 1));
	bench_diag_pair(" zc=", zero_crosses);
	bench_diag_pair(" ci=", commutation_interval);
	bench_diag_pair(" wt=", waitTime);
	bench_diag_pair(" sp=", (uint16_t)duty_cycle_setpoint);
	bench_diag_pair(" dc=", (uint16_t)duty_cycle);
	bench_diag_pair(" start=", start);
	bench_diag_pair(" com=", comm);
	bench_diag_pair(" cmp=", cmp);
	bench_diag_pair(" t0=", tmr0);
	bench_diag_pair(" stop=", reason);
	bench_diag_pair(" nl=", bench_nfault_longest);
	bench_diag_puts(" nfault=");
	bench_diag_putc(directAppFaultPinAsserted() ? '0' : '1');
	bench_diag_puts(" eno=");
	bench_diag_hex8(PWMA_ENO);
	bench_diag_puts(" ccer1=");
	bench_diag_hex8(PWMA_CCER1);
	bench_diag_puts(" ccer2=");
	bench_diag_hex8(PWMA_CCER2);
	bench_diag_puts(" bkr=");
	bench_diag_hex8(PWMA_BKR);
	bench_diag_puts("\r\n");
#endif /* BENCH_DIAG_TEXT_MODE */
}

/* RX command channel: read memory only.  No writes, no pause, no breakpoints.
 *
 * Frame format matches tools/dbg/protocol.py and the space selection matches
 * tools/dbg/mapfile.py space_base(): the address is 24-bit A23..A0 and its
 * highest byte doubles as the space selector, so no extra field is needed.
 *
 *   READ_MEM request, 8 bytes: 3C C5 01 len space addrH addrL crc
 *   PING     request, 5 bytes: 3C C5 02 00 crc
 *   response:                  A5 C3 cmd status len data... crc
 *
 * CRC-8 covers every byte before the CRC itself (poly 0x07, seed 0), the same
 * update_crc8() the rest of the firmware uses. */
#define BENCH_RX_REQ_MAGIC0  0x3CU
#define BENCH_RX_REQ_MAGIC1  0xC5U
/* The L2 response magic must NOT be the L1 frame magic (0xA5 0xC3).
 *
 * It used to be the same pair, on the theory that length and command echo would
 * tell them apart.  They cannot: the host parser synchronises on the magic and
 * then reads byte[4] as the data length, so a 33-byte L1 frame whose byte[4]
 * happens to be <= 64 makes the parser wait for that many bytes and swallow the
 * real response that follows.  On the bench this showed up as an occasional
 * "no response after 3 attempts" while the link was perfectly fine.
 *
 * 0x5C 0xC5: both non-printable (so they cannot collide with a text stage line),
 * and different from the L1 pair. */
#define BENCH_RX_RSP_MAGIC0  0x5CU
#define BENCH_RX_RSP_MAGIC1  0xC5U
#define BENCH_RX_CMD_READ    0x01U
#define BENCH_RX_CMD_PING    0x02U
#define BENCH_RX_ST_OK       0x00U
#define BENCH_RX_ST_RANGE    0x01U
#define BENCH_RX_ST_UNKNOWN  0x02U
#define BENCH_RX_ST_BADARG   0x03U
#define BENCH_RX_MAX_LEN     64U
/* Upper bound on bytes consumed per poll.  A full READ_MEM request is 8 bytes
 * and a PING is 5, so 16 drains any request that arrives between two passes
 * while still guaranteeing the function returns. */
#define BENCH_RX_DRAIN_MAX   16U
#define BENCH_RX_READ_REQ_LEN 8U
#define BENCH_RX_PING_REQ_LEN 5U
#define BENCH_RX_TIMEOUT_TICKS 2000U   /* 2000 x 50us = 100 ms */

/* Space selector values, i.e. the high byte of the 24-bit address.  These are
 * also the DATA/EDATA/XDATA limits the range check enforces. */
#define BENCH_RX_SPACE_DATA  0x00U
#define BENCH_RX_SPACE_EDATA 0x01U
#define BENCH_RX_SPACE_XDATA 0x02U
#define BENCH_RX_DATA_MAX    0x007FU
#define BENCH_RX_EDATA_MAX   0x07FFU
#define BENCH_RX_XDATA_MAX   0xFFFFU

static uint8_t bench_rx_buf[BENCH_RX_READ_REQ_LEN];
static uint8_t bench_rx_len = 0;
static uint16_t bench_rx_start_tick = 0;

/* Read one byte out of the requested space.  The caller has already checked
 * that the space is valid and that the whole run fits, so no bounds test here. */
static uint8_t bench_rx_read_byte(uint8_t space, uint16_t addr)
{
	if (space == BENCH_RX_SPACE_DATA) {
		return *(uint8_t data *)(addr);
	}
	if (space == BENCH_RX_SPACE_EDATA) {
		return *(uint8_t edata *)(addr);
	}
	return *(uint8_t xdata *)(addr);
}

/* Send one response frame.  Streaming instead of building the frame in a
 * buffer keeps 70 bytes of stack out of a 20 kHz loop that has none to spare.
 *
 * BLOCKING BUDGET: worst case 5+64+1 = 70 bytes @ 232558 Bd (the rate the
 * integer divisor actually produces for 230400) is about 3.0 ms of foreground
 * blocking.  bench_diag_putc() is bounded, so a stuck TX pin cannot hang the
 * loop.  3.0 ms is accepted because the request only arrives when a host asks
 * for it; nothing in this path runs on its own. */
static void bench_rx_send_frame(uint8_t cmd, uint8_t status, uint8_t space,
	uint16_t addr, uint8_t len)
{
	uint8_t crc = 0;
	uint8_t i;
	uint8_t b;

	crc = update_crc8(BENCH_RX_RSP_MAGIC0, crc);
	bench_diag_putc((char)BENCH_RX_RSP_MAGIC0);
	crc = update_crc8(BENCH_RX_RSP_MAGIC1, crc);
	bench_diag_putc((char)BENCH_RX_RSP_MAGIC1);
	crc = update_crc8(cmd, crc);
	bench_diag_putc((char)cmd);
	crc = update_crc8(status, crc);
	bench_diag_putc((char)status);
	crc = update_crc8(len, crc);
	bench_diag_putc((char)len);
	for (i = 0; i < len; i++) {
		b = bench_rx_read_byte(space, (uint16_t)(addr + i));
		crc = update_crc8(b, crc);
		bench_diag_putc((char)b);
	}
	bench_diag_putc((char)crc);
}

/* Poll one RX byte if one is waiting.  Never blocks and never enables the UART
 * interrupt, so this cannot disturb the 20 kHz loop: it costs a couple of
 * instructions per pass when the line is idle. */
void directAppBenchDiagRxPoll(void)
{
	uint8_t c;
	uint8_t cmd;
	uint8_t len;
	uint8_t space;
	uint8_t crc;
	uint8_t i;
	uint16_t addr;
	uint16_t max_addr;
	uint8_t drain;

	/* A partial frame must not sit in the buffer forever: a host that is
	 * unplugged mid-request would otherwise leave the parser wedged and the
	 * next request would be spliced onto the stale prefix. */
	if (bench_rx_len != 0U &&
	    (uint16_t)(tenkhzcounter - bench_rx_start_tick) > BENCH_RX_TIMEOUT_TICKS) {
		bench_rx_len = 0U;
	}

	/* Drain whatever is already in the receiver, then return.
	 *
	 * This used to consume exactly one byte per call.  A READ_MEM request is
	 * 8 bytes, so the host had to wait for the main loop to come round eight
	 * times -- and each pass also runs the AM32 state machine.  That capped
	 * the achievable sample rate far below what the wire allows (26 bytes per
	 * round trip is 1.12 ms at 232558 Bd, i.e. ~890 Hz).  Draining is still
	 * non-blocking: the loop only runs while RI is set, which means a byte is
	 * already there, and the bound stops a stuck RI from spinning.
	 */
	for (drain = 0U; drain < BENCH_RX_DRAIN_MAX; drain++) {
		if (!RI) {
			return;
		}
		c = SBUF;
		RI = 0;

	if (bench_rx_len == 0U) {
		if (c == BENCH_RX_REQ_MAGIC0) {
			bench_rx_buf[0] = c;
			bench_rx_len = 1U;
			bench_rx_start_tick = tenkhzcounter;
		}
		return;
	}

	if (bench_rx_len == 1U) {
		if (c == BENCH_RX_REQ_MAGIC1) {
			bench_rx_buf[1] = c;
			bench_rx_len = 2U;
		} else {
			bench_rx_len = 0U;      /* not a magic pair: start over */
		}
		return;
	}

	bench_rx_buf[bench_rx_len] = c;
	bench_rx_len++;
	cmd = bench_rx_buf[2];

	if (cmd == BENCH_RX_CMD_READ) {
		if (bench_rx_len < BENCH_RX_READ_REQ_LEN) {
			return;
		}
		crc = 0U;
		for (i = 0; i < BENCH_RX_READ_REQ_LEN - 1U; i++) {
			crc = update_crc8(bench_rx_buf[i], crc);
		}
		if (crc != bench_rx_buf[BENCH_RX_READ_REQ_LEN - 1U]) {
			bench_rx_len = 0U;      /* bad CRC: drop silently */
			return;
		}

		len = bench_rx_buf[3];
		space = bench_rx_buf[4];
		addr = (uint16_t)(((uint16_t)bench_rx_buf[5] << 8) | bench_rx_buf[6]);

		if (len < 1U || len > BENCH_RX_MAX_LEN) {
			bench_rx_send_frame(cmd, BENCH_RX_ST_BADARG, space, addr, 0U);
		} else if (space == BENCH_RX_SPACE_DATA) {
			max_addr = BENCH_RX_DATA_MAX;
		} else if (space == BENCH_RX_SPACE_EDATA) {
			max_addr = BENCH_RX_EDATA_MAX;
		} else if (space == BENCH_RX_SPACE_XDATA) {
			max_addr = BENCH_RX_XDATA_MAX;
		} else {
			bench_rx_send_frame(cmd, BENCH_RX_ST_RANGE, space, addr, 0U);
			bench_rx_len = 0U;
			return;
		}

		/* addr + len - 1 has to stay inside the space.  Subtracting instead
		 * of adding keeps this in 16 bits, so a request near 0xFFFF cannot
		 * wrap past the limit. */
		if (addr > max_addr ||
		    (uint16_t)(max_addr - addr) < (uint16_t)(len - 1U)) {
			bench_rx_send_frame(cmd, BENCH_RX_ST_RANGE, space, addr, 0U);
		} else {
			bench_rx_send_frame(cmd, BENCH_RX_ST_OK, space, addr, len);
		}
		bench_rx_len = 0U;
		return;
	}

	if (cmd == BENCH_RX_CMD_PING) {
		if (bench_rx_len < BENCH_RX_PING_REQ_LEN) {
			return;
		}
		crc = 0U;
		for (i = 0; i < BENCH_RX_PING_REQ_LEN - 1U; i++) {
			crc = update_crc8(bench_rx_buf[i], crc);
		}
		if (crc != bench_rx_buf[BENCH_RX_PING_REQ_LEN - 1U]) {
			bench_rx_len = 0U;
			return;
		}
		bench_rx_send_frame(cmd, BENCH_RX_ST_OK, 0U, 0U, 0U);
		bench_rx_len = 0U;
		return;
	}

	/* Unknown command: answer as soon as the command byte is in, so an
	 * unsupported request cannot wedge the parser.  Whatever bytes follow are
	 * discarded by the magic resync above. */
	bench_rx_send_frame(cmd, BENCH_RX_ST_UNKNOWN, 0U, 0U, 0U);
	bench_rx_len = 0U;
	}
}

void directAppBenchDiagPoll(void)
{
	uint16_t now = tenkhzcounter;

#if DIRECT_APP_BENCH_DIAG_NO_FRAMES
	/* The RX channel owns the link; sending frames here would only steal
	 * bandwidth and interleave with responses. */
	(void)now;
	return;
#else
	if ((uint16_t)(now - bench_diag_last_report_tick) < 10000U) {
		return;
	}
	bench_diag_last_report_tick = now;
	directAppBenchDiagReportNow();
#endif
}
#endif

/* Set at the very end of directAppBenchInit(), i.e. once the DRV8320 has been
 * enabled and the tunes have finished.  directAppBenchTick() does nothing
 * before this, so the nFAULT guard cannot latch a stop while the driver is
 * still asleep. */

/* Compare the stored block against the values this build wants.  The revision
 * byte alone is not enough: if somebody changes a BENCH_* macro and forgets to
 * bump BENCH_SETTINGS_REV, the old "revision matches, skip the write" path
 * would silently keep the stale value and the A/B test would look like "this
 * parameter has no effect".  Comparing the live values removes that failure
 * mode.
 *
 * IMPORTANT: this must cover *every* field the write path below sets.  A field
 * that is written but not compared here is invisible to the check, so changing
 * its BENCH_* macro would still be skipped.  Keep the two lists in sync. */
static uint8_t benchSettingsMatch(void)
{
	uint16_t i;

	if (eepromBuffer.eeppack.reserved_1 != BENCH_SETTINGS_REV ||
	    eepromBuffer.eeppack.eeprom_version != BENCH_EEPROM_VERSION ||
	    eepromBuffer.eeppack.version.major != VERSION_MAJOR ||
	    eepromBuffer.eeppack.version.minor != VERSION_MINOR ||
	    eepromBuffer.eeppack.name.firmware_name[0] != 'B' ||
	    eepromBuffer.eeppack.name.firmware_name[1] != 'E' ||
	    eepromBuffer.eeppack.name.firmware_name[2] != 'N' ||
	    eepromBuffer.eeppack.name.firmware_name[3] != 'C' ||
	    eepromBuffer.eeppack.name.firmware_name[4] != 'H' ||
	    eepromBuffer.eeppack.dir_reversed != 0 ||
	    eepromBuffer.eeppack.bi_direction != 0 ||
	    eepromBuffer.eeppack.use_sine_start != 0 ||
	    eepromBuffer.eeppack.comp_pwm != 0 ||
	    eepromBuffer.eeppack.variable_pwm != 0 ||
	    eepromBuffer.eeppack.stuck_rotor_protection != 0 ||
	    eepromBuffer.eeppack.advance_level != BENCH_ADVANCE_LEVEL ||
	    eepromBuffer.eeppack.auto_advance != 0 ||
	    eepromBuffer.eeppack.pwm_frequency != BENCH_PWM_FREQUENCY ||
	    eepromBuffer.eeppack.startup_power != BENCH_STARTUP_POWER ||
	    eepromBuffer.eeppack.motor_kv != BENCH_MOTOR_KV ||
	    eepromBuffer.eeppack.motor_poles != BENCH_MOTOR_POLES ||
	    eepromBuffer.eeppack.brake_on_stop != 0 ||
	    eepromBuffer.eeppack.stall_protection != 0 ||
	    eepromBuffer.eeppack.beep_volume != BENCH_BEEP_VOLUME ||
	    eepromBuffer.eeppack.telemetry_on_interval != 0 ||
	    eepromBuffer.eeppack.servo.low_threshold != 0 ||
	    eepromBuffer.eeppack.servo.high_threshold != 0 ||
	    eepromBuffer.eeppack.servo.neutral != 0 ||
	    eepromBuffer.eeppack.servo.dead_band != 0 ||
	    eepromBuffer.eeppack.low_voltage_cut_off != 0 ||
	    eepromBuffer.eeppack.low_cell_volt_cutoff != 0 ||
	    eepromBuffer.eeppack.rc_car_reverse != 0 ||
	    eepromBuffer.eeppack.use_hall_sensors != 0 ||
	    eepromBuffer.eeppack.sine_mode_changeover_thottle_level != BENCH_SINE_CHANGEOVER ||
	    eepromBuffer.eeppack.drag_brake_strength != BENCH_DRAG_BRAKE ||
	    eepromBuffer.eeppack.driving_brake_strength != BENCH_DRIVING_BRAKE ||
	    eepromBuffer.eeppack.limits.temperature != BENCH_TEMP_LIMIT ||
	    eepromBuffer.eeppack.limits.current != BENCH_CURRENT_LIMIT ||
	    eepromBuffer.eeppack.sine_mode_power != BENCH_SINE_MODE_POWER ||
	    eepromBuffer.eeppack.input_type != BENCH_INPUT_TYPE) {
		return 0;
	}

	/* tune[] is written as all-0xFF ("no custom tune"). */
	for (i = 0; i < sizeof(eepromBuffer.eeppack.tune); i++) {
		if (eepromBuffer.eeppack.tune[i] != 0xFF) {
			return 0;
		}
	}
	return 1;
}

/* ------------------------------------------------------------------------- */
/* Duty sweep                                                                 */
/* ------------------------------------------------------------------------- */

/* Sweep state.  Separate from the soft-start stage machine on purpose: the two
 * would fight over bench_active_throttle, and a sweep has to be a clean,
 * monotonic statement about one variable. */
static uint16_t bench_sweep_tick = 0;
static uint8_t  bench_sweep_dir = 1;    /* 1 = up, 0 = down */
static int8_t   bench_sweep_pt = 0;     /* 0..BENCH_SWEEP_STEPS */
static uint16_t bench_sweep_cycles = 0;
static uint8_t  bench_sweep_done = 0;   /* latched after BENCH_SWEEP_CYCLES */
static uint8_t  bench_sweep_high = 0;   /* sets in the upper half of the range */

/* Duty for one point of the sweep.
 *
 * The lower end is the start duty rather than 0: below it AM32 cannot start
 * at all, so sweeping there would only produce a stopped motor and say nothing
 * about the duty limit.  The upper end is BENCH_DUTY_CEILING. */
static uint16_t benchSweepDuty(uint8_t point)
{
	uint16_t lo = BENCH_SOFT_START_DUTY;
	uint16_t hi = BENCH_DUTY_CEILING;

	if (hi <= lo) {
		return lo;
	}
	return (uint16_t)(lo + ((uint32_t)(hi - lo) * point) / BENCH_SWEEP_STEPS);
}

/* One 20 kHz tick of the sweep.  Returns the throttle to publish. */
static int32_t benchSweepTick(void)
{
	uint16_t hold = (uint16_t)((LOOP_FREQUENCY_HZ / 1000) * BENCH_SWEEP_STEP_MS);

	if (bench_sweep_done) {
		return 0;               /* 0 = leave the bridge off */
	}

	if (++bench_sweep_tick >= hold) {
		bench_sweep_tick = 0;

		if (bench_sweep_dir) {
			if (bench_sweep_pt < BENCH_SWEEP_STEPS) {
				bench_sweep_pt++;
			} else {
				/* Top of the range reached: turn round. */
				bench_sweep_dir = 0;
			}
		} else {
			if (bench_sweep_pt > 0) {
				bench_sweep_pt--;
			} else if (BENCH_SWEEP_CYCLES != 0) {
				bench_sweep_cycles++;
				if (bench_sweep_cycles >= BENCH_SWEEP_CYCLES) {
					bench_sweep_done = 1;
					return 0;
				}
				bench_sweep_dir = 1;
			}
		}
	}

	/* Latch "the sweep has been in its upper half" so the LED can show it. */
	if (bench_sweep_pt * 2 >= BENCH_SWEEP_STEPS) {
		bench_sweep_high = 1;
	}

	return benchDutyToThrottle(benchSweepDuty(bench_sweep_pt));
}

#if DIRECT_APP_BENCH_SWEEP
/* Sweep read-out on the status LED, so the bench can tell roughly where the
 * sweep is without a scope: N short flashes, then a pause, where N is the
 * point index+1.  A rising count means the up-sweep, a falling one the
 * down-sweep.  It is deliberately coarse -- the scope shows the duty exactly,
 * this only prevents "which point is it on now" guesswork. */
static void benchSweepLed(void)
{
	static uint8_t  flashes_left = 0;
	static uint8_t  phase_ticks = 0;
	/* 50 ms per half-phase: a flash is 50 ms on + 50 ms off. */
	uint16_t half = (uint16_t)(LOOP_FREQUENCY_HZ / 40);

	if (bench_sweep_done) {
		STATUS_LED_PIN = 1;      /* solid on = sweep finished, bridge off */
		return;
	}

	if (flashes_left == 0 && phase_ticks == 0) {
		flashes_left = (uint8_t)(bench_sweep_pt + 1);
	}

	phase_ticks++;
	if (phase_ticks < half) {
		return;
	}
	phase_ticks = 0;

	if (flashes_left) {
		STATUS_LED_PIN = !STATUS_LED_PIN;
		if (STATUS_LED_PIN == 0) {
			flashes_left--;
		}
	}
}
#endif

#if DIRECT_APP_BENCH_PROFILE
/* ------------------------------------------------------------------------- */
/* High/low profile and braking test                                          */
/* ------------------------------------------------------------------------- */

/* A three-phase profile: hold HIGH for BENCH_PROFILE_HIGH_MS, drop to LOW for
 * BENCH_PROFILE_LOW_MS, then brake for BENCH_PROFILE_BRAKE_MS, repeat.
 *
 * This exists to answer one question that no fixed-duty image can: does the
 * drive stay in control when the duty is taken away at speed, and does the
 * brake do what it claims.  The two failure modes look different and this
 * separates them:
 *
 *   - dropping to LOW and losing sync (rattle, or a long recovery) is a
 *     high->low control problem;
 *   - braking instead of coasting shows up as a much shorter spin-down, and a
 *     braking fault shows up as nFAULT during the brake window.
 *
 * Coast is offered as an alternative to brake (BENCH_PROFILE_BRAKE_DUTY = 0)
 * so the same profile can measure the natural spin-down for comparison.  A
 * brake figure without the coast figure next to it means nothing.
 */
static uint16_t bench_profile_tick = 0;
static uint8_t  bench_profile_phase = 0;  /* 0 high, 1 low, 2 brake */
static uint16_t bench_profile_cycles = 0;
static uint8_t  bench_profile_done = 0;

/* Soft-start ramp state for the drive phases. */
static uint8_t  bench_ramp_active = 0;
static uint16_t bench_ramp_steps = 0;

/* Duty the current drive phase is heading for (0 in brake/settle). */
static uint16_t benchProfileDutyTarget(void)
{
	switch (bench_profile_phase) {
	case 0:  return (uint16_t)BENCH_PROFILE_HIGH_DUTY;
	case 1:  return (uint16_t)BENCH_PROFILE_LOW_DUTY;
	default: return 0;
	}
}

static int32_t benchProfileThrottle(uint8_t phase)
{
	switch (phase) {
	case 0:
		return benchDutyToThrottle((uint16_t)BENCH_PROFILE_HIGH_DUTY);
	case 1:
		return benchDutyToThrottle((uint16_t)BENCH_PROFILE_LOW_DUTY);
	case 2:
		return benchDutyToThrottle((uint16_t)BENCH_PROFILE_BRAKE_DUTY);
	default:
		return 0;               /* settle: nothing driven */
	}
}

/* Enter the brake/coast phase.
 *
 * The brake must be re-applied every tick, not once on the transition.
 * main.c recomputes SET_DUTY_CYCLE_ALL() and SET_AUTO_RELOAD_PWM() on every
 * 20 kHz pass from duty_cycle / prop_brake_active, so a single write here is
 * overwritten ~50 us later by the normal six-step duty.  That is why the
 * brake "sometimes does not hold": it was only in effect until the next tick.
 *
 * prop_brake_active is what tells main.c to use prop_brake_duty_cycle instead
 * of duty_cycle, so it has to be set for the brake to survive that pass.  It
 * also stops commutate() from re-applying comStep[] (commutate.c:114-116),
 * which would otherwise put the six-step CCER back over the brake CCER.
 *
 * duty_cycle is zeroed so that leaving the brake cannot resume at the last
 * driving duty; without it the motor jumps back to full drive the instant the
 * brake ends, which is the "bounces back" behaviour seen on the bench. */
static void benchStartBrake(void)
{
	uint16_t arr = (uint16_t)PWM_MAX_ARR;
	uint16_t duty = (uint16_t)BENCH_PROFILE_BRAKE_DUTY;

	duty_cycle = 0;
	last_duty_cycle = 0;
	duty_cycle_setpoint = 0;

	if (duty == 0) {
		prop_brake_active = 0;
		allOff();               /* coast, for the comparison run */
		return;
	}
	if (duty > 1980) {
		duty = 1980;            /* 1980/2000 is the strongest brake AM32 uses */
	}
	maskPhaseInterrupts();
	proportionalBrake();
	prop_brake_duty_cycle = duty;
	prop_brake_active = 1;
	SET_DUTY_CYCLE_ALL((uint16_t)(arr - ((duty * arr) / 2000)));
}

/* Refresh the brake compare value without touching the bridge configuration.
 * Called every tick from the brake phase; see benchStartBrake() for why the
 * value has to be re-asserted. */
static void benchHoldBrake(void)
{
	uint16_t arr = (uint16_t)PWM_MAX_ARR;
	uint16_t duty = (uint16_t)BENCH_PROFILE_BRAKE_DUTY;

	if (duty == 0) {
		return;                 /* coast: allOff() already left it floating */
	}
	if (duty > 1980) {
		duty = 1980;
	}
	prop_brake_active = 1;
	prop_brake_duty_cycle = duty;
	SET_DUTY_CYCLE_ALL((uint16_t)(arr - ((duty * arr) / 2000)));
}

/* Leave the brake/coast phase and release the bridge.
 *
 * Everything that could pull on the rotor is cleared here:
 *
 *  - prop_brake_active off, so main.c stops applying the brake level;
 *  - duty_cycle / last_duty_cycle / duty_cycle_setpoint zeroed, so the next
 *    drive phase cannot inherit the brake or the previous driving duty;
 *  - allOff() instead of comStep[step]().  Re-applying the six-step CCER at
 *    this instant energises one phase while the rotor is still turning, which
 *    is a torque pulse in the middle of a coast -- that showed up on the bench
 *    as the motor bouncing or kicking backwards once after the brake.  The
 *    bridge must stay floating until a real start sequence runs.
 *  - running = 0, so the next setInput() takes its start path
 *    (allOff(), startMotor(), running = 1) rather than resuming from stale
 *    estimator state.
 *
 * old_routine is cleared rather than set: input.c only calls startMotor()
 * when running == 0 && !old_routine, so leaving it set would produce a
 * "running" motor with no commutation source. */
static void benchEndBrake(void)
{
	maskPhaseInterrupts();
	prop_brake_active = 0;      /* main.c must go back to normal duty */
	prop_brake_duty_cycle = 0;
	duty_cycle = 0;
	last_duty_cycle = 0;
	duty_cycle_setpoint = 0;
	allOff();                   /* float the bridge, do not energise a phase */
	SET_DUTY_CYCLE_ALL(0);
	zero_crosses = 0;
	old_routine = 0;
	bemfcounter = 0;
	zcfound = 0;
	/* Force the next setInput() through its start path. */
	running = 0;
}

static void benchProfileTick(void)
{
	uint16_t hold;
	static const uint8_t phases = 4;

	if (bench_profile_done) {
		return;
	}

	switch (bench_profile_phase) {
	case 0:  hold = (uint16_t)((LOOP_FREQUENCY_HZ / 1000) * BENCH_PROFILE_HIGH_MS);  break;
	case 1:  hold = (uint16_t)((LOOP_FREQUENCY_HZ / 1000) * BENCH_PROFILE_LOW_MS);   break;
	case 2:  hold = (uint16_t)((LOOP_FREQUENCY_HZ / 1000) * BENCH_PROFILE_BRAKE_MS); break;
	default: hold = (uint16_t)((LOOP_FREQUENCY_HZ / 1000) * BENCH_PROFILE_SETTLE_MS); break;
	}

	if (++bench_profile_tick < hold) {
		return;
	}
	bench_profile_tick = 0;

	bench_profile_phase++;
	if (bench_profile_phase >= phases) {
		bench_profile_phase = 0;
		bench_profile_cycles++;
		if (BENCH_PROFILE_CYCLES != 0 && bench_profile_cycles >= BENCH_PROFILE_CYCLES) {
			bench_profile_done = 1;
		}
	}

	/* Entering the brake/coast phase switches the bridge away from the normal
	 * six-step map; leaving it has to switch back, or the next HIGH phase
	 * publishes a throttle into a disabled bridge and the motor never spins
	 * again. */
	if (bench_profile_phase == 2) {
		benchStartBrake();
	} else if (bench_profile_phase == 3) {
		benchEndBrake();        /* release the brake, but do not drive yet */
	} else {
		/* Entering a drive phase: restart the soft-start ramp.  A re-drive has
		 * the same inrush as the first start, so it must not jump straight to
		 * the phase target either. */
		bench_ramp_active = 1;
		bench_ramp_steps = 0;
	}
}
#endif /* DIRECT_APP_BENCH_PROFILE */

/* ------------------------------------------------------------------------- */
/* Settings bootstrap                                                         */
/* ------------------------------------------------------------------------- */

static uint8_t benchEepromBlank(const uint8_t *buffer, uint16_t length)
{
	uint16_t i;

	for (i = 0; i < length; i++) {
		if (buffer[i] != 0xFF) {
			return 0;
		}
	}
	return 1;
}

uint8_t directAppBenchEnsureSettings(void)
{
	uint8_t *p = eepromBuffer.buffer;
	uint16_t i;
	uint8_t blank;

	/* The sector is rewritten only when it is blank or when it carries a bench
	 * block that differs from what this build wants.  Anything else is treated
	 * as a real configuration somebody tuned on purpose and is left alone.
	 *
	 * reserved_1 (offset 2) is unused by the rest of the firmware; this build
	 * stores the bench settings revision there.  benchSettingsMatch() also
	 * compares the individual fields, so changing a BENCH_* macro takes effect
	 * without having to remember to bump BENCH_SETTINGS_REV. */
	blank = benchEepromBlank(eepromBuffer.buffer, sizeof(eepromBuffer.buffer));
	if (!blank) {
		if (benchSettingsMatch()) {
			bench_ready = 1;
			return 1;           /* already carrying exactly this build's block */
		}
		if (eepromBuffer.eeppack.name.firmware_name[0] != 'B' ||
		    eepromBuffer.eeppack.name.firmware_name[1] != 'E' ||
		    eepromBuffer.eeppack.name.firmware_name[2] != 'N' ||
		    eepromBuffer.eeppack.name.firmware_name[3] != 'C' ||
		    eepromBuffer.eeppack.name.firmware_name[4] != 'H') {
			bench_ready = 1;
			return 1;           /* not ours: leave it untouched */
		}
		/* Our own block, older revision: fall through and rewrite it. */
	}

	for (i = 0; i < sizeof(eepromBuffer.buffer); i++) {
		p[i] = 0x00;
	}

	eepromBuffer.eeppack.reserved_1 = BENCH_SETTINGS_REV;
	eepromBuffer.eeppack.eeprom_version = BENCH_EEPROM_VERSION;
	eepromBuffer.eeppack.version.major = VERSION_MAJOR;
	eepromBuffer.eeppack.version.minor = VERSION_MINOR;
	eepromBuffer.eeppack.name.firmware_name[0] = 'B';
	eepromBuffer.eeppack.name.firmware_name[1] = 'E';
	eepromBuffer.eeppack.name.firmware_name[2] = 'N';
	eepromBuffer.eeppack.name.firmware_name[3] = 'C';
	eepromBuffer.eeppack.name.firmware_name[4] = 'H';
	eepromBuffer.eeppack.dir_reversed = 0;
	/* bi_direction = 0 makes setInput() copy newinput straight into
	 * adjusted_input, which is what lets the fixed throttle stay a fixed
	 * throttle without a receiver. */
	eepromBuffer.eeppack.bi_direction = 0;
	eepromBuffer.eeppack.use_sine_start = 0;
	eepromBuffer.eeppack.comp_pwm = 0;
	eepromBuffer.eeppack.variable_pwm = 0;
	eepromBuffer.eeppack.stuck_rotor_protection = 0;
	eepromBuffer.eeppack.advance_level = BENCH_ADVANCE_LEVEL;
	eepromBuffer.eeppack.auto_advance = 0;
	eepromBuffer.eeppack.pwm_frequency = BENCH_PWM_FREQUENCY;
	eepromBuffer.eeppack.startup_power = BENCH_STARTUP_POWER;
	eepromBuffer.eeppack.motor_kv = BENCH_MOTOR_KV;
	eepromBuffer.eeppack.motor_poles = BENCH_MOTOR_POLES;
	eepromBuffer.eeppack.brake_on_stop = 0;
	eepromBuffer.eeppack.stall_protection = 0;
	eepromBuffer.eeppack.beep_volume = BENCH_BEEP_VOLUME;
	eepromBuffer.eeppack.telemetry_on_interval = 0;
	eepromBuffer.eeppack.servo.low_threshold = 0;
	eepromBuffer.eeppack.servo.high_threshold = 0;
	eepromBuffer.eeppack.servo.neutral = 0;
	eepromBuffer.eeppack.servo.dead_band = 0;
	eepromBuffer.eeppack.low_voltage_cut_off = 0;
	eepromBuffer.eeppack.low_cell_volt_cutoff = 0;
	eepromBuffer.eeppack.rc_car_reverse = 0;
	eepromBuffer.eeppack.use_hall_sensors = 0;
	eepromBuffer.eeppack.sine_mode_changeover_thottle_level = BENCH_SINE_CHANGEOVER;
	eepromBuffer.eeppack.drag_brake_strength = BENCH_DRAG_BRAKE;
	eepromBuffer.eeppack.driving_brake_strength = BENCH_DRIVING_BRAKE;
	eepromBuffer.eeppack.limits.temperature = BENCH_TEMP_LIMIT;
	eepromBuffer.eeppack.limits.current = BENCH_CURRENT_LIMIT;
	eepromBuffer.eeppack.sine_mode_power = BENCH_SINE_MODE_POWER;
	eepromBuffer.eeppack.input_type = BENCH_INPUT_TYPE;

	/* all 0xFF tune[] = "no custom tune", so playStartupTune() uses its built
	 * in three note AM32 startup beep. */
	for (i = 0; i < sizeof(eepromBuffer.eeppack.tune); i++) {
		eepromBuffer.eeppack.tune[i] = 0xFF;
	}

	/* Record whether the IAP write itself was accepted.  The read-back below
	 * cannot tell "IAP refused" from "wrote something else", and the two need
	 * different fixes, so keep the transport's own verdict. */
	eeprom_last_write_ok = saveEEpromSettings();

	/* Prove it landed.  A rejected IAP leaves the sector blank (or at the old
	 * revision), and then loadEEpromSettings() disarms and this build falls
	 * back to safe idle instead of running on half-applied settings. */
	read_flash_bin(eepromBuffer.buffer, eeprom_address, sizeof(eepromBuffer.buffer));
	if (benchEepromBlank(eepromBuffer.buffer, sizeof(eepromBuffer.buffer)) ||
	    eepromBuffer.eeppack.reserved_1 != BENCH_SETTINGS_REV) {
		bench_ready = 0;
		return 0;
	}
	bench_ready = 1;
	return 1;
}

/* ------------------------------------------------------------------------- */
/* PWM release for the tune and the motor                                     */
/* ------------------------------------------------------------------------- */

void directAppBenchReleasePwm(void)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;

	/* Same register values as the non-Direct-App branch of PWMA_Init(): six
	 * gate pins on PWM, MOE enabled, counter running, 24 kHz.  The benchmark
	 * gates are still low here because no channel is enabled yet (CCER=0). */
	SET_AUTO_RELOAD_PWM(PWM_AUTORELOAD);
	SET_PRESCALER_PWM(0);
	PWMA_ENO = 0x3F;
	PWMA->BKR = 0x88;
	PWMA->CR1 = 0x81;
	PWMA->EGR = 0x01;
}

/* Reset-cause beacon.
 *
 * OFF BY DEFAULT.  It takes 5-8 seconds (five bit slots, each up to five
 * flashes plus gaps) and that delay lands on every single power-up, which is
 * far too much to pay once the question it answers has been answered.  Enable
 * it with DIRECT_APP_BENCH_RESET_BEACON=1 when a reset is suspected.
 *
 * Encoding: bit N flashes N+1 times, with a fixed gap between bits.  The
 * first version flashed every set bit three times, which made two adjacent set
 * bits look exactly like one long run -- the bench reported "three, three" on
 * the first boot and "six" afterwards, and that could not be resolved into
 * which flags were actually set.  Counting per bit removes the ambiguity.
 *
 *   bit0 EXRSTF    1 flash    external reset pin
 *   bit1 ROMOVF    2 flashes  ROM overflow / illegal code access
 *   bit2 SWRSTF    3 flashes  software reset
 *   bit3 WDTRSTF   4 flashes  watchdog overflow
 *   bit4 LVDRSTF   5 flashes  low voltage detect
 *
 * Reading RSTFLAG is only meaningful for the reset that just happened, and the
 * flags are cleared by writing 1, so this runs once at the top of main() and
 * then clears them. */
#ifndef DIRECT_APP_BENCH_RESET_BEACON
#define DIRECT_APP_BENCH_RESET_BEACON 0
#endif

void directAppBenchReportResetCause(void)
{
#if !DIRECT_APP_BENCH_RESET_BEACON
	/* Still clear the flags, so a later diagnosis starts from a known state,
	 * but do not spend seconds blinking. */
	*(volatile uint8_t far *)0x7EFE99UL = 0x1F;
	return;
#else
	/* RSTFLAG lives in the XFR space at 7E:FE99.  initAfterReset() has already
	 * set EAXFR, so a far read works the same way eeprom.c reads flash. */
	uint8_t flags = *(volatile uint8_t far *)0x7EFE99UL;
	uint8_t mask;
	uint8_t flashes;
	uint8_t i;

	/* Clear what was just read so the next boot reports only its own cause.
	 * Writing 1 clears (manual 8.1.4); writing 0 does nothing. */
	*(volatile uint8_t far *)0x7EFE99UL = 0x1F;

	/* "bit" is a C251 keyword, hence mask rather than bit. */
	mask = 0x01;
	flashes = 1;
	while (mask != 0x20) {
		if (flags & mask) {
			for (i = 0; i < flashes; i++) {
				STATUS_LED_PIN = 1;
				delayMillis(120);
				RELOAD_WATCHDOG_COUNTER();
				STATUS_LED_PIN = 0;
				delayMillis(120);
				RELOAD_WATCHDOG_COUNTER();
			}
		} else {
			/* One short blink's worth of silence keeps the bit slots
			 * evenly spaced whether set or clear, so the position of a
			 * burst is unambiguous. */
			delayMillis(240);
			RELOAD_WATCHDOG_COUNTER();
		}
		/* Always separate consecutive bits by more than one flash period. */
		delayMillis(600);
		RELOAD_WATCHDOG_COUNTER();
		mask <<= 1;
		flashes++;
	}
	/* Long pause before the tunes start. */
	delayMillis(1000);
	RELOAD_WATCHDOG_COUNTER();
#endif	/* DIRECT_APP_BENCH_RESET_BEACON */
}

/* ------------------------------------------------------------------------- */
/* Arm + hold throttle                                                        */
/* ------------------------------------------------------------------------- */

/* Soft-start state.  Kept file-static so the 20 kHz tick can drive it without
 * adding a public interface. */
static uint8_t  bench_stage = 0;        /* 0 = starting, 1 = closed loop */
static uint16_t bench_settle_ticks = 0;
static uint8_t  bench_settle_done = 0;

/* Throttle this module currently publishes.  Stage 1 uses the start duty and
 * stage 2 uses the configured target; everything below reads this, never the
 * macro directly, so the two stages cannot drift apart. */
static int32_t bench_active_throttle = 0;

/* Bring the motor to a controlled stop and leave the bridge idle.
 *
 * This is only reached at the end of a finite sweep.  It has to do more than
 * publish a zero throttle: AM32 keeps commutating from its own timer, so a
 * zero command alone would leave the bridge switching with no throttle
 * reference.  Clearing running stops the state machine, allOff() releases the
 * six CCER enables, and masking the commutation interrupts stops the timer
 * from re-entering.  The driver stays enabled (ENABLE high) so nFAULT keeps
 * reporting and a re-arm does not need the 1 ms wake-up again. */
static void benchStopMotor(void)
{
#if DIRECT_APP_BENCH_DIAG
	bench_stopped_diag = 1;
#endif
	maskPhaseInterrupts();
	running = 0;
	old_routine = 1;
	duty_cycle = 0;
	duty_cycle_setpoint = 0;
	last_duty_cycle = 0;
	allOff();
}

void directAppBenchInit(void)
{
	uint8_t i;

	if (!bench_ready) {
		return;     /* no settings block: leave the image disarmed */
	}

	/* Re-assert what the bench needs, in case the stored block differed. */
	eepromBuffer.eeppack.bi_direction = 0;
	eepromBuffer.eeppack.use_sine_start = 0;
	eepromBuffer.eeppack.rc_car_reverse = 0;
	eepromBuffer.eeppack.stuck_rotor_protection = 0;
	eepromBuffer.eeppack.stall_protection = 0;
	eepromBuffer.eeppack.brake_on_stop = 0;

#if DIRECT_APP_BENCH_ARM_TONE
	/* The AM32 arming confirmation, which the normal path cannot produce here
	 * (see DIRECT_APP_BENCH_ARM_TONE).  It has to run BEFORE the throttle is
	 * published and armed is set: playInputTune() reprograms the PWM
	 * prescaler, auto reload and compare values for ~300 ms, and starting the
	 * motor during that window would corrupt both the tune and the first
	 * commutation.
	 *
	 * main() has already called directAppEnableDriver() and
	 * directAppBenchReleasePwm(), so the bridge is awake and the tune is
	 * audible on the windings.
	 *
	 * The watchdog is already running here (main() calls IWDG_Init() right
	 * after playStartupTune(), before this function).  Its period is
	 * 12 * 32768 * 2^(WDT_PS+1) / 40 MHz = 314.6 ms for WDT_PS = 4, and
	 * playInputTune() takes 300 ms, so the tune fits -- but only just, which
	 * is why sounds.c reloads it once per 100 ms step rather than relying on
	 * the margin. */
	playInputTune();
	RELOAD_WATCHDOG_COUNTER();
#endif

#if DIRECT_APP_BENCH_SWEEP
	/* The sweep starts at the bottom of its range and owns the throttle from
	 * the first tick; there is no separate start stage because the bottom of
	 * the range IS the known-good start duty. */
	bench_active_throttle = benchDutyToThrottle(benchSweepDuty(0));
	bench_sweep_tick = 0;
	bench_sweep_dir = 1;
	bench_sweep_pt = 0;
	bench_sweep_cycles = 0;
	bench_sweep_done = 0;
	bench_sweep_high = 0;
#elif DIRECT_APP_BENCH_PROFILE
	/* Start at the soft-start duty, not at the phase target.  Publishing HIGH
	 * on the first tick is what tripped the supply's over-current protection;
	 * the ramp in directAppBenchTick() then climbs to the phase target. */
	bench_active_throttle = benchDutyToThrottle((uint16_t)BENCH_PROFILE_START_DUTY);
	bench_ramp_active = 1;
	bench_ramp_steps = 0;
#elif DIRECT_APP_BENCH_SOFT_START
	/* Start on the duty that was measured to work, not on the target. */
	bench_stage = 0;
	bench_settle_ticks = 0;
	bench_settle_done = 0;
	bench_active_throttle = benchStartThrottle();
#else
	bench_active_throttle = DIRECT_APP_BENCH_THROTTLE;
#endif

	/* bi_direction = 0 makes setInput() copy newinput into adjusted_input, so
	 * the fixed throttle below is what the state machine sees. */
	newinput = bench_active_throttle;
	adjusted_input = bench_active_throttle;
	input = bench_active_throttle;
	inputSet = 1;
	signaltimeout = 0;
	zero_input_count = 0;
	armed_timeout_count = 0;
	armed = 1;

	/* input.c clamps the commanded duty to startup_max_duty_cycle while
	 * zero_crosses < 30, i.e. exactly during the open loop start this bench is
	 * trying to characterise.  That variable is 200 (= 10 %) and is only
	 * raised by USE_STARTUP_BOOST, which is not defined for this target.  Left
	 * alone it would trim a raised throttle back to 10 % for the whole start
	 * and the over-10 % experiment would look like it did nothing.  Runaway is
	 * still prevented: BENCH_DUTY_CEILING is applied to duty_cycle_setpoint
	 * every 20 kHz tick, and it is the same number used to size this window. */
	if (DIRECT_APP_BENCH_ALLOW_OVER_10PCT && startup_max_duty_cycle < BENCH_DUTY_CEILING) {
		startup_max_duty_cycle = BENCH_DUTY_CEILING;
	}

	/* Everything the bench needs is now in place: the driver is enabled, the
	 * tunes have finished and the first throttle is published.  Only from here
	 * may directAppBenchTick() start guarding and driving. */
	bench_started = 1;

	/* If the driver is not actually enabled, nothing below will spin and there
	 * is no other visible symptom.  directAppEnableDriver() silently falls
	 * back to the safe state when nFAULT is asserted during its 2 ms wake-up,
	 * so record that here: a steady LED at this point means "the bridge was
	 * never handed to us", which is a different problem from "the motor
	 * refused to start". */
	if (directAppFaultPinAsserted()) {
		/* nFAULT was already low after the driver wake-up, so the bridge was
		 * never handed over.  Use the same 120 ms cadence as the state code
		 * below and give it a distinct count: 5 flashes.  Every other pattern
		 * on this pin is 1-4 flashes at this speed, so this cannot be mistaken
		 * for a start-sequence state. */
		uint8_t k;
		for (k = 0; k < 5; k++) {
			STATUS_LED_PIN = 1;
			benchDelayMs(120);
			STATUS_LED_PIN = 0;
			benchDelayMs(120);
		}
		bench_started = 0;
		return;
	}

	/* One compact state code, three short flashes per digit, then a pause.
	 *
	 * Everything before this point has already been checked: settings block
	 * provisioned, nFAULT released after the driver wake-up.  What is left is
	 * whether the AM32 start sequence actually armed, and the four states are
	 * mutually exclusive:
	 *
	 *   1 flash  input < 47     throttle mapping never reaches the start band
	 *   2 flashes !armed        main() or a guard cleared it
	 *   3 flashes !running      startMotor() was never reached
	 *   4 flashes running       commutating; if the rotor is still, the fault
	 *                           is downstream (driver or PWM output)
	 *
	 * Deliberately short: a report that blocks for seconds while the 20 kHz
	 * loop publishes a throttle changes the thing it is measuring, and the
	 * previous version's 700 ms on-times made the count impossible to read.
	 * 120 ms per half period is unambiguous and costs under a second.
	 */
	{
		uint8_t state = 4;
		benchDelayMs(50);          /* let setInput() run at least five times */
		if (input < 47) {
			state = 1;
		} else if (!armed) {
			state = 2;
		} else if (!running) {
			state = 3;
		}
		for (i = 0; i < state; i++) {
			STATUS_LED_PIN = 1;
			benchDelayMs(120);
			STATUS_LED_PIN = 0;
			benchDelayMs(120);
		}
		benchDelayMs(600);
	}

}

void directAppBenchTick(void)
{
	static uint16_t led_ticks = 0;
	static uint8_t tick_divider = 0;
	static uint8_t bench_stopped = 0;
#if BENCH_MAX_SPEED_INTERVAL_US
	static uint16_t bench_overspeed_ticks = 0;
#endif

	bench_tick_count++;

	if (!bench_ready) {
		/* Settings provisioning failed, so the motor path stays closed.  Until
		 * now this was a silent `return`, and the image looked identical to a
		 * hang: three startup beeps, then nothing.  Blink the failure on P4.1
		 * instead, because on the bench the LED is the only output and a
		 * diagnosis that needs a UART image is one flash cycle too expensive
		 * when the answer is already known.
		 *
		 * Code: N short flashes, 1 s gap, repeat.  N counts the reason.
		 *   1  saveEEpromSettings() was refused by the IAP transport
		 *      (EEPROM area is not where the firmware thinks it is)
		 *   2  the write was accepted but the read-back differs
		 *      (page not blank and not ours, or the marker did not land)
		 * Meanwhile the 20 kHz loop keeps running, so the watchdog is fed
		 * elsewhere; nothing here blocks. */
		led_ticks++;
		if (led_ticks >= 2000) {          /* 100 ms at 20 kHz */
			led_ticks = 0;
			if (bench_diag_blink_left) {
				STATUS_LED_PIN = !STATUS_LED_PIN;
				bench_diag_blink_left--;
			} else if (bench_diag_blink_pause) {
				bench_diag_blink_pause--;
			} else {
				uint8_t reason = eeprom_last_write_ok ? 2 : 1;
				bench_diag_blink_left = (uint8_t)(reason * 2 - 1);
				bench_diag_blink_pause = 20;   /* 2 s between groups */
			}
		}
		return;
	}

	/* Nothing below is valid until directAppBenchInit() has run.
	 *
	 * bench_ready is set as soon as the EEPROM block is provisioned, which is
	 * well before main() enables the DRV8320 (ENABLE is driven high much
	 * later, at directAppEnableDriver()).  While the driver is still asleep
	 * its nFAULT output is not a reliable "no fault" indication, so the
	 * nFAULT guard below would latch a stop during that window and the motor
	 * would never start.  That is exactly what happened: after the reset loop
	 * was fixed, the bench sat stopped instead of spinning.
	 *
	 * A dedicated flag, not "throttle == 0": a sweep starts at a non-zero
	 * duty and a future mode might legitimately command zero. */
	if (!bench_started) {
		signaltimeout = 0;
		return;
	}

	/* Guards run before anything is published.  Order matters: a hardware
	 * fault wins over everything, because continuing to drive a DRV8320 that
	 * has shut its outputs off achieves nothing and hides the fault. */
	if (bench_stopped) {
		/* Keep the input timeout suppressed while stopped.
		 *
		 * AM32 increments signaltimeout every 20 kHz tick (main.c, the
		 * #else branch of tenKhzRoutine) and resets the part with
		 * NVIC_SystemReset() once it passes 0.5 s while armed.  Returning
		 * early here without clearing it meant that any stop -- including a
		 * single nFAULT glitch -- turned into a software reset half a second
		 * later, which replayed the tunes and looked like a boot loop.
		 *
		 * The bench must never reset itself: it is supposed to sit stopped
		 * until power is removed, and a reset hides the reason it stopped. */
		signaltimeout = 0;
		return;
	}

#if BENCH_STOP_ON_NFAULT
	/* nFAULT has to be debounced, not sampled once.
	 *
	 * directAppFaultPinAsserted() reconfigures the pin mode on every call, and
	 * it is called from this 20 kHz interrupt.  A single sample taken while the
	 * pin is being reconfigured, or while the DRV8320H briefly re-asserts its
	 * open-drain output, is not evidence of a real fault -- and stopping on it
	 * is permanent: benchStopMotor() sets old_routine = 1, and setInput() only
	 * calls startMotor() while old_routine is clear.  One glitch therefore ends
	 * the whole power cycle.
	 *
	 * That is exactly what happened on the bench: the image reported "3 flashes"
	 * (!running) and "1 flash" (bench_stopped) and then sat silent forever.
	 *
	 * BENCH_DIAG_NFAULT_CONFIRM_TICKS at 20 kHz is 20 ticks = 1 ms of
	 * *continuous* low.  A real DRV8320H fault holds nFAULT low until it is
	 * cleared, so 1 ms cannot hide one; a reconfiguration glitch is one or two
	 * samples.  bench_nfault_longest records the worst streak seen, so a run
	 * that survived can still report how close it came. */
	if (directAppFaultPinAsserted()) {
		if (bench_nfault_streak < 0xFFFFU) {
			bench_nfault_streak++;
		}
		if (bench_nfault_streak > bench_nfault_longest) {
			bench_nfault_longest = bench_nfault_streak;
		}
	} else {
		bench_nfault_streak = 0;
	}
#if BENCH_NFAULT_SINGLE_SAMPLE
	/* Reference behaviour: stop on the first low sample.
	 *
	 * Kept as an A/B control, not as a defensible default.  Comparing the two
	 * is how "did the debounce change how the loop behaves" gets answered
	 * without guessing: same image contents, one macro apart. */
	if (bench_nfault_streak >= 1) {
#else
	if (bench_nfault_streak >= BENCH_DIAG_NFAULT_CONFIRM_TICKS) {
#endif
		BENCH_STOP_MOTOR(1U);
		bench_stopped = 1;
		return;
	}
#endif

#if BENCH_MAX_SPEED_INTERVAL_US
	/* commutation_interval is in microseconds per commutation step and is
	 * already maintained by AM32; no extra measurement is needed.  Only
	 * meaningful while the loop is actually running.
	 *
	 * Two properties matter more than the threshold itself:
	 *
	 * 1. It must be debounced.  commutation_interval is an IIR-filtered
	 *    estimate, and a single mis-detected zero cross -- likely at high
	 *    duty, where dv/dt is large and filter_level is only 3 -- can collapse
	 *    it for one sample.  Without debouncing, one bad sample stops the run
	 *    for good, which looks exactly like "spun up, then coasted to a stop".
	 *
	 * 2. The threshold is only as good as the speed model behind it.  The
	 *    nameplate 1700 KV puts 45 % at 74 us (inside a 65 us guard), but the
	 *    measured 10 % = 12000 rpm implies an effective 4760 KV, which puts
	 *    20 % at 59 us -- already past the guard.  So the guard as originally
	 *    set would trip at a duty far below the one being tested.  It is now
	 *    off by default for profile runs and, when on, requires the condition
	 *    to hold continuously.
	 */
	if (running && !old_routine && commutation_interval != 0 &&
	    commutation_interval < BENCH_MAX_SPEED_INTERVAL_US) {
		if (++bench_overspeed_ticks >= BENCH_OVERSPEED_DEBOUNCE_TICKS) {
			BENCH_STOP_MOTOR(2U);
			bench_stopped = 1;
			return;
		}
	} else {
		bench_overspeed_ticks = 0;
	}
#endif

#if DIRECT_APP_BENCH_PROFILE
	/* The profile owns the throttle AND the bridge mode (the brake phase
	 * reconfigures CCER), so it runs instead of, not alongside, the rest. */
	if (DIRECT_APP_BENCH_ALLOW_OVER_10PCT && startup_max_duty_cycle < BENCH_DUTY_CEILING) {
		startup_max_duty_cycle = BENCH_DUTY_CEILING;
	}
	benchProfileTick();
	if (bench_profile_done) {
		BENCH_STOP_MOTOR(3U);
		bench_stopped = 1;
		return;
	}
	bench_active_throttle = benchProfileThrottle(bench_profile_phase);

	/* Soft start: never hand the target duty to the motor at t = 0.
	 *
	 * Profile images used to publish HIGH (45 % / 90 %) on the very first
	 * tick.  AM32's own ramp does not help: RAMP_SPEED_STARTUP is 2 counts per
	 * 20 kHz tick, so 30 -> 1800 takes ~44 ms, which a current-limited supply
	 * sees as a step.  The supply then trips its over-current protection
	 * before the motor has turned at all.
	 *
	 * The ramp is on the commanded throttle, not on duty_cycle, so it does not
	 * fight AM32's own ramp.  It restarts after every brake, because each
	 * re-drive has the same inrush as the first start. */
	if (bench_ramp_active && (bench_profile_phase == 0 || bench_profile_phase == 1)) {
		uint16_t target = benchProfileDutyTarget();
		uint16_t steps = (uint16_t)((LOOP_FREQUENCY_HZ / 1000) * BENCH_PROFILE_RAMP_MS);

		if (steps == 0) {
			steps = 1;
		}
		if (bench_ramp_steps < steps) {
			bench_ramp_steps++;
			bench_active_throttle = benchDutyToThrottle(
				(uint16_t)(BENCH_PROFILE_START_DUTY +
				(((uint32_t)(target - BENCH_PROFILE_START_DUTY) * bench_ramp_steps)
				 / steps)));
		} else {
			bench_ramp_active = 0;
			bench_active_throttle = benchDutyToThrottle(target);
		}
	}

	/* signaltimeout must be held down in every phase.
	 *
	 * AM32 resets the part when an armed ESC stops receiving throttle for
	 * 0.5 s.  The brake/coast phase lasts 1.5 s and deliberately does not
	 * publish a throttle, so leaving this inside the "driving phase" branch
	 * meant the timeout expired during the brake, armed dropped and the
	 * bridge was released for good. */
	signaltimeout = 0;
	armed = 1;
	inputSet = 1;

	if (bench_profile_phase == 0 || bench_profile_phase == 1) {
		/* Driving phases publish a throttle. */
		newinput = bench_active_throttle;
		adjusted_input = bench_active_throttle;
		input = bench_active_throttle;
		tick_divider++;
		if (tick_divider >= 10) {
			tick_divider = 0;
			setInput();
		}
	} else if (bench_profile_phase == 2) {
		/* Brake/coast: hold input below 47 so setInput() cannot take the
		 * "armed and input >= 47" branch and restart the motor mid-brake.
		 * running is left alone, so no startMotor() happens either. */
		input = 0;
		newinput = 0;
		adjusted_input = 0;
		/* Re-assert the brake level every tick.  main.c rewrites the compare
		 * values from duty_cycle on every 20 kHz pass, so a one-shot write at
		 * the phase transition only survives ~50 us.  Only the compare value
		 * is refreshed here; the CCER and prop_brake_active were set once by
		 * benchStartBrake() and are not touched by main.c. */
		benchHoldBrake();
	} else {
		/* Settle: bridge released by benchEndBrake(), nothing driven.
		 *
		 * The gap exists because restarting straight after a brake bounced the
		 * rotor.  startMotor() resets commutation_interval to 10000 us and
		 * pushes the open-loop sequence from step 0, so if the rotor is still
		 * turning the kick lands out of phase -- one bounce, or a brief
		 * reversal, exactly as seen on the bench.
		 *
		 * Waiting for the rotor to actually stop cannot be done from
		 * commutation_interval: with the bridge floating AM32 stops updating
		 * it, and a stopped rotor has no interval at all, so a "wait until
		 * slow" loop would never terminate.  A fixed coast long enough to let
		 * the rotor slow down is the practical criterion; the length is a
		 * bench parameter (BENCH_PROFILE_SETTLE_MS), not a guess baked into
		 * the code.
		 *
		 * Keeping input at 0 stops setInput() from starting the motor during
		 * the gap. */
		input = 0;
		newinput = 0;
		adjusted_input = 0;
	}
	return;
#endif

#if DIRECT_APP_BENCH_SWEEP
	/* The sweep owns the throttle.  Make sure the AM32 clamps cannot trim it,
	 * then step. */
	if (DIRECT_APP_BENCH_ALLOW_OVER_10PCT && startup_max_duty_cycle < BENCH_DUTY_CEILING) {
		startup_max_duty_cycle = BENCH_DUTY_CEILING;
	}
	bench_active_throttle = benchSweepTick();
	if (bench_sweep_done) {
		/* Finished: stop commanding and let the bridge go idle. */
		armed = 0;
		input = 0;
		newinput = 0;
		adjusted_input = 0;
		BENCH_STOP_MOTOR(4U);
		return;
	}
	benchSweepLed();
#else
	/* Advance the soft-start state machine before the throttle is published.
	 *
	 * Stage 0 -> 1 requires two things together: the AM32 state machine has
	 * actually left the polling (open loop) path, and it has stayed closed for
	 * BENCH_SOFT_START_SETTLE_MS.  old_routine is what AM32 clears once
	 * commutation_interval < 2000 us, so it is the closest thing to "the loop
	 * is closed" that exists in this firmware.  zero_crosses alone is not
	 * enough: it is also incremented while still desynced.
	 *
	 * Stage 1 -> 0 on a relapse.  If the motor stops or falls back into the
	 * polling path, the large duty must not stay applied, or a single bad
	 * start would sit stalled and pull the supply into CC.  Re-arming the
	 * start stage also gives AM32 a fresh run at the start duty. */
#if DIRECT_APP_BENCH_SOFT_START
	if (bench_stage == 0) {
		if (running && !old_routine && zero_crosses > 30) {
			bench_settle_ticks++;
			if (bench_settle_ticks >= (LOOP_FREQUENCY_HZ / 1000) * BENCH_SOFT_START_SETTLE_MS) {
				bench_stage = 1;
				bench_settle_done = 1;
				bench_active_throttle = DIRECT_APP_BENCH_THROTTLE;
			}
		} else {
			bench_settle_ticks = 0;
		}
	} else {
		if (!running || old_routine) {
			bench_stage = 0;
			bench_settle_ticks = 0;
			bench_active_throttle = benchStartThrottle();
		}
	}
#endif	/* DIRECT_APP_BENCH_SOFT_START */
#endif	/* DIRECT_APP_BENCH_SWEEP */

	/* "Run until the power is removed": hold the throttle and the armed state
	 * against anything that tries to drop them (desync, a cleared input, the
	 * 0.5 s armed signal timeout that would otherwise reset the part).
	 *
	 * Assign, do not clamp.  A clamp only ever raises the value, so on the
	 * 1 -> 0 transition of the soft-start state machine the throttle could
	 * never come back down to the start duty.  This module owns these three
	 * variables while the bench runs; nobody else writes them. */
	newinput = bench_active_throttle;
	armed = 1;
	inputSet = 1;
	signaltimeout = 0;

	/* Run the AM32 state machine entry point.  Nothing else calls it on this
	 * board: the PWM input capture unit is disabled (blocker B3), so the DMA
	 * completion that normally calls setInput() never fires.
	 *
	 * NOT at 20 kHz: setInput() is a large function and the 20 kHz loop is
	 * already close to its 50 us budget (README 4.1.3(f)).  Every 10th call is
	 * 2 kHz, which is far more than a fixed throttle needs. */
	tick_divider++;
	if (tick_divider >= 10) {
		tick_divider = 0;
		setInput();
	}

	/* setInput() copies newinput through to input (bi_direction = 0), so these
	 * are only a backstop for a path that lowers them again.  Assign for the
	 * same reason as above: a clamp could never bring them back down. */
	adjusted_input = bench_active_throttle;
	input = bench_active_throttle;

	/* Hard ceiling on the commanded duty as well as on the throttle.  With
	 * startup_power 60 the map() above lands on 227/2000 = 11.4 %, so clamp it
	 * to exactly 10 %: the bench request is "at most 10 %", and the smaller of
	 * the two limits should win. */
	if (bench_ready && duty_cycle_setpoint > BENCH_DUTY_CEILING) {
		duty_cycle_setpoint = BENCH_DUTY_CEILING;
	}

#if !DIRECT_APP_BENCH_SWEEP
	/* 20 kHz / 20000 = 1 Hz heartbeat on the status LED while the bridge runs,
	 * so the board does not look dead.  A sweep build drives the same pin with
	 * its own read-out (benchSweepLed), so the two must not both write it or
	 * the flash count would be meaningless. */
	led_ticks++;
	if (led_ticks >= (LOOP_FREQUENCY_HZ)) {
		led_ticks = 0;
		STATUS_LED_PIN = !STATUS_LED_PIN;
	}
#else
	(void)led_ticks;
#endif
}

#endif /* DIRECT_APP_BENCH_RUN */
