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

	/* 2. No sensorless BEMF control: comparator and its interrupt stay off
	 *    because CMP- cannot reach the neutral network (B1) until it is
	 *    closed.  The P4.1 port interrupt (vector 41) can never be used by
	 *    this build, so the comparator interrupt is masked at the comparator
	 *    itself (PIE/NIE) and its pending flag is cleared. */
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
	if (directAppFaultPinAsserted()) {
		return 0;
	}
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

	if (directAppFaultPinAsserted()) {
		/* Fault while waking up: go back to the safe state, do not run. */
		direct_app_nfault_asserted = 1;
		directAppSafeOutputs();
	}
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
	uint16_t chunk; /* 16 bit: the mirror window counter goes past 255 and a
	                 * uint8_t would wrap at 256, making `chunk < 300` always
	                 * true and hanging the probe in the first window. */

	/* Bridge off first.  directAppSafeOutputs() also clears CMPEN/CMPOE, so
	 * the comparator is enabled after it, never before. */
	directAppSafeOutputs();

	/* Analog inputs, high impedance, digital input disabled: the phase
	 * dividers and the virtual neutral network are driven by the board.
	 * P4.4 must be included: it is the comparator negative input and shares
	 * its pad with P4.5 on this package.  CMP_Init() already set it, but the
	 * probe repeats it so the probe cannot inherit a quasi-bidirectional
	 * (internal weak pull up) P4.4 from any earlier code path -- that would
	 * pull the neutral network up and make the probe report a false "B1
	 * failed". */
	gpio_mode_set(P4, GPIO_ModePin_4 | GPIO_ModePin_5 | GPIO_ModePin_6, GPIO_Mode_AIN);
	gpio_mode_set(P5, GPIO_ModePin_0 | GPIO_ModePin_1, GPIO_Mode_AIN);
	/* P4.1 stays a firmware driven output: CMPOE is left clear and CMPRES is
	 * mirrored, so the LED keeps working and no port driver contends with the
	 * comparator output driver.  CMPOE must stay 0 here: with CMPOE = 1 the
	 * comparator drives the pad and the firmware's LED writes below would be
	 * overridden, which would also hide the liveness tick. */

	/* CMP+ = P4.6/P5.0/P5.1 by CMPPS, CMP- = P4.4 (same pin as P4.5 on this
	 * package, which is where the board's virtual neutral goes: that is the
	 * question this probe answers).  No hysteresis, forward output, 0.1us
	 * analog filter, LCDTY=16 digital filter.  No comparator interrupt: the
	 * probe polls CMPRES, so no vector above C251's 0..31 range is needed.
	 *
	 * The probe cycles CMPPS 0 -> 1 -> 2 instead of using one fixed phase.
	 * The first bench run showed that injecting 5 V into the pad believed to
	 * be phase A *lowered* CMPRES.  A single-phase injection can only lower
	 * CMPRES by raising the neutral above the selected CMP+ input, so either
	 * the injected pad was not the selected phase or the CMP+ pin mapping is
	 * not what the pin table suggests.  Cycling the mux and announcing the
	 * index with 1/2/3 LED pulses settles the mapping in one run, without a
	 * multimeter and without rebuilding per phase. */
	P_SW2 |= 0x80; /* CMPEXCFG lives in the XFR space */
	CMPCR2 = 0x10;
	CMPCR1 = 0x80; /* CMPEN = 1 only: CMPOE = 0, PIE = NIE = 0 */

	IWDG_Init();
	RELOAD_WATCHDOG_COUNTER();

	for (;;) {
		for (phase = 0; phase < 3; phase++) {
			/* One, two or three slow forced pulses announce CMPPS 0
			 * (P4.6), 1 (P5.0) or 2 (P5.1). */
			CMPEXCFG = (uint8_t)phase;
			for (chunk = 0; chunk <= phase; chunk++) {
				STATUS_LED_PIN = 1;
				probeDelayMs(250);
				STATUS_LED_PIN = 0;
				probeDelayMs(250);
			}

			/* One full second of darkness separates the announcement from the
			 * mirror window.  Without it a lit mirror window visually merges
			 * with the last announcement pulse and it is impossible to tell
			 * which segment was actually high. */
			probeDelayMs(1000);

			/* ~3 s of continuous mirroring: LED on <=> CMPRES = 1 <=>
			 * the selected CMP+ divider above CMP- (virtual neutral). */
			for (chunk = 0; chunk < 300; chunk++) {
				/* TMR3 gives the 10 ms window (and keeps feeding the
				 * watchdog inside it, the WDT budget is ~315 ms). */
				T3R = 0;
				TMR3_RELOAD(10000);
				T3IF = 0;
				T3R = 1;
				while (!T3IF) {
					STATUS_LED_PIN = CMPRES;
					RELOAD_WATCHDOG_COUNTER();
				}
			}
		}
	}
}
#endif
