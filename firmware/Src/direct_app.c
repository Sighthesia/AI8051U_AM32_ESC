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
#include "escbus.h"
#include "input.h"
#include "targets.h"
#include "version.h"
#include <stddef.h>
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
/* Two 512 B EEPROM-area-relative sectors (factory program_eeprom_split=64512
 * provides 1 KB of dedicated EEPROM at offsets 0x0000 and 0x0200).  All reads,
 * erases and writes go through IAP_CMD so they always address the same two
 * sectors.  A write interrupted by power loss falls back to the previous copy. */
#define RELEASE_SLOT_A 0x0000UL
#define RELEASE_SLOT_B 0x0200UL
#define RELEASE_SLOT_NONE 0xFFFFFFFFUL
#define RELEASE_GENERATION 188u
#define RELEASE_CRC 190u
/* Bumped from 0xA1 to 0xA2 when runtime voltage/current calibration offsets
 * (181-183) and default-off uncalibrated current limit (44=0) were added, so
 * old flash blocks re-provision cleanly instead of reading divider/gain = 0. */
#define RELEASE_LAYOUT_SIGNATURE 0xA2u

uint8_t release_mv_per_amp = MILLIVOLT_PER_AMP;
uint8_t release_current_offset_mv = CURRENT_OFFSET;

static EEprom_t xdata releasePending;
static uint32_t releaseSavedAddress;
static uint16_t releaseGeneration;
static uint8_t releaseDirty;
static uint8_t releaseSettingsValid;

static uint16_t releaseReadWord(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void releaseWriteWord(uint8_t *p, uint16_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
}

static uint8_t releaseRecordValid(const EEprom_t *record)
{
	return record->eeppack.reserved_0 == RELEASE_LAYOUT_SIGNATURE &&
	       record->eeppack.eeprom_version == EEPROM_VERSION &&
	       record->eeppack.input_type == SERIAL_IN &&
	       releaseReadWord(&record->buffer[RELEASE_CRC]) == escbus_crc16(record->buffer, RELEASE_CRC);
}

static void releaseDefaults(EEprom_t *settings)
{
	uint16_t i;

	for (i = 0; i < sizeof(settings->buffer); i++) {
		settings->buffer[i] = 0u;
	}
	settings->eeppack.reserved_0 = RELEASE_LAYOUT_SIGNATURE;
	settings->eeppack.eeprom_version = EEPROM_VERSION;
	settings->eeppack.version.major = VERSION_MAJOR;
	settings->eeppack.version.minor = VERSION_MINOR;
	settings->eeppack.comp_pwm = 1u;
	settings->eeppack.stuck_rotor_protection = 1u;
	settings->eeppack.advance_level = 2u;
	settings->eeppack.pwm_frequency = 24u;
	settings->eeppack.startup_power = 60u;
	settings->eeppack.motor_kv = 43u;
	settings->eeppack.motor_poles = 14u;
	settings->eeppack.beep_volume = 5u;
	settings->eeppack.low_voltage_cut_off = 1u;
	settings->eeppack.low_cell_volt_cutoff = 80u; /* 250 + 80 cV per cell */
	settings->eeppack.sine_mode_changeover_thottle_level = 5u;
	settings->eeppack.drag_brake_strength = 10u;
	settings->eeppack.driving_brake_strength = 10u;
	settings->eeppack.limits.temperature = 255u; /* No temperature ADC on this port. */
	/* Software current limit starts disabled (0) until mv_per_amp and
	 * current_offset are bench-calibrated over the bus; no reflash required. */
	settings->eeppack.limits.current = 0u;
	settings->eeppack.sine_mode_power = 5u;
	settings->eeppack.input_type = SERIAL_IN;
	settings->buffer[RELEASE_VOLTAGE_DIVIDER_OFFSET] = (uint8_t)TARGET_VOLTAGE_DIVIDER;
	settings->buffer[RELEASE_MV_PER_AMP_OFFSET] = (uint8_t)MILLIVOLT_PER_AMP;
	settings->buffer[RELEASE_CURRENT_OFFSET_OFFSET] = (uint8_t)CURRENT_OFFSET;
	settings->buffer[RELEASE_CELLS_OFFSET] = 6u;
	settings->buffer[RELEASE_STARTUP_DUTY_OFFSET] = 25u;
	settings->buffer[RELEASE_ADDRESS_OFFSET] = ESC_BUS_NODE_ADDRESS;
	for (i = 0; i < sizeof(settings->eeppack.tune); i++) {
		settings->eeppack.tune[i] = 0xFFu;
	}
}

void directAppLoadReleaseSettings(void)
{
	uint16_t candidate;
	uint16_t difference;
	uint8_t step;

	releaseSavedAddress = RELEASE_SLOT_NONE;
	releaseGeneration = 0;
	releaseSettingsValid = 0u;
	release_iap_read(eepromBuffer.buffer, RELEASE_SLOT_A, sizeof(eepromBuffer.buffer));
	if (releaseRecordValid(&eepromBuffer)) {
		releaseSettingsValid = 1u;
		releaseSavedAddress = RELEASE_SLOT_A;
		releaseGeneration = releaseReadWord(&eepromBuffer.buffer[RELEASE_GENERATION]);
	}
	release_iap_read(releasePending.buffer, RELEASE_SLOT_B, sizeof(releasePending.buffer));
	if (releaseRecordValid(&releasePending)) {
		candidate = releaseReadWord(&releasePending.buffer[RELEASE_GENERATION]);
		difference = (uint16_t)(candidate - releaseGeneration);
		if (releaseSavedAddress == RELEASE_SLOT_NONE || (difference != 0u && difference < 0x8000u)) {
			releaseSettingsValid = 1u;
			releaseSavedAddress = RELEASE_SLOT_B;
			releaseGeneration = candidate;
			eepromBuffer = releasePending;
		}
	}
	if (releaseSavedAddress == RELEASE_SLOT_NONE) {
		releaseDefaults(&eepromBuffer);
		releasePending = eepromBuffer;
		releaseWriteWord(&releasePending.buffer[RELEASE_GENERATION], 1u);
		releaseWriteWord(&releasePending.buffer[RELEASE_CRC], escbus_crc16(releasePending.buffer, RELEASE_CRC));
		if (release_iap_save(releasePending.buffer, sizeof(releasePending.buffer), RELEASE_SLOT_A, &step)) {
			releaseSavedAddress = RELEASE_SLOT_A;
			releaseGeneration = 1u;
			releaseSettingsValid = 1u;
			eepromBuffer = releasePending;
		}
	}
	eepromBuffer.eeppack.version.major = VERSION_MAJOR;
	eepromBuffer.eeppack.version.minor = VERSION_MINOR;
	releasePending = eepromBuffer;
	applyEEpromSettings();
	startup_max_duty_cycle = (int32_t)eepromBuffer.buffer[RELEASE_STARTUP_DUTY_OFFSET] * 20;
	VOLTAGE_DIVIDER = eepromBuffer.buffer[RELEASE_VOLTAGE_DIVIDER_OFFSET] >= 20u
	                      ? eepromBuffer.buffer[RELEASE_VOLTAGE_DIVIDER_OFFSET]
	                      : (uint16_t)TARGET_VOLTAGE_DIVIDER;
	release_mv_per_amp = eepromBuffer.buffer[RELEASE_MV_PER_AMP_OFFSET] >= 10u
	                         ? eepromBuffer.buffer[RELEASE_MV_PER_AMP_OFFSET]
	                         : (uint8_t)MILLIVOLT_PER_AMP;
	release_current_offset_mv = eepromBuffer.buffer[RELEASE_CURRENT_OFFSET_OFFSET];
}

void directAppReleasePwm(void)
{
	register PWM_TypeDef *PWMA = PWMA_ADDRESS;

	if (!directAppMotorEnablePermitted() || !releaseSettingsValid ||
	    eepromBuffer.buffer[RELEASE_CELLS_OFFSET] == 0u ||
	    eepromBuffer.buffer[RELEASE_ADDRESS_OFFSET] < ESCBUS_ADDR_FIRST_NODE ||
	    eepromBuffer.buffer[RELEASE_ADDRESS_OFFSET] > ESCBUS_ADDR_LAST_NODE) {
		return;
	}
	PWMA->CCER1 = 0x00;
	PWMA->CCER2 = 0x00;
	SET_DUTY_CYCLE_ALL(0);
	SET_AUTO_RELOAD_PWM(PWM_MAX_ARR);
	SET_PRESCALER_PWM(0);
	PWMA->EGR = 0x01;
	PWMA->CR1 = 0x81;
	PWMA->BKR = 0x88;
	PWMA_ENO = 0x3F;
	/* The six commutation routines write CCER dynamically. Start with every
	 * output disabled; the first startMotor()->commutate() picks a phase before
	 * any PWM is permitted to reach the bridge. */
}

static uint8_t releaseValidateParam(uint8_t offset, uint16_t value)
{
	uint8_t min = 0u;
	uint8_t max = 1u;

	switch (offset) {
	case offsetof(EEprom_t, eeppack.dir_reversed):
	case offsetof(EEprom_t, eeppack.use_sine_start):
	case offsetof(EEprom_t, eeppack.comp_pwm):
	case offsetof(EEprom_t, eeppack.variable_pwm):
	case offsetof(EEprom_t, eeppack.stuck_rotor_protection):
	case offsetof(EEprom_t, eeppack.brake_on_stop):
	case offsetof(EEprom_t, eeppack.stall_protection):
	case offsetof(EEprom_t, eeppack.low_voltage_cut_off):
	case offsetof(EEprom_t, eeppack.auto_advance):
		break;
	case offsetof(EEprom_t, eeppack.advance_level): max = 3u; break;
	case offsetof(EEprom_t, eeppack.pwm_frequency): min = 8u; max = 48u; break;
	case offsetof(EEprom_t, eeppack.startup_power): min = 50u; max = 150u; break;
	case offsetof(EEprom_t, eeppack.motor_kv): min = 7u; max = 255u; break;
	case offsetof(EEprom_t, eeppack.motor_poles):
		if (value & 1u) {
			return 4u;
		}
		min = 2u;
		max = 32u;
		break;
	case offsetof(EEprom_t, eeppack.beep_volume): max = 11u; break;
	case offsetof(EEprom_t, eeppack.low_cell_volt_cutoff): max = 100u; break;
	case offsetof(EEprom_t, eeppack.sine_mode_changeover_thottle_level): min = 5u; max = 25u; break;
	case offsetof(EEprom_t, eeppack.drag_brake_strength): min = 1u; max = 10u; break;
	case offsetof(EEprom_t, eeppack.driving_brake_strength): min = 1u; max = 10u; break;
	case offsetof(EEprom_t, eeppack.limits.current): min = 0u; max = 99u; break;
	case offsetof(EEprom_t, eeppack.sine_mode_power): min = 1u; max = 10u; break;
	case RELEASE_VOLTAGE_DIVIDER_OFFSET: min = 20u; max = 250u; break;
	case RELEASE_MV_PER_AMP_OFFSET: min = 10u; max = 250u; break;
	case RELEASE_CURRENT_OFFSET_OFFSET: min = 0u; max = 250u; break;
	case RELEASE_CELLS_OFFSET: min = 1u; max = 9u; break;
	case RELEASE_STARTUP_DUTY_OFFSET: min = 10u; max = 60u; break;
	case RELEASE_ADDRESS_OFFSET:
		min = ESCBUS_ADDR_FIRST_NODE;
		max = ESCBUS_ADDR_LAST_NODE;
		break;
	default: return 2u;
	}
	return (value >= min && value <= max) ? 0u : 4u;
}

static uint8_t releaseSavePending(void)
{
	uint32_t address;

	if (releasePending.eeppack.use_sine_start && !releasePending.eeppack.comp_pwm) {
		return 4u;
	}
	if (!releaseDirty) {
		return 0u;
	}
	address = releaseSavedAddress == RELEASE_SLOT_A ? RELEASE_SLOT_B : RELEASE_SLOT_A;
	releaseWriteWord(&releasePending.buffer[RELEASE_GENERATION], (uint16_t)(releaseGeneration + 1u));
	releaseWriteWord(&releasePending.buffer[RELEASE_CRC], escbus_crc16(releasePending.buffer, RELEASE_CRC));
	{
		uint8_t step = 0u;
		if (!release_iap_save(releasePending.buffer, sizeof(releasePending.buffer),
		                      address, &step)) {
			/* 5 generic, 6 range, 7 erase, 8 byte write, 9 read-back mismatch. */
			return (uint8_t)(step + 5u);
		}
	}
	releaseSavedAddress = address;
	releaseGeneration++;
	releaseSettingsValid = 1u;
	releaseDirty = 0u;
	return 0u;
}

uint8_t directAppReleaseParam(uint8_t op, uint8_t offset, uint16_t *value)
{
	uint8_t status;
	uint16_t requested = *value;
	uint8_t saved_ea;

	*value = 0;
	if (offset >= sizeof(releasePending.buffer)) {
		return 1u;
	}
	*value = releasePending.buffer[offset];
	if (op == 0u) {
		return 0u;
	}
	if (op > 3u) {
		return 6u;
	}
	/* Foreground only. Reject even the zero-throttle arming interval. */
	if (armed || running || inputSet) {
		return 3u;
	}
	if (op == 2u) {
		/* A page erase takes 4-6 ms with the CPU stalled by the IAP controller.
		 * The bench image only ever saved settings before the 20 kHz timer was
		 * enabled, so a save with interrupts running was never exercised; the
		 * first one through the bus bridge failed the write. Mask interrupts for
		 * the duration: this runs disarmed only, and a lost UART byte is
		 * recoverable by retrying the request. */
		saved_ea = EA;
		EA = 0;
		status = releaseSavePending();
		if (saved_ea != 0u) {
			EA = 1;
		} else {
			EA = 0;
		}
	} else if (op == 3u) {
		if (releaseSavedAddress != RELEASE_SLOT_NONE) {
			release_iap_read(releasePending.buffer, releaseSavedAddress, sizeof(releasePending.buffer));
			if (!releaseRecordValid(&releasePending)) {
				releaseDefaults(&releasePending);
				releaseDirty = 0u;
				*value = releasePending.buffer[offset];
				return 5u;
			}
		} else {
			releaseDefaults(&releasePending);
		}
		releaseDirty = 0u;
		status = 0u;
	} else {
		status = releaseValidateParam(offset, requested);
		if (status == 0u && requested != *value) {
			releasePending.buffer[offset] = (uint8_t)requested;
			releaseDirty = 1u;
		}
	}
	*value = releasePending.buffer[offset];
	return status;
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
