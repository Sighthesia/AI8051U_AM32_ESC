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
/*
  电流采样标定 —— 由网表推导：
    U6/U11 = INA180**A2**（增益 50 V/V）
    R4/R48 = 1 mΩ 分流
  => 50 mV/A
  上游 2.21 的非 NXP 分支是
      actual = ((raw*3300/41) - OFFSET*100) / MILLIVOLT_PER_AMP
  其中 4095/41 ≈ 100 把「x100（10mA 单位）」折进了除数，
  所以各 target 都填**物理 mV/A**（上游 g071 系列是 8~30）。
  绝对刻度仍继承上游这个量纲怪癖，需上板用已知电流校准；
  但 target 之间的相对关系按物理 mV/A 填才是对的。
*/
#define MILLIVOLT_PER_AMP 			50
#define CURRENT_OFFSET 				2
#define TARGET_VOLTAGE_DIVIDER 		110
#define TARGET_STALL_PROTECTION_INTERVAL 9000

/* ------------------------------------------------------------------ *
 * ADC 通道（网表：ADC_VBUS_1 = U1.43 = P1.0；ADC_I_1 = U1.34 = P0.6）
 *
 * *_ADC_CHANNEL 是硬件 ADC 通道号（进 DMA_ADC_CHSW 位图）；
 * *_ADC_PIN 则是该通道在 DMA 扫描序列里的「位置序号」，1 基
 * —— adc.c 用 `adc_dma_buffer[PIN * (ADC_TRANS_NUM+2) - 1]` 取该通道
 * 64 个样本的最后一行。两个值不是一回事，写错会读越界/串通道。
 *
 * DMA_ADC_CHSW0/1 由下面两个 CHANNEL 按位或得到：CHSW bit0 最先扫，
 * 所以 ADC0（电压）= 位置 1，ADC14（电流）= 位置 2。
 * ------------------------------------------------------------------ */
#define VOLTAGE_ADC_CHANNEL			(1UL << 0)	/* P1.0 = ADC0  */
#define VOLTAGE_ADC_PIN 			1			/* DMA 扫描位置 1（1 基） */
#define VOLTAGE_ADC_PORT			P1
#define VOLTAGE_ADC_MODE_PIN		GPIO_ModePin_0

#define CURRENT_ADC_CHANNEL			(1UL << 14)	/* P0.6 = ADC14 */
#define CURRENT_ADC_PIN 			2			/* DMA 扫描位置 2（1 基） */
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

/* ------------------------------------------------------------------ *
 * 转速调试台（P3.0 RX / P3.1 TX，软件位同步 + T11 采样中断）
 *
 * 默认关闭。位同步 UART 的中断率 = 波特率 x 过采样倍数：
 *   115200 x 8 = 921.6 kHz，在 40MHz CPU 上仅 ISR 就要吃掉九成算力，
 *   20kHz 换相主循环与 BEMF 捕获会被饿死（并连带触发看门狗复位）。
 *   需要时置 1 打开，并自行评估时序影响。
 * ------------------------------------------------------------------ */
#ifndef ESC_DEBUG_CONSOLE
#define ESC_DEBUG_CONSOLE			0
#endif

/* ---------------------------------------------------------------------
 * 调试台心跳（上行「活着」信号）的默认频率，单位 Hz，0 = 不发
 *
 * 上电后固件按这个节拍主动往外发定长二进制帧，主机不需要抓任何窗口 ——
 * 这正是 ESC_DEBUG_CONSOLE 存在的意义被用满的方式。带内的电压/状态位
 * 让「固件在跑 + 时钟对 + 母线有电」三件事一次说清。
 *
 * ⚠ 成本：调试口 TX 是纯轮询阻塞，9600 波特率下 1 字节 = 1.042ms。
 *   一帧 6 字节 = 6.25ms 阻塞，所以占用率 ≈ 6.25 x 频率 (%)。
 *     10Hz -> 6.3%    20Hz -> 12.5%
 *   上限锁 20Hz。再高会明显啃 20kHz 换相主循环的裕量。
 *   要接电机时先用 `hb 0` 关掉再 spin —— 这也是心跳存在的意义之一：
 *   观测与动力可以随时互相让路。
 *
 * 运行时可用 `hb [0..20]` 改，不用重烧。
 * ------------------------------------------------------------------ */
#ifndef ESC_DEBUG_HEARTBEAT_HZ
#define ESC_DEBUG_HEARTBEAT_HZ		10
#endif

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

/* ⚠ 必须和 peripherals.c 的 configSystemClock() 真正选中的时钟一致。
   本板焊有 40MHz 晶振（X1 -> U1.15/U1.16 的 XTALO/XTALI），
   configSystemClock() 按官方 clock_init() 选外部晶振：
       XOSCCR=0xC0; CLKDIV=0x00; CLKSEL=0x01;  -> 40MHz
   ⚠ 别再用手册 8.6.4 那套 CLKSEL=0x0c 选 IRC48M：那是把芯片当
     IRC48M 专用板子的写法，照搬到装有晶振的板上会让主时钟跑到
     一个本工程并未配置的振荡器上，表现为所有引脚恒定、像固件没跑。
   依据见 STCAI8051U_Library 的 zf_common_clock.c clock_init()。 */
#define CPU_FREQUENCY_MHZ		40
#define EEPROM_START_ADD 			(uint32_t)0xFFF800
#define PWM_CLOCK_MHZ 				CPU_FREQUENCY_MHZ

#define PWM_FREQUNCY_HZ				24000
#define PWM_AUTORELOAD 				((PWM_CLOCK_MHZ * 1000000 / PWM_FREQUNCY_HZ) - 1)

/* ------------------------------------------------------------------ *
 * 出厂参数（擦除态参数页的自愈目标）
 *
 * 纯 APP 架构：没有 bootloader，也不需要外部工具灌参数。参数页在
 * 0xFFF800，STC-ISP 只烧 app hex 时那里是擦除态（全 0xFF）。固件在
 * loadEEpromSettings() 里检测到整页全 0xFF 就填下面这套值并存回。
 *
 * 为什么要自愈而不用外部 hex 灌：外部方案要在 app 与 0xF800 之间留
 * 41KB 空洞，STC-ISP 校验阶段必然失败（缓冲未覆盖处是 0x00，芯片擦除态
 * 读回 0xFF，逐字节不匹配）。自愈之后只需烧一个 app hex。
 *
 * ⚠ 唯一的致命字段是 FACTORY_MOTOR_POLES。全 0xFF 时：
 *      motor_poles = 0xFF -> rpm_level_div = 32/255 = 0
 *      -> low_rpm_level = high_rpm_level = 0
 *      -> motor_kv = 10240 >= 300，低转限流保持开启
 *      -> main.c 的 map(k_erpm, 0, 0, ...) 除以 (0-0)
 *      -> functions.c 的 map() 无防护，8051 MDU 不兜底
 *      -> duty_cycle_maximum 变随机值
 *   必须落在 1..32（保证 32/poles >= 1）。
 *
 * 其余字段即使留 0xFF 也安全，loadEEpromSettings() 自带范围改写：
 *   pwm_frequency  0xFF 进不了 7<x<145，走 else 用 TIM1_AUTORELOAD，仍 24kHz
 *   limits.temperature 越界被改写成 255 = 关闭限温
 *   brake_on_zero_throttle >9 被改写成 0
 *   minimum_duty_cycle / startup_power 越界归 0
 * 所以这里只写「会被改写」或「会导致除零」的字段，其余保持 0xFF ——
 * 让它们继续走固件既有的自愈分支，逻辑只有一处。
 * ------------------------------------------------------------------ */
#ifndef FACTORY_EEPROM_VERSION
#define FACTORY_EEPROM_VERSION		4
#endif
#ifndef FACTORY_MOTOR_POLES
#define FACTORY_MOTOR_POLES			14		/* 必须 1..32，见上 */
#endif
#ifndef FACTORY_MOTOR_KV
#define FACTORY_MOTOR_KV			40		/* 固件换算为 40*40+20 = 1620 */
#endif
#ifndef FACTORY_PWM_FREQUENCY
#define FACTORY_PWM_FREQUENCY		24		/* 7<x<145 -> 24.0kHz */
#endif
#ifndef FACTORY_INPUT_TYPE
#define FACTORY_INPUT_TYPE			3		/* SERIAL_IN，本板无 DShot/PPM 脚 */
#endif
#ifndef FACTORY_LIMITS_TEMPERATURE
#define FACTORY_LIMITS_TEMPERATURE	255	/* 255 = 关闭限温；本板无 NTC 通道 */
#endif

/*
  AM32 2.21 用 TIM1_AUTORELOAD 命名换算寄存器。
  ⚠ C251 的 int / unsigned int 是 16 位：`1000U*1000U` 会在 16 位里回绕成
  23040，/24000 得 0、-1 得 65535，于是 ARR=65535 → PWM 频率 610Hz、
  占空比公式全部饱和、提示音静音。上游 ARM 是 32 位 int 所以同一行正确。
  必须显式用 32 位 long 后缀（UL）强制提升。
*/
#ifndef NOMINAL_PWM
#define NOMINAL_PWM					24000UL
#endif
#ifndef TIM1_AUTORELOAD
#define TIM1_AUTORELOAD				((uint16_t)((CPU_FREQUENCY_MHZ * 1000UL * 1000UL / NOMINAL_PWM) - 1))
#endif

/* 换相间隔阈值：低于该值走「轮询」捕获过零，之上走比较器中断。
   2.21 引入，bi_direction 时自动折半。 */
#ifndef POLLING_MODE_THRESHOLD
#define POLLING_MODE_THRESHOLD		2000
#endif

#define TARGET_MIN_BEMF_COUNTS 		2
#define USE_ADC
#ifndef CURRENT_ADC_PIN
#define CURRENT_ADC_PIN 				2
#define CURRENT_ADC_CHANNEL 			(1UL << 14)
#endif
#ifndef VOLTAGE_ADC_PIN
#define VOLTAGE_ADC_PIN 				1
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
