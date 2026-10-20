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
 *  5. directAppBenchInit()            - publish the throttle and arm.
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

#ifndef DIRECT_APP_BENCH_ALLOW_OVER_10PCT
#define DIRECT_APP_BENCH_ALLOW_OVER_10PCT 0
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
 * board and the prop-less 12N14P motor already draws ~0.4 A at 10 %. */
#if DIRECT_APP_BENCH_THROTTLE < 47 || DIRECT_APP_BENCH_THROTTLE > 430
#error "DIRECT_APP_BENCH_THROTTLE must stay within 47..430 (0..20 % travel)"
#endif
#if BENCH_DUTY_CEILING > 400
#error "BENCH_DUTY_CEILING must stay <= 400 (20 %)"
#endif
#endif

/* Values written on a blank part.  A bench configuration, not a flight one. */
#define BENCH_EEPROM_VERSION      1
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
	    eepromBuffer.eeppack.firmware_name[0] != 'B' ||
	    eepromBuffer.eeppack.firmware_name[1] != 'E' ||
	    eepromBuffer.eeppack.firmware_name[2] != 'N' ||
	    eepromBuffer.eeppack.firmware_name[3] != 'C' ||
	    eepromBuffer.eeppack.firmware_name[4] != 'H' ||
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
		if (eepromBuffer.eeppack.firmware_name[0] != 'B' ||
		    eepromBuffer.eeppack.firmware_name[1] != 'E' ||
		    eepromBuffer.eeppack.firmware_name[2] != 'N' ||
		    eepromBuffer.eeppack.firmware_name[3] != 'C' ||
		    eepromBuffer.eeppack.firmware_name[4] != 'H') {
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
	eepromBuffer.eeppack.firmware_name[0] = 'B';
	eepromBuffer.eeppack.firmware_name[1] = 'E';
	eepromBuffer.eeppack.firmware_name[2] = 'N';
	eepromBuffer.eeppack.firmware_name[3] = 'C';
	eepromBuffer.eeppack.firmware_name[4] = 'H';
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

	saveEEpromSettings();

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

/* ------------------------------------------------------------------------- */
/* Arm + hold throttle                                                        */
/* ------------------------------------------------------------------------- */

void directAppBenchInit(void)
{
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

	/* bi_direction = 0 makes setInput() copy newinput into adjusted_input, so
	 * the fixed throttle below is what the state machine sees. */
	newinput = DIRECT_APP_BENCH_THROTTLE;
	adjusted_input = DIRECT_APP_BENCH_THROTTLE;
	input = DIRECT_APP_BENCH_THROTTLE;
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
}

void directAppBenchTick(void)
{
	static uint16_t led_ticks = 0;
	static uint8_t tick_divider = 0;

	if (!bench_ready) {
		return;
	}

	/* "Run until the power is removed": hold the throttle and the armed state
	 * against anything that tries to drop them (desync, a cleared input, the
	 * 0.5 s armed signal timeout that would otherwise reset the part). */
	if (newinput < DIRECT_APP_BENCH_THROTTLE) {
		newinput = DIRECT_APP_BENCH_THROTTLE;
	}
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

	if (adjusted_input < DIRECT_APP_BENCH_THROTTLE) {
		adjusted_input = DIRECT_APP_BENCH_THROTTLE;
	}
	if (input < DIRECT_APP_BENCH_THROTTLE) {
		input = DIRECT_APP_BENCH_THROTTLE;
	}

	/* Hard ceiling on the commanded duty as well as on the throttle.  With
	 * startup_power 60 the map() above lands on 227/2000 = 11.4 %, so clamp it
	 * to exactly 10 %: the bench request is "at most 10 %", and the smaller of
	 * the two limits should win. */
	if (bench_ready && duty_cycle_setpoint > BENCH_DUTY_CEILING) {
		duty_cycle_setpoint = BENCH_DUTY_CEILING;
	}

	/* 20 kHz / 20000 = 1 Hz heartbeat on the status LED while the bridge runs,
	 * so the board does not look dead. */
	led_ticks++;
	if (led_ticks >= (LOOP_FREQUENCY_HZ)) {
		led_ticks = 0;
		STATUS_LED_PIN = !STATUS_LED_PIN;
	}
}

#endif /* DIRECT_APP_BENCH_RUN */
