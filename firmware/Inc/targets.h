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
/* ADC reference is the MCU supply. Measured through the internal 1.19 V bandgap
 * on channel 15 (969 counts at first, then 60<<4): AVcc is about 5.08 V, not the
 * 3.3 V the upstream formulas assume. Using 3300 there reports every voltage and
 * current 1.52x low. */
#define TARGET_AVCC_MV				5080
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

/* ADC reference in mV. Boards that measure it (see TARGET_AVCC_MV above) keep
 * their own; the upstream default assumes a 3.3 V reference. */
#ifndef TARGET_AVCC_MV
#define TARGET_AVCC_MV 3300
#endif
#ifndef AVCC_MV
#define AVCC_MV TARGET_AVCC_MV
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
 * project must reserve 0xFFF800-0xFFFFFF (see DirectApp/AI8051U_DirectApp.uvproj)
 * and the STC-ISP download must place the data flash (EEPROM) region so that it
 * covers 0xFFF800..0xFFF9FF, otherwise IAP erases fail. */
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
#define STATUS_LED_PIN				P41
#define STATUS_LED_PORT			P4
#define STATUS_LED_MODE_PIN			GPIO_ModePin_1

/* 20 kHz 主环频率。必须定义在 ESC_BUS_TIMEOUT_TICKS 之前，因为后者用
 * LOOP_FREQUENCY_HZ 算超时 tick 数。 */
#ifndef LOOP_FREQUENCY_HZ
#define LOOP_FREQUENCY_HZ 20000
#endif

/*
 * ESC Bus v1 串口总线协议（docs/ESC_BUS_PROTOCOL.md）。
 *
 * 默认 0：不接管 UART1，不改变任何现有行为。为 1 时需要：
 *   - EEPROM 的 input_type = SERIAL_IN（3）
 *   - UART1 帧格式为 8N1（当前 uart.c 是 8-O-1，见文档 §2.1.1）
 *
 * 为什么默认关：帧格式尚未确认（文档 §12.2 第 1 条），而且 ESC Bus 接管
 * newinput 之后，PWM/DShot 输入通路就不再驱动电机。开关留着，便于在
 * 同一份源码上同时保留两条输入路径，直到总线联调通过。
 */
#ifndef ESC_BUS_ENABLED
#define ESC_BUS_ENABLED				0
#endif

/*
 * Receive-only ESC Bus input on the CN3 control bus: the FC drives the ESC and
 * the ESC never transmits.  Both options below skip TEL and printf, take UART
 * reception out of the 20 kHz loop's polling and into an ISR ring parsed in the
 * foreground, disable bench throttle injection and select SERIAL_IN.  They
 * differ only in which UART1 pin receives.
 *
 *   ESC_BUS_P16_RX            1 = UART1 RXD on P1.6 (netlist CN3.2)
 *   ESC_BUS_P17_RX_EXPERIMENT 1 = HDSEL receive on TXD/P1.7 (CN3.1, via diode)
 *
 * P1.6 is what the netlist wires to CN3.2, so it is the route a standard
 * harness reaches.  P1.7 requires HDSEL, and the manual does not name HDSEL's
 * receive pin; that option is kept only to rebuild the archived experiment.
 * Neither is enabled by default.
 */
#ifndef ESC_BUS_P16_RX
#define ESC_BUS_P16_RX 0
#endif
#ifndef ESC_BUS_P17_RX_EXPERIMENT
#define ESC_BUS_P17_RX_EXPERIMENT 0
#endif
/* Either route.  This is the macro the shared receive path is guarded by. */
#define ESC_BUS_EXTERNAL_RX (ESC_BUS_P16_RX || ESC_BUS_P17_RX_EXPERIMENT)
#if ESC_BUS_EXTERNAL_RX && !ESC_BUS_ENABLED
#error "external ESC Bus receive requires ESC_BUS_ENABLED"
#endif
#if ESC_BUS_P16_RX && ESC_BUS_P17_RX_EXPERIMENT
#error "CN3.2 and CN3.1 receive routes are mutually exclusive"
#endif

/*
 * ESC_BUS_COMPACT_CTRL: accept only the 12-byte compact CTRL as motor control.
 *
 * Off by default.  When on, the legacy 16-byte CTRL is not decoded at all, so
 * there is no way for a noise byte to switch this node between two
 * interpretations of the same bytes.  A node built this way only works with a
 * flight controller whose SERVO_ESCB_FMT is 1; the two formats are not
 * auto-detected in either direction.
 *
 * Compact frames have no poll field and no node byte, so this option requires
 * the receive-only external route (the ESC never transmits).
 */
#ifndef ESC_BUS_COMPACT_CTRL
#define ESC_BUS_COMPACT_CTRL 0
#endif
#if ESC_BUS_COMPACT_CTRL && !ESC_BUS_EXTERNAL_RX
#error "ESC_BUS_COMPACT_CTRL requires ESC_BUS_P16_RX (receive-only route)"
#endif

/* 本节点地址，1..6。与飞控 CTRL.poll / thr[] 的索引一一对应。 */
#ifndef ESC_BUS_NODE_ADDRESS
#define ESC_BUS_NODE_ADDRESS		1
#endif

/*
 * DIRECT_APP_ADC_ENABLE: 打开 VBUS/电流采样的 ADC_DMA 循环扫描。
 *
 * 缺省 0：飞行候选镜像不在未标定的传感器上做判断。台架镜像需要电压/电流
 * 才把 TEL 填满，打开后 adc_dma_buffer 必须留在 xdata 段（01:xxxx），
 * DMA_ADC_RXA 只有 16 位、装的是段内偏移（手册 33.4.6 + 10.2.12），
 * 由 firmware/DirectApp/tools/verify_direct_app.py 在 .map 上复核。
 */
#ifndef DIRECT_APP_ADC_ENABLE
#define DIRECT_APP_ADC_ENABLE 0
#endif

/*
 * ESC_BUS_TEL_RAW_ADC: 诊断用，把 TEL 载荷换成 ADC 原始值而不是工程单位。
 *
 * 只用来定位“电压/电流读数不对”到底是采样、布局还是换算的问题：原始值
 * 通过飞控的 escbase_payload_by_node 直接读出来，不经过任何换算。
 * 这个宏打开的镜像不能用于台架数据采集。
 */
#ifndef ESC_BUS_TEL_RAW_ADC
#define ESC_BUS_TEL_RAW_ADC 0
#endif

/*
 * ESC_BUS_TEL_DIAG: 诊断用，把 AM32 内部状态塞进 TEL 载荷，用来回答
 * “电机为什么不起转”。协议字段本身不变，只是换了含义：
 *
 *   status   : 位图 armed|running<<1|old_routine<<2|desync_check<<3|
 *              stepper_sine<<4|prop_brake_active<<5
 *   state    : 真实状态机快照
 *   erpm     : 真实 erpm/100
 *   current  : input（0..2047，油门进入 AM32 之后的值）
 *   voltage  : duty_cycle_setpoint（0..2000）
 *   temp     : zero_crosses，封顶 127（127 表示“>=127”）
 *   duty     : 真实 duty_cycle（0..255 量纲）
 *   consumed : duty_cycle_maximum（0..2000）
 *
 * 与 ESC_BUS_TEL_RAW_ADC 同性质：只用于定位，不能用来采数据。
 */
#ifndef ESC_BUS_TEL_DIAG
#define ESC_BUS_TEL_DIAG 0
#endif

/*
 * ESC_BUS_ARM_ZERO_MS / ESC_BUS_START_DUTY / ESC_BUS_START_SETTLE_MS: 自有
 * 输入状态机的时序与起转占空比（详见 targets.h 的 ESC_BUS_OWN_MOTOR_SM）。
 */
#ifndef ESC_BUS_ARM_ZERO_MS
#define ESC_BUS_ARM_ZERO_MS 800
#endif
#ifndef ESC_BUS_START_DUTY
#define ESC_BUS_START_DUTY 300
#endif
#ifndef ESC_BUS_START_SETTLE_MS
#define ESC_BUS_START_SETTLE_MS 120
#endif

/*
 * ESC_BUS_OWN_MOTOR_SM: 总线镜像自己拥有「解锁 / 油门发布」这一层。
 *
 * 为什么：AM32 的解锁、斜坡、起动限幅是围绕 PWM/DShot 捕获的节奏写的，把
 * 油门从 UART 灌进 newinput 以后，它的隐式假设（每帧调一次 setInput、
 * signaltimeout 由捕获中断清零、arming 计数由 inputSet 驱动）全部不成立，
 * 台架现象是「反复解锁、解锁音被打断、duty 不进、低速不起转」。
 *
 * 这一模式按 bench_run.c 已验证的做法工作：
 *   - 20 kHz tick 里把 newinput/adjusted_input/input 钉成状态机算出的值，
 *     inputSet=1、signaltimeout=0、armed 由状态机决定；
 *   - setInput() 由本模块按 5 kHz 调用，不再由收帧路径调用；
 *   - 两段式起转：先用实测能起转的占空比起转（ESC_BUS_START_DUTY），
 *     闭环稳定 ESC_BUS_START_SETTLE_MS 后再给目标油门。
 * 换相内核（commutate / zcfoundroutine / 比较器）完全不动。
 */
#ifndef ESC_BUS_OWN_MOTOR_SM
#define ESC_BUS_OWN_MOTOR_SM 0
#endif

/*
 * ESC_BUS_BENCH_PIN: 诊断用。镜像同时具备 ESC Bus 接收路径与 bench_run 的
 * 固定油门/解锁钉值，但**总线不接管油门**：收帧只更新链路与遥测状态。
 *
 * 目的：把「接收路径存在」与「总线控制油门」两件事分开。ss15hold 能转、
 * 所有总线控速的镜像都不转，用这个镜像能判定到底是哪一半导致的。
 */
#ifndef ESC_BUS_BENCH_PIN
#define ESC_BUS_BENCH_PIN 0
#endif

/*
 * ESC_BUS_DUTY_CEILING: 输入层强行保证的起动上限（0..2000 占空比量纲）。
 *
 * 实测：总线直灌输入时 AM32 的三道钳位没有一条路径被抬起来 ——
 * minimum_duty_cycle=135、duty_cycle_maximum=1000、startup_max_duty_cycle=376，
 * 于是起转段被按在 10%，落在「必抖」的区间，old_routine 永远回不到 0。
 * 输入层现在是唯一确定会被执行的路径，所以由它来保证上限。
 *
 * 2000 = 不额外限幅；低速 400 的保护用 ESC_BUS_DUTY_CEILING 单独表达，
 * 真正的电流保护靠 current_limit（标定后再开）。
 */
#ifndef ESC_BUS_DUTY_CEILING
#define ESC_BUS_DUTY_CEILING 2000
#endif

/*
 * ESC_BUS_DUTY_SLEW: 输入层自己的占空比斜率，单位是「每 20 kHz tick 的
 * 占空比增量」。2 = 每秒 40000 单位（0..2000 满量程 50 ms 走完）。
 *
 * 为什么要有：AM32 的斜坡靠 last_duty_cycle 推进，而 last_duty_cycle 会被
 * 它自己的失步/堵转分支反复重置，实测把实际 duty 锁在个位数（setpoint 300
 * 时 duty_cycle=2），电机因此完全没有力矩。输入层接管 duty 后斜率必须自己
 * 给，否则一个 tick 内的跳变会直接冲击桥臂。
 */
#ifndef ESC_BUS_DUTY_SLEW
#define ESC_BUS_DUTY_SLEW 2
#endif

/*
 * ESC_BUS_FINGERPRINT: 把本镜像的关键常量写进 TEL 的保留位，用它回答
 * “烧进去的到底是哪一版”。台架镜像反复出现“以为烧了全行程版、实际还是
 * 10% 版”的情况，而电调没有调试口，只能靠遥测自报。
 *
 * 编码：status 的 bit9..15 = 数值 / 100（例如上限 2000 -> 20）。
 * 这些位在协议里保留、当前无定义，飞控也不会解读。
 */
/*
 * ESC_BUS_FORCE_NODE_ADDRESS: 0 = 用 EEPROM 里的 node_address（发布行为）;
 * 1..6 = 忽略 EEPROM，直接用该地址。
 *
 * 存在意义：release 镜像的地址来自 EEPROM 记录（RELEASE_ADDRESS_OFFSET），
 * 一旦那条记录没被正确写入，电调会用一个非法地址出现在总线上 —— 表现是
 * 「收得到 CTRL、会解锁，但永远不回 TEL、也不回 PARAM_RSP」，因为
 * escbus_build_tel() 对 1..6 之外的地址直接拒绝。诊断镜像用它把地址固定下来，
 * 再通过参数通道读回 EEPROM 里真正存了什么。
 */
#ifndef ESC_BUS_FORCE_NODE_ADDRESS
#define ESC_BUS_FORCE_NODE_ADDRESS 0
#endif

#ifndef ESC_BUS_FINGERPRINT
#define ESC_BUS_FINGERPRINT 0
#endif

/*
 * ESC_BUS_STARTUP_DUTY_CAP: 0 = 不改；非 0 时把 AM32 的开环启动限幅
 * (startup_max_duty_cycle) 抬到该值。
 *
 * 为什么需要：AM32 在 zero_crosses < 30 期间把 duty 限制在
 * startup_max_duty_cycle（初值 200 = 10%），而台架镜像里负责抬这个值的代码
 * 只在 directAppBenchArm() 里 —— 从 ESC 总线解锁时那条路径根本不会执行，
 * 于是电机被按在 10% 占空比上起不来，反电动势判不出换相，反复 DESYNC。
 * 实测：20% 与 60% 油门得到完全相同的 duty=25。
 */
#ifndef ESC_BUS_STARTUP_DUTY_CAP
#define ESC_BUS_STARTUP_DUTY_CAP 0
#endif

/*
 * ESC_BUS_TEL: 编译进 TEL 回传能力，缺省打开。
 *
 * 功能不再按镜像裁剪：每个镜像都带着 TEL 代码，是否真的发送由飞控在运行时
 * 用 CTRL.poll 决定（poll 命中本节点才回，否则总线会撞车）。这样同一个镜像
 * 可以先把链路跑通、后续再由飞控按需打开遥测，不需要重烧电调。
 *
 * 置 0 只在需要证明“没有发送路径”时使用。
 */
#ifndef ESC_BUS_TEL
#define ESC_BUS_TEL 1
#endif

/*
 * ESC_BUS_TEL_GATE_COUNTS: 只有 zero_crosses 超过这个数才允许回 TEL，
 * 0 = 不设门（始终回）。
 *
 * 实测（2026-12-07，节点 3，台架固定 14.9% 起转）：
 *   飞控不发帧        -> 平滑
 *   发 1 kHz CTRL、不轮询 -> 平滑
 *   发 1 kHz CTRL + 轮询 -> 抖动
 * 也就是说 TEL 那一帧 22 字节 / 484 us 的 UART1 TX DMA，每 6 ms 一次就能把
 * 换相时序打乱。起转阶段本来也不需要 20 Hz 遥测，所以闭环建立前不回 TEL。
 */
#ifndef ESC_BUS_TEL_GATE_COUNTS
#define ESC_BUS_TEL_GATE_COUNTS 200
#endif

/*
 * ESC_BUS_TEL_GATE_SLOW_TICKS: 被遥测门挡住时，每多少个 TEL 尝试放行一帧。
 * 默认 160 ≈ 每秒一帧（每节点约 166 次/秒的轮询机会），够看清内部状态，
 * 又不至于像 6 ms 一帧那样打乱换相。
 */
#ifndef ESC_BUS_TEL_GATE_SLOW_TICKS
#define ESC_BUS_TEL_GATE_SLOW_TICKS 160
#endif
#if ESC_BUS_ENABLED
#if ESC_BUS_NODE_ADDRESS < 1 || ESC_BUS_NODE_ADDRESS > 6
#error "ESC_BUS_NODE_ADDRESS must be 1..6 (see docs/ESC_BUS_PROTOCOL.md section 3.3)"
#endif
#endif

/*
 * 链路超时：多少个 20 kHz 主环 tick 没有收到合法 CTRL 就判失联。
 * 100 ms = 2000 tick。飞控以 1 kHz 发 CTRL，所以这是 100 个超帧的容限，
 * 足以跨过一次 PARAM SAVE 的 4~6 ms CPU 停顿（文档 §5.4）。
 */
#ifndef ESC_BUS_TIMEOUT_TICKS
#define ESC_BUS_TIMEOUT_TICKS		(LOOP_FREQUENCY_HZ / 10)
#endif

#endif /* AI8051U_DIRECT_APP */

/* STM32 的软件复位在 AI8051U 上没有等价物。原定义是 `while (1)`，那在 STC 上
 * 是死锁而不是复位：CPU 卡在主循环、电桥被 allOff() 关掉，但 20 kHz 中断还在
 * 跑——现象是「LED 正常闪、有启动音、电机永远不转」，看着像硬件故障。
 *
 * main.c 里那三处调用已经换成 directAppSafeIdleLoop()，见那里的注释。
 * 这里保留 `while (1)` 只是为了让任何遗漏的调用仍然安全（不驱动电机）。 */
#define NVIC_SystemReset()	while (1)


#define PID_LOOP_DIVIDER (LOOP_FREQUENCY_HZ / 1000)


#endif /* INC_TARGET_H_ */
