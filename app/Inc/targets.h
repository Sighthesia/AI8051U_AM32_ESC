/*
 * target.h
 *
 *  Created on: 2024年12月1日
 *      Author: 17263
 */
#ifndef INC_TARGET_H_
#define INC_TARGET_H_

#ifndef USE_MAKE

#define AM32REF_8051U

#endif

#ifdef AM32REF_8051U
#define STC
#define MCU_STC
#define FILE_NAME 					"AM32REF_8051U"
#define FIRMWARE_NAME 				"AI8051-REF "
#define DEAD_TIME 					35
#define HARDWARE_GROUP_P11
#define MILLIVOLT_PER_AMP 			100
#define CURRENT_OFFSET 				2
#define TARGET_VOLTAGE_DIVIDER 		110
#define VOLTAGE_ADC_CHANNEL			(1UL << 0)
#define VOLTAGE_ADC_PIN 			1
#define VOLTAGE_ADC_PORT			P1
#define VOLTAGE_ADC_MODE_PIN		GPIO_ModePin_0
#define CURRENT_ADC_CHANNEL			(1UL << 14)
#define CURRENT_ADC_PIN 			2
#define CURRENT_ADC_PORT			P0
#define CURRENT_ADC_MODE_PIN		GPIO_ModePin_6
#define DRIVER_ENABLE_PIN			P35
#define DRIVER_ENABLE_PORT			P3
#define DRIVER_ENABLE_MODE_PIN		GPIO_ModePin_5
#define DRIVER_FAULT_PIN			P33
#define DRIVER_FAULT_PORT			P3
#define DRIVER_FAULT_MODE_PIN		GPIO_ModePin_3
#define ESC_SERIAL_CONTROL
#define BAUD_RATE 115200UL
#ifndef ESC_NODE_ADDRESS
#define ESC_NODE_ADDRESS 1
#endif
#if ESC_NODE_ADDRESS != 1 && ESC_NODE_ADDRESS != 2
#error "ESC_NODE_ADDRESS must be 1 or 2"
#endif
#ifndef ESC_POWER_STAGE_ENABLE
#define ESC_POWER_STAGE_ENABLE 0
#endif
#define CONTROL_RX_PIN P16
#define CONTROL_TX_PIN P17
#define CONTROL_PORT P1
#define CONTROL_RX_MODE_PIN GPIO_ModePin_6
#define CONTROL_TX_MODE_PIN GPIO_ModePin_7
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

#ifdef HARDWARE_GROUP_P01
#define MCU_8051U
#define INPUT_PS 					0x00
#define INPUT_PIN 					P01
#define INPUT_PIN_PORT 				P0
#define INPUT_MODE_PIN				GPIO_ModePin_1
#elif defined(HARDWARE_GROUP_P11)
#define MCU_8051U
#define INPUT_PS 					0x01
#define INPUT_PIN 					P11
#define INPUT_PIN_PORT 				P1
#define INPUT_MODE_PIN				GPIO_ModePin_1
#elif defined(HARDWARE_GROUP_P21)
#define MCU_8051U
#define INPUT_PS 					0x02
#define INPUT_PIN 					P21
#define INPUT_PIN_PORT 				P2
#define INPUT_MODE_PIN				GPIO_ModePin_1
#elif defined(HARDWARE_GROUP_P50)
#define MCU_8051U
#define INPUT_PS 					0x03
#define INPUT_PIN 					P50
#define INPUT_PIN_PORT 				P5
#define INPUT_MODE_PIN				GPIO_ModePin_0
#endif

#define PHASE_A_GPIO_HIGH 			P00
#define PHASE_A_GPIO_PORT_HIGH 		P0
#define PHASE_A_MODE_GPIO_HIGH		GPIO_ModePin_0
#define PHASE_A_GPIO_LOW 			P01
#define PHASE_A_GPIO_PORT_LOW 		P0
#define PHASE_A_MODE_GPIO_LOW		GPIO_ModePin_1

#define PHASE_B_GPIO_HIGH 			P02
#define PHASE_B_GPIO_PORT_HIGH 		P0
#define PHASE_B_MODE_GPIO_HIGH		GPIO_ModePin_2
#define PHASE_B_GPIO_LOW 			P03
#define PHASE_B_GPIO_PORT_LOW 		P0
#define PHASE_B_MODE_GPIO_LOW		GPIO_ModePin_3

#define PHASE_C_GPIO_HIGH 			P04
#define PHASE_C_GPIO_PORT_HIGH 		P0
#define PHASE_C_MODE_GPIO_HIGH		GPIO_ModePin_4
#define PHASE_C_GPIO_LOW 			P05
#define PHASE_C_GPIO_PORT_LOW 		P0
#define PHASE_C_MODE_GPIO_LOW		GPIO_ModePin_5

#define PHASE_A_COMP COMP_P46
#define PHASE_B_COMP COMP_P51
#define PHASE_C_COMP COMP_P50

#ifdef MCU_8051U

#define CPU_FREQUENCY_MHZ 			40
#define APPLICATION_ADDRESS 		(uint32_t)0xFF1000
#define EEPROM_START_ADD 			(uint32_t)0xFFF800
#define PWM_CLOCK_MHZ 				CPU_FREQUENCY_MHZ

#define PWM_FREQUNCY_HZ				24000
#define PWM_AUTORELOAD 				((PWM_CLOCK_MHZ * 1000000 / PWM_FREQUNCY_HZ) - 1)

#define TARGET_MIN_BEMF_COUNTS 		2
#define USE_ADC
#ifndef CURRENT_ADC_PIN
#define CURRENT_ADC_PIN 			
#define CURRENT_ADC_CHANNEL 		
#endif
#ifndef VOLTAGE_ADC_PIN
#define VOLTAGE_ADC_PIN 			
#define VOLTAGE_ADC_CHANNEL 		
#endif
#define DSHOT_PRIORITY_THRESHOLD 	70

#endif

#define NVIC_SystemReset() 	while (1)


#ifndef LOOP_FREQUENCY_HZ
#define LOOP_FREQUENCY_HZ 20000
#endif

#define PID_LOOP_DIVIDER (LOOP_FREQUENCY_HZ / 1000)


#endif /* INC_TARGET_H_ */
