/*
 * targets.h
 *
 * AM32 2.21 移植目标定义 —— AI8051U (STC8051U-32Bit Series)
 *
 * 引脚定义来源：docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel
 * 参考工程：docs/ref/Icey7122_AM32_AI8051U (AM32 2.18 port)
 * 上游蓝本：docs/ref/AM32 @ v2.21
 */
#ifndef INC_TARGET_H_
#define INC_TARGET_H_

#ifndef USE_MAKE

#define AM32REF_8051U

#endif

#ifdef AM32REF_8051U

#define STC
#define MCU_STC
#define MCU_8051U					1
#define FILE_NAME					"AM32REF_8051U"
#define FIRMWARE_NAME 				"AI8051-REF "
#define DEAD_TIME 					35
#define MILLIVOLT_PER_AMP 			100
#define CURRENT_OFFSET 				2
#define TARGET_VOLTAGE_DIVIDER 		110
#define TARGET_STALL_PROTECTION_INTERVAL 9000

/* ------------------------------------------------------------------ *
 * ADC 通道（网表：ADC_VBUS_1 = U1.43 = P1.0；ADC_I_1 = U1.34 = P0.6）
 * ------------------------------------------------------------------ */
#define VOLTAGE_ADC_CHANNEL			(1UL << 0)	/* P1.0 = ADC0  */
#define VOLTAGE_ADC_PIN 			0			/* DMA 通道索引 0 */
#define VOLTAGE_ADC_PORT			P1
#define VOLTAGE_ADC_MODE_PIN		GPIO_ModePin_0

#define CURRENT_ADC_CHANNEL			(1UL << 14)	/* P0.6 = ADC14 */
#define CURRENT_ADC_PIN 			1			/* DMA 通道索引 1 */
#define CURRENT_ADC_PORT			P0
#define CURRENT_ADC_MODE_PIN		GPIO_ModePin_6

/* ------------------------------------------------------------------ *
 * 栅极驱动（网表：ENABLE_1 = U1.12 = P3.5；nFAULT_1 = U1.10 = P3.3）
 * ------------------------------------------------------------------ */
#define DRIVER_ENABLE_PIN			P35
#define DRIVER_ENABLE_PORT			P3
#define DRIVER_ENABLE_MODE_PIN		GPIO_ModePin_5
#define DRIVER_FAULT_PIN			P33
#define DRIVER_FAULT_PORT			P3
#define DRIVER_FAULT_MODE_PIN		GPIO_ModePin_3

/* ------------------------------------------------------------------ *
 * 控制串口（网表：CTRL_RX = U1.3 = P1.6；CTRL_TX = U1.4 = P1.7）
 * 双 MCU 并联在同一条总线上，各串 100Ω(RX) / 33Ω+BAT54(TX) 隔离。
 * 不做广播特调，仅依赖电阻隔离。
 * ------------------------------------------------------------------ */
#define ESC_SERIAL_CONTROL
#define BAUD_RATE 115200UL
#define CONTROL_RX_PIN				P16
#define CONTROL_TX_PIN				P17
#define CONTROL_PORT				P1
#define CONTROL_RX_MODE_PIN			GPIO_ModePin_6
#define CONTROL_TX_MODE_PIN			GPIO_ModePin_7

/* 节点地址（1 = 电机 A 路，2 = 电机 B 路）。仅用于状态应答寻址，
   协议层广播帧两片都执行；不对广播做特调。 */
#ifndef ESC_NODE_ADDRESS
#define ESC_NODE_ADDRESS 1
#endif
#if ESC_NODE_ADDRESS != 1 && ESC_NODE_ADDRESS != 2
#error "ESC_NODE_ADDRESS must be 1 or 2"
#endif

/* 上电默认是否放开功率级。不为 0 时固件一上电就使能 DRV8320。 */
#ifndef ESC_POWER_STAGE_ENABLE
#define ESC_POWER_STAGE_ENABLE 0
#endif

/* ------------------------------------------------------------------ *
 * 无 DShot/PWM 输入引脚（网表确认），因此不定义 HARDWARE_GROUP_*。
 * 节流值唯一来源为控制串口，见 app/Src/esc_control.c。
 * ------------------------------------------------------------------ */

#endif /* AM32REF_8051U */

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

/* 三相互补 PWM 输出（网表：AIN_H_1=U1.40=P0.0 … CIN_L_1=U1.35=P0.5） */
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

/* BEMF 比较器（网表：A_BMEF_1=U1.32=P4.6、B_BMEF_1=U1.25=P5.1、
   C_BMEF_1=U1.24=P5.0、虚拟中点 V_NEUTRAL_1=U1.30=P4.5） */
#define PHASE_A_COMP COMP_P46
#define PHASE_B_COMP COMP_P51
#define PHASE_C_COMP COMP_P50
#define PHASE_NEU_COMP_COMP PINIPH

#ifdef MCU_8051U

#define CPU_FREQUENCY_MHZ 			40
#define APPLICATION_ADDRESS 		(uint32_t)0xFF1000
#define EEPROM_START_ADD 			(uint32_t)0xFFF800
#define PWM_CLOCK_MHZ 				CPU_FREQUENCY_MHZ

#define PWM_FREQUNCY_HZ				24000
#define PWM_AUTORELOAD 				((PWM_CLOCK_MHZ * 1000000 / PWM_FREQUNCY_HZ) - 1)

/* AM32 2.21 用 TIM1_AUTORELOAD 命名换算寄存器 */
#ifndef NOMINAL_PWM
#define NOMINAL_PWM					24000U
#endif
#ifndef TIM1_AUTORELOAD
#define TIM1_AUTORELOAD				((uint16_t)(CPU_FREQUENCY_MHZ * 1000U * 1000U / NOMINAL_PWM) - 1)
#endif

/* 换相间隔阈值：低于该值走「轮询」捕获过零，之上走比较器中断。
   2.21 引入，bi_direction 时自动折半。 */
#ifndef POLLING_MODE_THRESHOLD
#define POLLING_MODE_THRESHOLD		2000
#endif

#define TARGET_MIN_BEMF_COUNTS 		2
#define USE_ADC
#ifndef CURRENT_ADC_PIN
#define CURRENT_ADC_PIN 				1
#define CURRENT_ADC_CHANNEL 			(1UL << 14)
#endif
#ifndef VOLTAGE_ADC_PIN
#define VOLTAGE_ADC_PIN 				0
#define VOLTAGE_ADC_CHANNEL 			(1UL << 0)
#endif
#define DSHOT_PRIORITY_THRESHOLD 	70

#endif /* MCU_8051U */

#define NVIC_SystemReset() 	while (1)

#ifndef LOOP_FREQUENCY_HZ
#define LOOP_FREQUENCY_HZ 20000
#endif

#define PID_LOOP_DIVIDER (LOOP_FREQUENCY_HZ / 1000)

#endif /* INC_TARGET_H_ */
