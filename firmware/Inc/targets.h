/*
 * target.h
 *
 *  Created on: 2024年12月1日
 *      Author: 17263
 */
#ifndef INC_TARGET_H_
#define INC_TARGET_H_

/*
 * Build target selection.
 *
 * Only one target exists for this MCU family: AI8051U_DIRECT_APP.
 * The former "AM32REF_8051U" target (defined in the reference port) was removed
 * because its board mapping was wrong for this PCB and its ADC DMA read out of
 * bounds.  Its values are kept below for reference only:
 *
 *   FILE_NAME "AM32REF_8051U"   FIRMWARE_NAME "AI8051-REF "
 *   HARDWARE_GROUP_P11  MILLIVOLT_PER_AMP 100  CURRENT_OFFSET 2
 *   TARGET_VOLTAGE_DIVIDER 110
 *   VOLTAGE_ADC_CHANNEL (1<<7) VOLTAGE_ADC_PIN 2   <- CH7/P1.7, scan index 2
 *   CURRENT_ADC_CHANNEL (1<<6) CURRENT_ADC_PIN 1   <- CH6/P1.6, scan index 1
 *   (CH6/CH7 spell a 2 entry scan, indexes 0..1; index 2 read past the buffer.)
 */
#ifndef USE_MAKE

#define AI8051U_DIRECT_APP

#endif

#ifdef AI8051U_DIRECT_APP
#define STC
#define MCU_STC
#define FILE_NAME					"AI8051U_DIRECT_APP"
#define FIRMWARE_NAME				"AI8051U-DA  "
#define DEAD_TIME					35

/*
 * Board: "五寸六旋翼 双路BLDC电调" (two AI8051U-34K64-QFN48, one DRV8320H each).
 * Pin/channel facts below come from
 * ref/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel and from the Ai8051U
 * manual (ADC channel map, section 21.1.1).  See firmware/DirectApp/README.md.
 *
 *   ADC_VBUS_1 : R33.2 U1.43  -> U1 pin 43 -> P1.0 -> ADC channel 0
 *   ADC_I_1    : U6.1  U1.34  -> U1 pin 34 -> P0.6 -> ADC channel 14
 *
 * (U1 pins 40..35 are P0.0..P0.5, mapped to the six DRV8320H gate inputs in the
 *  same netlist, so pin 34 is P0.6.)
 */
#define ADC_VBUS_CHANNEL_NUM		0	/* P1.0 / ADC0  */
#define ADC_CURRENT_CHANNEL_NUM		14	/* P0.6 / ADC14 */
/* Chip truth table (manual 21.1 / Ai8051U pin list): P1.0..P1.7 = ADC0..ADC7,
 * P0.0..P0.7 = ADC8..ADC15.  The simulator-free static check in
 * DirectApp/tools/verify_direct_app.py re-derives the channel from these. */
#define ADC_VBUS_PORT				P1
#define ADC_VBUS_PIN_MASK			GPIO_ModePin_0
#define ADC_VBUS_PIN_NAME			"P1.0"
#define ADC_CURRENT_PORT			P0
#define ADC_CURRENT_PIN_MASK		GPIO_ModePin_6
#define ADC_CURRENT_PIN_NAME		"P0.6"
#define VOLTAGE_ADC_CHANNEL			(1u << ADC_VBUS_CHANNEL_NUM)		/* DMA_ADC_CHSW0 */
#define CURRENT_ADC_CHANNEL			(1u << (ADC_CURRENT_CHANNEL_NUM - 8))	/* DMA_ADC_CHSW1 */
#define VOLTAGE_ADC_INDEX			0	/* slot 0 of the DMA scan (lowest channel first) */
#define CURRENT_ADC_INDEX			1	/* slot 1 of the DMA scan */

/*
 * Battery sense: VBAT - R5 33k - node - R6 4.7k - GND, node - R33 1k - P1.0,
 * C13 100nF to GND.  Divider = (33k + 4.7k) / 4.7k = 8.0213.
 * AM32's expression yields units of 10mV, therefore
 *   divider = 10 * 8.0213 = 80.2 -> 80  (0.26% low, uncalibrated)
 */
#define TARGET_VOLTAGE_DIVIDER		80
/* Current sense: INA180A2 (gain 50) across the 1mOhm low side shunt R4,
 * 50mV per ampere.  Not bench calibrated yet. */
#define MILLIVOLT_PER_AMP			50
/* Zero current output of the INA180A2 in mV.  Not measured yet, safe default 0. */
#define CURRENT_OFFSET				0

#define HARDWARE_GROUP_AI8051U_DIRECT
#define USE_SERIAL_TELEMETRY
#define BAUD_RATE 500000
#define TARGET_STALL_PROTECTION_INTERVAL 9000

#endif

#ifndef FIRMWARE_NAME
/* if you get this then you have forgotten to add the section for your target above */
#error "Missing defines for target"
#endif

#ifndef TARGET_VOLTAGE_DIVIDER
#define TARGET_VOLTAGE_DIVIDER 110
#endif

#ifndef SINE_DIVIDER
#define SINE_DIVIDER 2
#endif

#ifndef MILLIVOLT_PER_AMP
#define MILLIVOLT_PER_AMP 20
#endif

#ifndef CURRENT_OFFSET
#define CURRENT_OFFSET 0
#endif

#ifndef TARGET_STALL_PROTECTION_INTERVAL
#define TARGET_STALL_PROTECTION_INTERVAL 6500
#endif

#ifndef RAMP_SPEED_STARTUP
#define RAMP_SPEED_STARTUP 2 // adjusted 2.14 to match duty cycle change between mcu targets.
#endif

#ifndef RAMP_SPEED_LOW_RPM // below commutation interval of 250us
#define RAMP_SPEED_LOW_RPM 6
#endif

#ifndef RAMP_SPEED_HIGH_RPM
#define RAMP_SPEED_HIGH_RPM 16
#endif

#ifdef HARDWARE_GROUP_AI8051U_DIRECT
#define MCU_8051U
/*
 * PWM / DShot throttle input pin.
 *
 * This board has NO wired throttle input for PWM or DShot capture:
 *  - P1.1 (the reference port's choice) is not connected in the netlist.
 *  - P1.6/P1.7 are the CN3 CTRL_RX/CTRL_TX lines shared between both MCUs and
 *    they must stay digital (diode OR on CTRL_TX, 100R into CTRL_RX).
 *  - P3.0/P3.1 on the per-ESC header (U4/U8) are the only usable signal
 *    pins, and they are UART1.
 * UN_PWMB_Init() therefore refuses to set up PWM input capture for this group,
 * and the reference port's DShot-over-UART1 test is not claimed to work.
 */
#define THROTTLE_PWM_INPUT_WIRED	0
#define INPUT_PS					0x01
#define INPUT_PIN					P11
#define INPUT_PIN_PORT				P1
#define INPUT_MODE_PIN				GPIO_ModePin_1
#elif defined(HARDWARE_GROUP_P01)
#define MCU_8051U
/* PWM / DShot throttle capture is wired for these board groups. */
#define THROTTLE_PWM_INPUT_WIRED	1
#define INPUT_PS					0x00
#define INPUT_PIN					P01
#define INPUT_PIN_PORT				P0
#define INPUT_MODE_PIN				GPIO_ModePin_1
#elif defined(HARDWARE_GROUP_P11)
#define MCU_8051U
#define THROTTLE_PWM_INPUT_WIRED	1
#define INPUT_PS					0x01
#define INPUT_PIN					P11
#define INPUT_PIN_PORT				P1
#define INPUT_MODE_PIN				GPIO_ModePin_1
#elif defined(HARDWARE_GROUP_P21)
#define MCU_8051U
#define THROTTLE_PWM_INPUT_WIRED	1
#define INPUT_PS					0x02
#define INPUT_PIN					P21
#define INPUT_PIN_PORT				P2
#define INPUT_MODE_PIN				GPIO_ModePin_1
#elif defined(HARDWARE_GROUP_P50)
#define MCU_8051U
#define THROTTLE_PWM_INPUT_WIRED	1
#define INPUT_PS					0x03
#define INPUT_PIN					P50
#define INPUT_PIN_PORT				P5
#define INPUT_MODE_PIN				GPIO_ModePin_0
#endif

#define PHASE_A_GPIO_HIGH			P00
#define PHASE_A_GPIO_PORT_HIGH		P0
#define PHASE_A_MODE_GPIO_HIGH		GPIO_ModePin_0
#define PHASE_A_GPIO_LOW			P01
#define PHASE_A_GPIO_PORT_LOW		P0
#define PHASE_A_MODE_GPIO_LOW		GPIO_ModePin_1

#define PHASE_B_GPIO_HIGH			P02
#define PHASE_B_GPIO_PORT_HIGH		P0
#define PHASE_B_MODE_GPIO_HIGH		GPIO_ModePin_2
#define PHASE_B_GPIO_LOW			P03
#define PHASE_B_GPIO_PORT_LOW		P0
#define PHASE_B_MODE_GPIO_LOW		GPIO_ModePin_3

#define PHASE_C_GPIO_HIGH			P04
#define PHASE_C_GPIO_PORT_HIGH		P0
#define PHASE_C_MODE_GPIO_HIGH		GPIO_ModePin_4
#define PHASE_C_GPIO_LOW			P05
#define PHASE_C_GPIO_PORT_LOW		P0
#define PHASE_C_MODE_GPIO_LOW		GPIO_ModePin_5

#define PHASE_A_COMP COMP_P46
#define PHASE_B_COMP COMP_P51
#define PHASE_C_COMP COMP_P50

#ifdef MCU_8051U

#define CPU_FREQUENCY_MHZ			40
/* configSystemClock() calibrates the internal HIRC to this exact frequency
 * from the factory CHIPID values, so the number here and the clock setup are a
 * pair.  Change both together (see Mcu/8051u/Src/peripherals.c). */
#if CPU_FREQUENCY_MHZ != 40
#error "AI8051U Direct App: configSystemClock() loads the 40 MHz CHIPID18 trim"
#endif
/* Blocker B2 test hook: 0 = no MCLK output, 1..127 = SYSclk/N on P4.7 (the
 * pin is unconnected on this board).  Set to 40 for a 1 MHz scope signal. */
#ifndef DIRECT_APP_MCLK_OUTPUT_DIV
#define DIRECT_APP_MCLK_OUTPUT_DIV	0
#endif
#if DIRECT_APP_MCLK_OUTPUT_DIV < 0 || DIRECT_APP_MCLK_OUTPUT_DIV > 127
#error "DIRECT_APP_MCLK_OUTPUT_DIV must be 0 (off) or 1..127 (MCLKOCR divider)"
#endif
/* There is no bootloader: reset vector 0, no INTVECTOR(0x1000), no 0xFF1000
 * relocation.  The old APPLICATION_ADDRESS define is gone on purpose. */
#define EEPROM_START_ADD			(uint32_t)0xFFF800
/* One 512 byte flash page, reserved at the top of the code flash.  The Keil
 * project must reserve 0xFFF800-0xFFFFFF (see DirectApp/AI8051U_DirectApp.uvproj).
 *
 * The download must leave the EEPROM area at **0 bytes**, so the whole 64 KB is
 * program flash and IAP addresses the absolute code address directly.  If an
 * EEPROM area is allocated instead, manual 21.4.1 switches IAP_ADDRE/ADDRH/ADDRL
 * to an area-relative offset, the 0xFFF800 write is then out of range, the
 * settings block never lands and the bench image stops after its start-up beep.
 * Measured on hardware (docs/FLASHING.md section 5). */
#define EEPROM_RESERVED_SIZE		512
#define EEPROM_END_ADD				(uint32_t)(EEPROM_START_ADD + EEPROM_RESERVED_SIZE - 1)
#define PWM_CLOCK_MHZ				CPU_FREQUENCY_MHZ

#define PWM_FREQUNCY_HZ				24000
#define PWM_AUTORELOAD				((PWM_CLOCK_MHZ * 1000000 / PWM_FREQUNCY_HZ) - 1)

#define TARGET_MIN_BEMF_COUNTS		2
#define USE_ADC
#ifndef CURRENT_ADC_INDEX
#error "CURRENT_ADC_INDEX must be defined for this MCU (DMA scan slot of the current channel)"
#endif
#ifndef VOLTAGE_ADC_INDEX
#error "VOLTAGE_ADC_INDEX must be defined for this MCU (DMA scan slot of the VBUS channel)"
#endif
#define DSHOT_PRIORITY_THRESHOLD	70

/*
 * DRV8320H gate driver control, from the netlist:
 *   ENABLE_1 : R17.2 U1.12 U2.22 -> P3.5, R17 10k to GND (driver off at reset)
 *   nFAULT_1 : R16.2 U1.10 U2.17 -> P3.3, R16 10k to 5V (open drain, active low)
 */
#define DRV_ENABLE_PIN				P35
#define DRV_ENABLE_PORT			P3
#define DRV_ENABLE_MODE_PIN			GPIO_ModePin_5
#define DRV_NFAULT_PIN				P33
#define DRV_NFAULT_PORT			P3
#define DRV_NFAULT_MODE_PIN			GPIO_ModePin_3
/* P4.1 = CMPO_2 in the reference design, wired to LED1 via R25 to GND.
 * With the comparator disabled (see README blocker B1) it is a plain GPIO. */
/* Status LED on P4.1.
 *
 * DIRECT_APP_CMPO_ON_P41 hands this pin to the comparator's hardware output.
 * In that build every firmware write must be compiled out, or the scope sees
 * firmware and comparator fighting over the same pad.  LED_SET/LED_TOGGLE are
 * the only sanctioned way to drive it -- never write P41 directly. */
/* The comparator-output diagnostic is defined in direct_app.h, but that header
 * includes this one, so it cannot be consulted here by name.  Read the raw
 * compile-time symbol instead: build_variants.py passes it on the command line,
 * which is visible everywhere. */
#ifndef DIRECT_APP_CMPO_ON_P41
#define DIRECT_APP_CMPO_ON_P41 0
#endif

#if DIRECT_APP_CMPO_ON_P41
#define DIRECT_APP_STATUS_LED 0
#else
#define DIRECT_APP_STATUS_LED 1
#endif

#if DIRECT_APP_STATUS_LED
#define STATUS_LED_PIN				P41
#define STATUS_LED_PORT			P4
#define STATUS_LED_SET(v)		(STATUS_LED_PIN = (v))
#define STATUS_LED_TOGGLE()		(STATUS_LED_PIN = !STATUS_LED_PIN)
#else
/* Comparator owns P4.1: compile the writes out entirely. */
#define STATUS_LED_SET(v)		do { } while (0)
#define STATUS_LED_TOGGLE()		do { } while (0)
#endif
#define STATUS_LED_MODE_PIN			GPIO_ModePin_1

#endif

#define NVIC_SystemReset()	while (1)


#ifndef LOOP_FREQUENCY_HZ
#define LOOP_FREQUENCY_HZ 20000
#endif

#define PID_LOOP_DIVIDER (LOOP_FREQUENCY_HZ / 1000)


#endif /* INC_TARGET_H_ */
