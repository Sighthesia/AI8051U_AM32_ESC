/*
 * direct_app.c
 *
 * Safety gate and safe idle loop for the AI8051U Direct App build.
 * See firmware/DirectApp/README.md.
 */
#include "direct_app.h"
#include "adc.h"
#include "commutate.h"
#include "functions.h"
#include "kiss_telemetry.h"
#include "main.h"
#include "peripherals.h"
#if DIRECT_APP_RELEASE_DEFAULTS
#include "eeprom.h"
#include "targets.h"
#include "version.h"      /* EEPROM_VERSION */
#endif

/* The six DRV8320H gate driver inputs: P0.0..P0.5 (PWMA channels 1..3). */
#define DIRECT_APP_GATE_PINS (GPIO_ModePin_0 | GPIO_ModePin_1 | GPIO_ModePin_2 | \
                              GPIO_ModePin_3 | GPIO_ModePin_4 | GPIO_ModePin_5)

uint8_t direct_app_blockers = (uint8_t)DIRECT_APP_BLOCKERS_OPEN;
uint8_t direct_app_nfault_asserted = 0;

static void directAppGatePinsLow(void)
{
	/* Clear the output latch before switching to push pull so that the pins
	 * never spend a cycle in the reset/default high-ish state. */
	gpio_clear(P0, P00);
	gpio_clear(P0, P01);
	gpio_clear(P0, P02);
	gpio_clear(P0, P03);
	gpio_clear(P0, P04);
	gpio_clear(P0, P05);
	gpio_mode_set(P0, DIRECT_APP_GATE_PINS, GPIO_Mode_Out_PP);
	gpio_mode_set(P0, DIRECT_APP_GATE_PINS, GPIO_Mode_Out_FAST);
	gpio_clear(P0, P00);
	gpio_clear(P0, P01);
	gpio_clear(P0, P02);
	gpio_clear(P0, P03);
	gpio_clear(P0, P04);
	gpio_clear(P0, P05);
}

uint8_t directAppFaultPinAsserted(void)
{
	/* nFAULT is open drain, pulled up by R16 10k to 5V on the board, active
	 * low.  High impedance input, the board provides the pull up. */
	gpio_mode_set(DRV_NFAULT_PORT, DRV_NFAULT_MODE_PIN, GPIO_Mode_IN_FLOATING);
	if (DRV_NFAULT_PIN == 0) {
		return 1;
	}
	return 0;
}

void directAppDisableDriver(void)
{
	gpio_clear(DRV_ENABLE_PORT, DRV_ENABLE_PIN);
	gpio_mode_set(DRV_ENABLE_PORT, DRV_ENABLE_MODE_PIN, GPIO_Mode_Out_PP);
	gpio_mode_set(DRV_ENABLE_PORT, DRV_ENABLE_MODE_PIN, GPIO_Mode_Out_FAST);
	gpio_clear(DRV_ENABLE_PORT, DRV_ENABLE_PIN);
}

#if DIRECT_APP_RELEASE_DEFAULTS
/*
 * Production settings for a release image.
 *
 * A blank part must come up as a motor controller, not as safe idle, and the
 * settings have to be the flight ones: protections on, no bench cap, and the
 * ESC bus as the input.  Nothing here is a bench helper - the bench image's
 * own defaults (stall off, current limit off, low voltage off) must never be
 * inherited by a release build.
 *
 * Values chosen for this airframe; change them here or through the parameter
 * channel once it exists:
 *   motor_poles 14        12N14P
 *   motor_kv    43        (1750 - 20) / 40, and the bench motor measures 1750
 *   startup_power 60      AM32 reference value
 *   stall_protection 5    AM32 default: 30 >> 5 zero crosses
 *   low voltage  3.30 V/cell, per-cell mode
 *   limits      120 C, 7 A (the bench supply is limited to 8 A)
 *   comp_pwm 1            complementary PWM, AM32's flight default
 */
static void directAppWriteReleaseSettings(void)
{
	register uint16_t i;
	uint8_t *p = eepromBuffer.buffer;

	for (i = 0; i < sizeof(eepromBuffer.buffer); i++) {
		p[i] = 0x00;
	}
	eepromBuffer.eeppack.eeprom_version = EEPROM_VERSION;
	eepromBuffer.eeppack.version.major = VERSION_MAJOR;
	eepromBuffer.eeppack.version.minor = VERSION_MINOR;
	eepromBuffer.eeppack.name.firmware_name[0] = 'A';
	eepromBuffer.eeppack.name.firmware_name[1] = 'R';
	eepromBuffer.eeppack.name.firmware_name[2] = 'D';
	eepromBuffer.eeppack.name.firmware_name[3] = 'U';
	eepromBuffer.eeppack.dir_reversed = 0;
	/* bi_direction = 0: setInput() copies newinput through, which is what the
	 * ESC bus throttle has to become. */
	eepromBuffer.eeppack.bi_direction = 0;
	eepromBuffer.eeppack.use_sine_start = 0;
	eepromBuffer.eeppack.comp_pwm = 1;
	eepromBuffer.eeppack.variable_pwm = 0;
	eepromBuffer.eeppack.stuck_rotor_protection = 0;
	eepromBuffer.eeppack.advance_level = 2;
	eepromBuffer.eeppack.auto_advance = 0;
	eepromBuffer.eeppack.pwm_frequency = RELEASE_PWM_FREQUENCY;
	eepromBuffer.eeppack.startup_power = 60;
	eepromBuffer.eeppack.motor_kv = 43;
	eepromBuffer.eeppack.motor_poles = 14;
	eepromBuffer.eeppack.brake_on_stop = 0;
	eepromBuffer.eeppack.stall_protection = 5;
	eepromBuffer.eeppack.beep_volume = 0;
	eepromBuffer.eeppack.telemetry_on_interval = 0;
	eepromBuffer.eeppack.servo.low_threshold = 0;
	eepromBuffer.eeppack.servo.high_threshold = 0;
	eepromBuffer.eeppack.servo.neutral = 0;
	eepromBuffer.eeppack.servo.dead_band = 0;
	eepromBuffer.eeppack.low_voltage_cut_off = 1;      /* per cell */
	eepromBuffer.eeppack.low_cell_volt_cutoff = 330;   /* 3.30 V per cell */
	eepromBuffer.eeppack.rc_car_reverse = 0;
	eepromBuffer.eeppack.use_hall_sensors = 0;
	eepromBuffer.eeppack.sine_mode_changeover_thottle_level = 2;
	eepromBuffer.eeppack.drag_brake_strength = 0;
	eepromBuffer.eeppack.driving_brake_strength = 0;
	eepromBuffer.eeppack.limits.temperature = 120;
	eepromBuffer.eeppack.limits.current = 7;
	eepromBuffer.eeppack.sine_mode_power = 5;
	eepromBuffer.eeppack.input_type = SERIAL_IN;

	for (i = 0; i < sizeof(eepromBuffer.eeppack.tune); i++) {
		eepromBuffer.eeppack.tune[i] = 0xFF;
	}
	saveEEpromSettings();
}

void directAppReleaseSettingsIfBlank(void)
{
	uint8_t replace = 1;
	uint16_t i;

	read_flash_bin(eepromBuffer.buffer, eeprom_address, sizeof(eepromBuffer.buffer));

	/* A block written by the bench image is not a release configuration: it has
	 * the stall protection, the current limit and the low-voltage cutoff turned
	 * off.  Recognise it by the name it stamps and overwrite it, otherwise this
	 * image would inherit exactly the settings a release must not have. */
	if (eepromBuffer.eeppack.name.firmware_name[0] == 'A' &&
	    eepromBuffer.eeppack.name.firmware_name[1] == 'R' &&
	    eepromBuffer.eeppack.name.firmware_name[2] == 'D' &&
	    eepromBuffer.eeppack.name.firmware_name[3] == 'U') {
		replace = 0;      /* already ours */
	}
	for (i = 0; i < sizeof(eepromBuffer.buffer) && !replace; i++) {
		if (eepromBuffer.buffer[i] != 0xFF) {
			break;
		}
	}

	if (replace) {
		directAppWriteReleaseSettings();
		read_flash_bin(eepromBuffer.buffer, eeprom_address, sizeof(eepromBuffer.buffer));
	}
}
#endif

void directAppInit(void)
{
	/* Runs first, before any peripheral is configured.  Only GPIOs are
	 * touched so this cannot disturb a later peripheral initialisation. */
	directAppDisableDriver();
	directAppGatePinsLow();

	directAppFaultPinAsserted(); /* configures nFAULT as an input */

	/* Status LED, P4.1 = CMPO_2 in the reference design.  The comparator stays
	 * disabled (blocker B1), so the pin is a plain output. */
	gpio_mode_set(STATUS_LED_PORT, STATUS_LED_MODE_PIN, GPIO_Mode_Out_PP);
	gpio_mode_set(STATUS_LED_PORT, STATUS_LED_MODE_PIN, GPIO_Mode_Out_FAST);
	gpio_clear(STATUS_LED_PORT, STATUS_LED_PIN);

	/* Board notes, so that the pin modes are intentional and not accidental:
	 *  - P3.7 (pin 14) is unused in the netlist; keep it high impedance.
	 *  - P1.6/P1.7 are the CN3 control bus shared with the other MCU, keep them
	 *    as high impedance inputs, no drive, no analog mode.
	 */
	gpio_mode_set(P3, GPIO_ModePin_7, GPIO_Mode_IN_FLOATING);
	gpio_mode_set(P1, GPIO_ModePin_6 | GPIO_ModePin_7, GPIO_Mode_IN_FLOATING);
}

void directAppReassertSafePins(void)
{
	/* Called after GPIO_Init(): that helper only changes speed/drive bits and
	 * leaves the mode bits, so re-assert the modes that matter for safety. */
	directAppGatePinsLow();
	directAppDisableDriver();
	gpio_mode_set(P3, GPIO_ModePin_7, GPIO_Mode_IN_FLOATING);
	gpio_mode_set(P1, GPIO_ModePin_6 | GPIO_ModePin_7, GPIO_Mode_IN_FLOATING);
}

void directAppSafeOutputs(void)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;

	/* 1. Take the PWM away from the six gate drive pins and hold them low. */
	PWMA_ENO = 0x00;        /* pins are GPIO again */
	PWMA->CCER1 = 0x00;     /* all channels disabled */
	PWMA->CCER2 = 0x00;
	PWMA->CR1 &= ~0x01;     /* stop the counter */
	PWMA->BKR = 0x00;       /* MOE = 0: outputs forced to the idle level */
	PWMA->OISR = 0x00;      /* ... and the idle level is low on both sides */
	directAppGatePinsLow();

	/* 2. No sensorless BEMF control in the safe state.  B1 was closed on
	 *    hardware (the comparator does see the virtual neutral), but the
	 *    comparator is only switched on by
	 *    directAppEnableComparatorZeroCross(), which runs after the runtime
	 *    blocker gate.  Here it stays off, and the P4.1 port interrupt
	 *    (vector 41) can never be used by this build at all, so it is masked
	 *    forever and the comparator interrupt is masked at the comparator
	 *    itself (PIE/NIE) with its pending flag cleared. */
	CMPEN = 0;
	CMPOE = 0;
	PIE = 0;
	NIE = 0;
	CMPIF = 0;
	P4INTE &= ~0x02;

	/* 3. Every interrupt that can start commutation. */
	ET0 = 0;                /* commutation timer (TMR0) */
	IE2 &= ~0x40;           /* 20 kHz AM32 loop (TMR4): also blocks "armed" */

	/* 4. No DMA paths at all for Direct App: the 16-bit DMA target address is
	 *    unverified against the XDATA buffer addresses (ADC/UART).  Disable
	 *    every DMA channel this firmware could otherwise start. */
	DMA_ADC_CR = 0x00;
	DMA_UR1R_CR = 0x00;
	DMA_UR1T_CR = 0x00;

	/* 5. Gate driver off. */
	directAppDisableDriver();

	/* 6. Report the driver state. */
	direct_app_nfault_asserted = directAppFaultPinAsserted();
}

uint8_t directAppMotorEnablePermitted(void)
{
#if DIRECT_APP_B1_PROBE
	/* A B1 probe build hands P4.1 to the comparator and must never drive the
	 * bridge, so motor operation is refused unconditionally. */
	return 0;
#endif
	/* Unresolved safety blockers first: they are the reason this build has no
	 * motor output. */
	if (DIRECT_APP_BLOCKERS_OPEN != 0) {
		return 0;
	}
	if (!DIRECT_APP_MOTOR_ENABLE_ACK) {
		return 0;
	}
	/* nFAULT 不在这里判断。DRV8320H 的 nFAULT 是硬件关断：芯片自己把栅极
	 * 拉到安全状态，比软件快几个数量级，软件再拒绝一次只会掩盖硬件是否真的
	 * 生效。固件只负责**监控**这个引脚（direct_app_nfault_asserted）并在
	 * 条件恢复后重新使能，见 directAppEnableDriver()。 */
	return 1;
}

void directAppEnableDriver(void)
{
	if (!directAppMotorEnablePermitted()) {
		directAppSafeOutputs();
		return;
	}

	directAppGatePinsLow();
	gpio_mode_set(DRV_ENABLE_PORT, DRV_ENABLE_MODE_PIN, GPIO_Mode_Out_PP);
	gpio_mode_set(DRV_ENABLE_PORT, DRV_ENABLE_MODE_PIN, GPIO_Mode_Out_FAST);
	gpio_set(DRV_ENABLE_PORT, DRV_ENABLE_PIN);

	/* DRV8320H needs about 1ms of wake up time before it accepts gate input. */
	delayMillis(2);

	/* 只记录状态，不据此退回安全状态。若 nFAULT 有效，硬件已经把栅极关断，
	 * 软件再调 directAppSafeOutputs() 是重复动作，还会让「nFAULT 到底有没有
	 * 真正关断」这件事无法从外部观察。 */
	direct_app_nfault_asserted = directAppFaultPinAsserted();
}

#if defined(AI8051U_DIRECT_APP) && DIRECT_APP_B1_COMPARATOR_CLOSED
void directAppEnableComparatorZeroCross(void)
{
	/* Sensorless zero cross source for a build where B1 is closed.
	 *
	 * CMP- is P4.4 (shares pin 30 with P4.5, where the board's virtual
	 * neutral network goes) and CMP+ is selected per commutation step by
	 * phaseouts.c.  CMPOE stays 0, so the comparator output never drives
	 * P4.1: LED1 keeps working as the status LED and the P4.1 port
	 * interrupt (vector 41) is never enabled.  Zero crosses arrive on the
	 * comparator's own interrupt (vector 21); the edge is armed later by
	 * PeriodElapsedCallback() -> enableCompInterrupts(), not here.
	 *
	 * CMPCR2 = 41 matches the reference port: analog filter on (DISFLT=0)
	 * plus LCDTY=41 digital filter ticks.  The delay this adds relative to
	 * the real zero cross interacts with AM32's filter_level and is NOT
	 * calibrated yet; it is a bench item (README section 4.1.2). */
	P4INTE &= ~0x02;      /* vector 41 (P4.1 port) stays masked forever */
	CMPCR1 = 0x00;        /* full reset: CMPEN=0, CMPIF=0, PIE=NIE=0, CMPOE=0 */
	CMPCR2 = 41;          /* LCDTY=41, DISFLT=0, INVCMPO=0 */
	CMPO_S = 1;           /* CMPOE=0, so this does not touch P4.1 */
	CMPEXCFG = 0x00;      /* CMP+ = P4.6 until commutate() picks a phase */
	CMPIF = 0;            /* clear before enabling */
	/* Zero cross = priority 2: above the 20 kHz loop (Timer4 is fixed at the
	 * lowest priority) and below the commutation timer TMR0 (3).  The
	 * reference port got this from PINIPH/PINIPL = 0x10, but those are the
	 * P4 port interrupt priority bits and the zero cross now uses the
	 * comparator's own vector 21, so it needs PCMP/PCMPH. */
	PCMPH = 1; PCMP = 0;
	CMPEN = 1;            /* comparator on, interrupts still masked */
}
#endif

void directAppSafeIdleLoop(void)
{
	IWDG_Init();
	RELOAD_WATCHDOG_COUNTER();

	for (;;) {
		uint16_t held_ms = 0;

		/* Re-assert on every pass: cheap, and it means a stray write by any
		 * other code path cannot leave the bridge energised. */
		directAppSafeOutputs();

		/* Direct App safe idle: no ADC sampling and no DMA telemetry.  The
		 * ADC/UART DMA target addresses are unverified, so this loop only
		 * keeps the bridge disabled, feeds the watchdog and blinks the status
		 * LED.  No sampling or telemetry DMA is started.
		 *
		 * The heartbeat waits on the TMR3 microsecond base (configured for
		 * CPU_FREQUENCY_MHZ) instead of counting loop passes, so the blink
		 * rate no longer depends on the compiled loop cost.  The watchdog is
		 * fed inside the wait, and the safe state is re-asserted there too, so
		 * a long wait cannot lose either. */
		while (held_ms < DIRECT_APP_LED_BLINK_MS) {
			RELOAD_WATCHDOG_COUNTER();
			directAppSafeOutputs();
			delayMicros(DIRECT_APP_WDT_FEED_MS * 1000UL);
			held_ms += DIRECT_APP_WDT_FEED_MS;
		}

		/* Slow blink on P4.1 (LED1): the MCU is alive and the bridge is
		 * disabled.  The blink period is a coarse clock (B2) indicator: the
		 * wait is derived from CPU_FREQUENCY_MHZ, so a measured period that
		 * differs from 2 x DIRECT_APP_LED_BLINK_MS by more than the crystal /
		 * calibration tolerance means the real clock differs. */
		STATUS_LED_PIN = !STATUS_LED_PIN;
	}
}

#if DIRECT_APP_B1_PROBE
/* Watchdog safe millisecond delay for the probe.  The IWDG timeout is about
 * 315 ms at 40 MHz (12 x 32768 x 2^(PS+1) / SYSclk with WDT_PS = 4), so any
 * single wait longer than 100 ms is split and the watchdog is fed between the
 * slices.  A plain delayMillis(400) reset the MCU in the middle of every
 * segment: the first scan build only ever showed the one pulse announcement
 * and never reached the mirror window, so the injection had no visible
 * effect. */
static void probeDelayMs(uint16_t ms)
{
	while (ms > 100) {
		RELOAD_WATCHDOG_COUNTER();
		delayMillis(100);
		ms -= 100;
	}
	RELOAD_WATCHDOG_COUNTER();
	if (ms != 0) {
		delayMillis(ms);
	}
}

void directAppB1ProbeLoop(void)
{
	uint8_t phase;
	uint16_t chunk;
	uint16_t phase_edges;
	uint16_t best_edges;
	uint8_t first;
	uint8_t changed;

	/* Bridge off first.  directAppSafeOutputs() also clears CMPEN/CMPOE, so
	 * the comparator is enabled after it, never before. */
	directAppSafeOutputs();

	/* Analog inputs, high impedance, digital input disabled: the phase
	 * dividers and the virtual neutral network are driven by the board.
	 * P4.4 must be included: it is the comparator negative input and shares
	 * its pad with P4.5 on this package. */
	gpio_mode_set(P4, GPIO_ModePin_4 | GPIO_ModePin_5 | GPIO_ModePin_6, GPIO_Mode_AIN);
	gpio_mode_set(P5, GPIO_ModePin_0 | GPIO_ModePin_1, GPIO_Mode_AIN);

	/* CMP+ = P4.6 / P5.0 / P5.1 selected by CMPPS, CMP- = P4.4 (the pad the
	 * board's virtual neutral network uses).  CMPOE stays 0 so P4.1 keeps
	 * driving LED1 from firmware.  No comparator interrupt: CMPRES is polled.
	 *
	 * Hand spin test: instead of injecting a DC level into a pad and reading
	 * a static comparator level, spin the motor by hand and look for zero
	 * cross events.  A spinning rotor puts a back EMF on every phase, so the
	 * selected CMP+ crosses CMP- twice per electrical period.  Nothing has to
	 * be identified on the board and a common mode injection cannot cancel
	 * the signal: if the analog path is connected, CMPRES toggles.
	 * DISFLT = 1 removes the digital filter delay so the crossings are not
	 * smoothed away. */
	P_SW2 |= 0x80; /* CMPEXCFG lives in the XFR space */
	CMPCR2 = 0x40; /* DISFLT = 1, LCDTY = 0, INVCMPO = 0 */
	CMPCR1 = 0x80; /* CMPEN = 1 only: CMPOE = 0, PIE = NIE = 0 */

	IWDG_Init();
	RELOAD_WATCHDOG_COUNTER();

	/* Three quick blinks at power up: the probe is running. */
	for (chunk = 0; chunk < 3; chunk++) {
		STATUS_LED_PIN = 1;
		probeDelayMs(80);
		STATUS_LED_PIN = 0;
		probeDelayMs(80);
	}

	for (;;) {
		best_edges = 0;

		/* ~0.5 s of observation, split evenly over the three CMP+ inputs
		 * so a wrong pin mapping cannot hide the signal.  Each 10 ms slot
		 * counts at most one crossing, which keeps the poll loop fast
		 * enough to catch a hand spun back EMF (a few tens of Hz). */
		for (phase = 0; phase < 3; phase++) {
			CMPEXCFG = (uint8_t)phase;
			probeDelayMs(2); /* let the comparator mux settle */
			phase_edges = 0;
			for (chunk = 0; chunk < 16; chunk++) {
				T3R = 0;
				TMR3_RELOAD(10000);
				T3IF = 0;
				T3R = 1;
				first = CMPRES;
				changed = 0;
				while (!T3IF) {
					if (CMPRES != first) {
						changed = 1;
					}
					RELOAD_WATCHDOG_COUNTER();
				}
				phase_edges += changed;
			}
			if (phase_edges > best_edges) {
				best_edges = phase_edges;
			}
		}

		/* Solid LED = at least one CMP+ input is toggling: a real back EMF
		 * crosses in roughly 40% of the 10 ms slots at hand spun speed, so
		 * 4 out of 16 is a clear signal and not noise.  No edges = one short
		 * bright tick about once per second, so a dead probe still looks
		 * alive.  The rotor state is the discriminator: a floating input
		 * that only picks up noise reads "solid" while the motor is still, a
		 * real back EMF reads "solid" only while the rotor turns. */
		if (best_edges >= 4) {
			STATUS_LED_PIN = 1;
		} else {
			STATUS_LED_PIN = 0;
			probeDelayMs(60);
			STATUS_LED_PIN = 1;
			probeDelayMs(40);
			STATUS_LED_PIN = 0;
			probeDelayMs(400);
		}
	}
}
#endif
