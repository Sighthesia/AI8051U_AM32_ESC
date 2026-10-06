/*
 * targets.h —— 本工程的硬件常量（引脚 / 时钟 / 标度 / 换算）
 *
 * 硬件唯一权威：docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel
 * 上游蓝本  ：docs/ref/AM32/Inc/targets.h
 * 参考实现  ：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Inc/targets.h
 *
 * 归属：代理 A（硬件层）。
 */
#ifndef INC_TARGET_H_
#define INC_TARGET_H_

#include "main.h"   /* 需要 sbit 的 P0/P1/... 与 GPIO_ModePin_x */

/* 镜像 profile —— **必须紧跟在 main.h 之后、任何 `#ifndef` 兜底块之前**。
 *
 * ⚠⚠ 顺序是硬性的，不是风格问题：本文件里所有 profile 相关开关都写成
 *   `#ifndef X / #define X <兜底值> / #endif`。profile 头在前面已经把
 *   X 定义掉了，这些 `#ifndef` 因此**永远不生效**（它们现在的作用只是
 *   「不依赖 profile 头时的最后默认值」）。顺序反过来 = profile 被兜底值
 *   静默覆盖，那正是这个文件要消灭的那类静默错误。
 *
 * 开关的实际取值来自 app/Inc/esc_image_profile.h；本文件只消费，不再定义。 */
#include "esc_image_profile.h"

#ifndef USE_MAKE
#define AM32REF_8051U
#endif

#ifdef AM32REF_8051U

#define STC
#define MCU_STC
#define MCU_8051U          1

#define FILE_NAME          "AM32REF_8051U"
#define FIRMWARE_NAME      "AI8051-REF "

/* ------------------------------------------------------------------ *
 * 时钟
 *
 * 网表上有 40MHz 晶振（X1 -> U1.15/U1.16 的 XTALO/XTALI，带 C29/C30），
 * 所以默认走它：
 *     XOSCCR = 0xC0  (ENXOSC=1, XITYPE=1 晶体, GAIN=1, XCFILTER=00 -> 48~24M)
 *     CLKSEL = 0x01  (MCKSEL=01 -> 外部高速晶振)
 *     CLKDIV = 0x00  (不分频)
 * 依据：厂商 zf_common_clock.c clock_init() + 手册 §6.6.4。
 *
 * ⚠ AI8051U 的内部 IRC 只有 24M/27M/44M/48M 几档（手册 §6.1），之后只能
 *   整数 CLKDIV，**到不了 40MHz**。所以「40MHz」只有晶振这一条路。
 *
 * ⚠⚠ **没有运行期 fallback，这是刻意的。**
 *   晶振起不来时如果改切 IRC48M，CPU 频率会从 40 变 48（+20%），而
 *   PWM ARR、换相计时器分频、延时系数、UART 波特率**全是编译期按
 *   CPU_FREQUENCY_MHZ 算死的**。带着错误的时基去驱动三相桥 =
 *   换相时刻错 20%，是炸机而不是「降级运行」。
 *   这正是 Icey7122 参考工程栽的坑：它跑 IRC48M 却按 40MHz 算，
 *   波特率实际 600k 而非 500k、20kHz 主循环实跑 24kHz。
 *
 *   所以起振失败时走**故障安全**而不是降级：主频留在复位默认的 IRC、
 *   **功率级永不放行**、P4.1 打故障码。见 board_clock.c 的
 *   escClockFaultBlink()。
 *   症状是「LED 认得的故障闪烁」而不是「电机不转」，两者一眼能分开。
 *
 *   如果手上是块没焊晶振的板子做台架：要**重新编译**成
 *   ESC_CLOCK_SOURCE = ESC_CLOCK_IRC，CPU_FREQUENCY_MHZ 会自动跟着变成 48，
 *   所有时基常数同步正确。运行期切不动，因为常数是编译期的。
 * ------------------------------------------------------------------ */
#define ESC_CLOCK_CRYSTAL  0
#define ESC_CLOCK_IRC      1

#ifndef ESC_CLOCK_SOURCE
#define ESC_CLOCK_SOURCE  ESC_CLOCK_CRYSTAL
#endif

#if ESC_CLOCK_SOURCE == ESC_CLOCK_IRC
/* IRC48M：CLKSEL=0x0C（MCK2SEL=11 + MCKSEL=00），见手册 §6.6.4 */
#  define CPU_FREQUENCY_MHZ  48
#else
#  define CPU_FREQUENCY_MHZ  40
#endif

/* 看门狗分频。手册 §8：溢出时间 = 12 * 32768 * 2 * (PS+1) / SYSclk。
 *
 * ⚠⚠ 这里原来的注释写「PS=4 → 约 314ms」是**算错的**（少乘了一次 2）：
 *   PS=4 → 12*32768*2*5/40e6 = **98.3ms**，不是 314ms。
 *   实测后果：固件每 ≈533ms 重启一次，且**调试口一条 RST 诊断行都打不出来**
 *   —— 说明复位不来自 NVIC_SystemReset() 的两条判据，而是**看门狗在
 *   playStartupTune() 的 600ms 关中断窗口里溢出**。
 *
 * 必须覆盖的最长不可喂狗窗口（这些函数首行就是 __disable_irq()，
 * 期间只有 delayMillis() 内部的喂狗，而它的实际喂狗间隔是
 * delayMicros(1000) 的真实耗时，不是标称的 1ms）：
 *   · playStartupTune()  3 × delayMillis(200) = 600ms  ← 最长
 *   · playInputTune()    3 × delayMillis(100) = 300ms
 *   · 解锁播音           cell_count 次 × 400ms
 *
 * 取 PS=7（最大值）→ 12*32768*2*8/40e6 = **157.3ms**。仍小于 600ms 的 tune
 * 窗口，所以**光靠改分频救不了**；真正的修法是让 delayMicros 在长延时里
 * 也能周期性喂狗（见 functions.c）。分频取 7 是为了让「单次 delayMicros
 * 超过超时」的边界尽量宽，为那个修法留出余量。 */
#ifndef ESC_WATCHDOG_ENABLE
#define ESC_WATCHDOG_ENABLE 1
#endif
#ifndef ESC_WATCHDOG_PS
#define ESC_WATCHDOG_PS     7       /* 0..7，见 WDT_CONTR[2:0]；7 → 157ms */
#endif

/* ------------------------------------------------------------------ *
 * PWM
 *
 * DEAD_TIME 直接是 PWMA->DTR 的 DTG[7:0]（手册 §27.9.35）：
 *   DTG[7:5] = 000 → 死区 = DTG[7:0] * tCK_PSC
 * PSCR = 0 时 tCK_PSC = 1/40MHz = 25ns，所以 35 → 875ns。
 * DRV8320 六路模式栅极驱动的死区要求在几百 ns 量级，875ns 保守安全。
 * 代价：24kHz 下每周期两次沿各吃掉 875ns，占空比上限少 4.2%。
 * ------------------------------------------------------------------ */
#define DEAD_TIME          35

#define PWM_CLOCK_MHZ      CPU_FREQUENCY_MHZ
#define PWM_FREQUNCY_HZ    24000UL
/* ⚠ 全程 32 位。C251 的 int 是 16 位，`40 * 1000000` 不带 UL 会在 16 位里
 *   回绕成 23040，/24000 得 0、-1 得 65535，于是 ARR=65535、PWM 掉到 610Hz。
 *   （旧移植就在这里翻过车，见 .specs 设计书 §2.2） */
#define PWM_AUTORELOAD     ((uint32_t)(PWM_CLOCK_MHZ * 1000000UL / PWM_FREQUNCY_HZ) - 1UL)

/* AM32 的占空比刻度是「ARR 个计数」，duty_cycle_maximum 会被 main.c 改成
 * TIMER1_MAX_ARR - 50，所以 ARR 只有 1665 是正常的（上游 CH32V203 也只有 1999）。
 * 凡是拿 0..2000 当「百分比×10」的常量（如 minimum_duty_cycle、startup_power）
 * 都会在上游 loadEEpromSettings() 里被换算，AM32 移植层负责对齐。 */
#define NOMINAL_PWM        24000UL
#define TIM1_AUTORELOAD    ((uint16_t)((CPU_FREQUENCY_MHZ * 1000000UL / NOMINAL_PWM) - 1UL))
#define TIMER1_MAX_ARR     TIM1_AUTORELOAD

/* 20kHz 主循环（C251 上没有 SysTick，用 TMR4） */
#define LOOP_FREQUENCY_HZ  20000UL
#define PID_LOOP_DIVIDER   (LOOP_FREQUENCY_HZ / 1000UL)

/* ------------------------------------------------------------------ *
 * 采样标度（设计书 §1.2，本板唯一正确的换算）
 *
 *   母线：R5 = 33k 上 / R6 = 4.7k 下 → Vbat/Vpin = 37.7/4.7 = 8.021
 *         VOLTAGE_DIVIDER = 80
 *   电流：INA180A2（增益 50 V/V）× R4 = 1mΩ → 50 mV/A
 *         MILLIVOLT_PER_AMP = 50
 *   ADC 基准：本板 VCC = 5V，**不是上游的 3.3V**
 *         ADC_MILLIVOLT_REF = 5000
 *
 * ⚠ VOLTAGE_DIVIDER = **分压比 × 10**，不是 × 100。反证链：
 *   上游 main.c:386  `uint16_t VOLTAGE_DIVIDER = TARGET_VOLTAGE_DIVIDER;`
 *                    注释原文 "100k upper and 10k lower resistor in divider"
 *   100k:10k 的分压比是 11，而上游各 target 填的是 110。
 *   推导：公式 (Src/main.c:2173) 要的结果单位是 0.01V
 *        battery_voltage = (raw*VREF/4095 * VOLTAGE_DIVIDER) / 100
 *        raw*VREF/4095 是引脚 mV，/10 才是 0.01V，
 *        所以 VOLTAGE_DIVIDER/100 = 分压比/10 → VOLTAGE_DIVIDER = 10×分压比。
 *
 *   填成 802 的后果不是「读数偏大」而是**保护被静默关掉**：
 *     6S 25.2V 读成 25196（0.01V，即 251.96V）
 *     → cell_count = 25196/370 = 68，解锁音调要响 68 次
 *     → 且 68 × 300 = 20400 < 25196 恒不成立
 *     → 低压保护条件永远为假
 *   自检：6S 25.2V → Vpin = 25.2×4.7/37.7 = 3.1417V
 *        → raw = 3.1417/5.0×4095 = 2573
 *        → 2573×5000/4095×80/100 = 2513（0.01V）= 25.13V ✓
 * ------------------------------------------------------------------ */
#define VOLTAGE_DIVIDER      80
#define TARGET_VOLTAGE_DIVIDER 80
#define MILLIVOLT_PER_AMP    50
#define CURRENT_OFFSET       2
#define ADC_MILLIVOLT_REF    5000UL

/* 6S 25.2V → battery_voltage = 2520（0.01V）→ cell_count = 2520/370 = 6 */
#ifndef TARGET_STALL_PROTECTION_INTERVAL
#define TARGET_STALL_PROTECTION_INTERVAL 9000
#endif
#define TARGET_MIN_BEMF_COUNTS 2
#define POLLING_MODE_THRESHOLD  2000

#define SINE_DIVIDER        2
#define RAMP_SPEED_STARTUP  2
#define RAMP_SPEED_LOW_RPM  6
#define RAMP_SPEED_HIGH_RPM 16
#define DSHOT_PRIORITY_THRESHOLD 70

/* 本板无 DShot/PPM 输入脚，也无 NTC —— 网表确认。
 * 节流唯一来源是控制串口（见 uart.h），USE_ADC_INPUT 路径由 AM32 移植层启用。 */
#define USE_ADC
#define USE_SERIAL_TELEMETRY
#define USE_INTERNAL_AMP

/* ------------------------------------------------------------------ *
 * 控制总线（网表：CTRL_RX = U1.3 = P1.6；CTRL_TX = U1.4 = P1.7）
 *
 * UART1 重映射表在 **P_SW1**（A2H）的 S1_S[1:0]（手册 §3.1.1）：
 *     00 → P3.0/P3.1   01 → P3.6/P3.7   10 → P1.6/P1.7   11 → P4.3/P4.4
 * S1_S = 0b10。
 *
 * ⚠ 设计书 §4.5 写的是「P_SW2 的 S1_S 字段」，那是错的：P_SW2（BAH）只有
 *   CMPO_S / S4_S / S3_S / S2_S，没有 S1_S。app/Src/main.c 阶段 0 骨架里的
 *   `P_SW2 &= ~0x04; P_SW2 |= 0x08;` 实际动的是 S4_S 和 CMPO_S，
 *   UART1 一直留在默认的 P3.0/P3.1 —— 换 agent 时留意。
 *
 * ⚠ 不用 UART4：手册 §3.1.2，S4_S 只有 P0.2/P0.3 与 P5.2/P5.3 两组，
 *   而 P0.2/P0.3 是本工程的 B 相栅极驱动，占用冲突。
 *
 * 两颗 MCU 并挂同一条总线：RX 直接并联（各串 100Ω R1），
 * TX 各串 33Ω R2 + BAT54 D1 二极管或。固件不做总线仲裁。
 * ------------------------------------------------------------------ */
#define BAUD_RATE           115200UL

/* ------------------------------------------------------------------ *
 * 三相互补 PWM 栅极输出（网表：AIN_H_1 = U1.40 = P0.0 … CIN_L_1 = U1.35 = P0.5）
 *
 * 手册 §27.9.1：PWMA_PS 的 C1PS/C2PS/C3PS = 01 分别选中
 *   CH1 → P0.0/P0.1、CH2 → P0.2/P0.3、CH3 → P0.4/P0.5
 * 于是 PWMA_PS = 0x55 正好是本工程的六路栅极驱动。
 * ------------------------------------------------------------------ */
#define PHASE_A_GPIO_HIGH         P00
#define PHASE_A_GPIO_PORT_HIGH    P0
#define PHASE_A_MODE_GPIO_HIGH    GPIO_ModePin_0
#define PHASE_A_GPIO_LOW          P01
#define PHASE_A_GPIO_PORT_LOW     P0
#define PHASE_A_MODE_GPIO_LOW     GPIO_ModePin_1

#define PHASE_B_GPIO_HIGH         P02
#define PHASE_B_GPIO_PORT_HIGH    P0
#define PHASE_B_MODE_GPIO_HIGH    GPIO_ModePin_2
#define PHASE_B_GPIO_LOW          P03
#define PHASE_B_GPIO_PORT_LOW     P0
#define PHASE_B_MODE_GPIO_LOW     GPIO_ModePin_3

#define PHASE_C_GPIO_HIGH         P04
#define PHASE_C_GPIO_PORT_HIGH    P0
#define PHASE_C_MODE_GPIO_HIGH    GPIO_ModePin_4
#define PHASE_C_GPIO_LOW          P05
#define PHASE_C_GPIO_PORT_LOW     P0
#define PHASE_C_MODE_GPIO_LOW     GPIO_ModePin_5

/* ------------------------------------------------------------------ *
 * BEMF 比较器（网表：A_BMEF_1 = U1.32 = P4.6、B_BMEF_1 = U1.25 = P5.1、
 *   C_BMEF_1 = U1.24 = P5.0、虚拟中点 V_NEUTRAL_1 = U1.30 = P4.5）
 *
 * CMPPS[1:0]（手册 §19.3.3）：00 = P4.6、01 = P5.0、10 = P5.1、11 = ADCIN。
 * 负端用 CMPNS = 0。
 * ⚠ 待上板核对（硬件项）：手册 §19 的「特别说明」写 LQFP48/LQFP44 没有 P4.4，
 *   「所以比较器的负端只能选择内部 1.19V 参考电压」；但同一节寄存器表又写
 *   CMPNS = 0 → P4.4，而块图里的负端多路选择画的是 P4.4 / 内部 REFV。
 *   Icey7122 在同类硬件上跑通了 BEMF，其 README 明确写
 *   「CC_BEMF connect to P45/P44 (Note that for this mcu, P45 and P44 are the
 *   same pins)」，即本芯片 P4.4 与 P4.5 共用同一 pad。
 *   本工程照 Icey 取 CMPNS = 0（读 P4.5 = 网表的 V_NEUTRAL）。
 *   上板第一件事：量 P4.5 上的虚拟中点电压，确认比较器在转时能产生过零中断。
 * ------------------------------------------------------------------ */
#define PHASE_A_COMP        COMP_P46   /* 0x00 */
#define PHASE_B_COMP        COMP_P51   /* 0x02 */
#define PHASE_C_COMP        COMP_P50   /* 0x01 */
#define PHASE_NEU_COMP_COMP PINIPL      /* 占位：虚拟中点固定接比较器负端 */
#define COMP_P46            0x00
#define COMP_P50            0x01
#define COMP_P51            0x02

/* 比较器输出的外部脚：网表 CMP_O_1 = U1.31 = P4.1 → LED1。
 * 手册 §19.2：CMPO_S = 1 → 输出到 P4.1。 */
#define CMP_OUTPUT_PIN      P41
#define CMP_OUTPUT_PORT     P4
#define CMP_OUTPUT_MODE_PIN GPIO_ModePin_1

/* BEMF 输入脚（高阻 + 关数字输入，手册 §19 的模拟输入要求） */
#define PHASE_A_BEMF_PIN    P46
#define PHASE_C_BEMF_PIN    P50
#define PHASE_B_BEMF_PIN    P51
#define PHASE_NEU_BEMF_PIN  P45

/* ------------------------------------------------------------------ *
 * ADC 通道（网表：ADC_I_1 = U1.34 = P0.6；ADC_VBUS_1 = U1.43 = P1.0）
 *
 * 手册 §21.1.1 的 ADC_CHS[3:0] 表：P0.6 = 1110 = 0x0E，P1.0 = 0000 = 0x00。
 * 厂商枚举 zf_driver_adc.h 的 ADC_CH14_P06 / ADC_CH0_P10 与之一致。
 *
 * ⚠ 本工程不用 DMA。Icey 用 DMA_ADC_CFG2 = 0x0D 让 DMA 扫 64 次再只取
 *   最后一组样本（adc.c:42-43），在 40MHz 上是纯浪费；只有 2 个通道，
 *   用 ADC_EPWMT + ADC 中断（向量 5）轮换通道即可，每通道 12kHz。
 * ------------------------------------------------------------------ */
#define CURRENT_ADC_CHANNEL  0x0EU     /* P0.6 = ADC14 */
#define CURRENT_ADC_PIN      2U        /* 扫描轮换序号（1 基），仅文档意义 */
#define CURRENT_ADC_PORT     P0
#define CURRENT_ADC_MODE_PIN GPIO_ModePin_6

#define VOLTAGE_ADC_CHANNEL  0x00U     /* P1.0 = ADC0  */
#define VOLTAGE_ADC_PIN      1U
#define VOLTAGE_ADC_PORT     P1
#define VOLTAGE_ADC_MODE_PIN GPIO_ModePin_0

/* ------------------------------------------------------------------ *
 * 栅极驱动硬保护（网表：ENABLE_1 = U1.12 = P3.5；nFAULT_1 = U1.10 = P3.3）
 *
 * ⚠ ENABLE_1 经 **R17（10k）下拉到 GND**（网表：R17.1 在 GND 网络、
 *   R17.2 在 ENABLE_1），DRV8320 的 EN 是高有效。
 *   ⇒ 复位瞬间硬件已经把驱动器拉住了，**不依赖固件**，不需要返工加下拉。
 *   固件的义务是把这段窗口压到最短：复位后 P3.5 是准双向口（内部弱上拉
 *   = 高），靠 R17 拉低，所以 initCorePeripherals() 第一条语句就是
 *   driverDisable()，且 configSystemClock() 故意不去碰 P3M0/P3M1，
 *   避免把 P3.5 又变回弱上拉态。
 * ------------------------------------------------------------------ */
#define DRIVER_ENABLE_PIN       P35
#define DRIVER_ENABLE_PORT      P3
#define DRIVER_ENABLE_MODE_PIN  GPIO_ModePin_5
/* 1 = 释放驱动器；0 = 关断。DRV8320 EN 高有效。 */
#define DRIVER_ENABLE_ACTIVE    1
/* 1 = ENABLE 输出为 1；0 = 输出为 0。 */
#define DRIVER_ENABLE_LEVEL     1

#define DRIVER_FAULT_PIN        P33
#define DRIVER_FAULT_PORT       P3
#define DRIVER_FAULT_MODE_PIN   GPIO_ModePin_3
/* nFAULT 低有效：读到 0 = 有故障。 */
#define DRIVER_FAULT_ACTIVE     0

/* ------------------------------------------------------------------ *
 * 上电阶段信标（bring-up LED）
 *
 * 为什么需要：板上唯一的指示灯 LED1 接的是**比较器输出** P4.1
 * （网表：LED1.1 阴极→P4.1，LED1.2 阳极→R25→GND，**低电平点亮**）。
 * 它不是心跳灯：
 *   - 固件没跑（复位态）→ P4.1 准双向弱上拉 → 弱高 → 灭
 *   - 固件在跑、静止    → 比较器输出高 → 灭
 *   - 固件在跑、静止    → 比较器输出低 → 亮
 * 「灭」同时兼容前两种，**LED 无法回答「固件到底跑没跑」**。
 *
 * 而且「闪得太快看不见」和「压根没跑」在 LED 上长得一模一样 —— 第一版
 * 信标就因为标定错了两个数量级（四个阶段全程 0.3ms）被误判成后者。
 *
 * 打开这个开关后：
 *   P4.1（LED） = 开机阶段信标（比较器被推迟初始化）
 *   P3.1        = 同样的阶段节奏，给示波器看
 *   P3.0        = 主循环存活心跳，main() 反复翻转 → 干净方波
 * 打完信标再把 P4.1 交还比较器，恢复正常语义。出厂固件保持 0。
 *
 * 读法：数开机时的短闪次数（看 LED 或用示波器看 P3.1 都行）
 *   1 闪  = main() 进去了（复位向量、启动代码、时钟全对）
 *   2 闪  = initCorePeripherals 完成（晶振起振 + 定时器/PWM/ADC/UART 就绪）
 *   3 闪  = 参数载入完成 + 控制总线自检报告已发出
 *   4 闪  = 进入主循环（中断全开、ESC 控制逻辑开始跑）
 *   之后 P4.1 交还比较器变成静态亮/灭（正常），P3.0 开始出方波
 *
 * **一个短闪都没有 = 固件根本没跑起来**（没烧进去 / 卡在 USB 下载模式 /
 * 复位向量不对）。这时候串口自检报告也没用，因为压根没跑到那一步。
 *
 * ⚠⚠ 本模式下**必须把 U4/U8 上的 USB 转串口线拔掉再上电**：P3.0 是 ISP
 *   的 RX 脚，转串口芯片的 TX 也在驱动它，本工程把 P3.0 配成推挽输出，
 *   两个输出顶在一起会打架。出厂固件（=0）不碰这两个脚。
 * ------------------------------------------------------------------ */
#define HEARTBEAT_PORT      P3
#define HEARTBEAT_LIVE_PIN  P30     /* 主循环存活心跳，示波器看这个 */
#define HEARTBEAT_STAGE_PIN P31     /* 开机阶段信标 */

/* 下面的每一个 `#ifndef X / #define X <值> / #endif` 都是**兼容兜底**，
 * 不是定义点。真正的定义点在 app/Inc/esc_image_profile.h，而那个头文件
 * 在本文件第 14 行就 include 了，所以这些块**永远不生效**。
 *
 * 为什么故意留着不删：
 *   1. 不依赖 profile 头单独 include targets.h 时仍有一组确定的默认值。
 *
 * ⚠ 2026-10-06：这些兜底块的**字面文本不再被任何检查脚本锁定**。
 *   tools/verify-esc-build-contract.py 曾经要求其中三个是 1
 *   （ESC_DEBUG_UART_ENABLE / ESC_RESET_DIAG_ENABLE / ESC_BOOT_TRACE），
 *   而 production 档的**实际生效值**是 0 —— 一条与出厂固件矛盾的门禁，
 *   只能让正确的清理改动失败。那条断言已改为经 profile 头求值后核对
 *   production 的生效值（见 tools/verify-esc-build-contract.py 的
 *   PRODUCTION_SWITCHES_OFF 与 --selftest）。
 *   「这里会不会偷偷盖掉 profile」这条真正的风险由
 *   tools/verify-image-profile.py 的 check_targets_unguarded 负责：
 *   下面每个开关都必须待在 `#ifndef <同名>` 里，否则报未受保护。
 *
 * ⚠ 改任何一个开关都去改 profile 头，不要改这里。改了这里不会有任何效果，
 *   而检查脚本仍然会「通过」—— 那是这类兜底块最危险的性质。 */
#ifndef ESC_BRINGUP_LED
#define ESC_BRINGUP_LED  0
#endif

/* 调试控制台：走**控制总线 UART1 的 P1.6 RX / P1.7 TX**，115200 8N1。
 *
 * ⚠ 2026-10-03：从 P3.0/P3.1 的软件 UART（19200）迁到硬件 UART1。
 *   迁移理由是硬性的：手册 §13.3 查询次序表 + §13.4.3 优先级寄存器给出
 *     PX4/PX4H = IP2^4/IP2H^4  → 属于 **INT4**，不是 Timer4
 *     PS3/PS3H = IP3^0/IP3H^0  → 属于 **UART3**，不是 Timer3
 *     PS4/PS4H = IP3^1/IP3H^1  → 属于 **UART4**，不是 Timer4
 *     **Timer3 / Timer4 / INT2 / INT3 / Timer2 没有优先级位，硬件固定 0 级**
 *   于是软件 UART 的 INT4（起始边沿）与 TMR3（位采样）**都固定 0 级**，
 *   与同样固定 0 级的 TMR4（20kHz 循环，占每 50µs 中的 27~55µs）**彼此
 *   无法抢占**：起始边沿最多被压掉一整个 ISR 时长，而起始位只有 52µs。
 *   **TMR3 的饥饿没有任何寄存器位能修**，软件 UART 结构上不可用。
 *
 * ⚠ 与飞控 KISS 帧**同线同波特率**（都是 BAUD_RATE = 115200）。两者靠字符集
 *   不相交分流：KISS 帧头恒为 0x0F（ASCII 的 SI 控制字符，主机命令行里
 *   不会出现），控制台命令全是 0x20..0x7E。分流点见 app/Src/esc_serial.c 的
 *   escSerialPoll()。代价：控制台发信标/应答时那段 REN 回环抑制窗口里会丢
 *   KISS 帧（一条 37 字符信标 @115200 ≈ 3.2ms ≈ 4 帧）。
 *
 * ⚠ P3.0/P3.1 现在**完全交还给 ISP**（U4/U8 的 BSL 口），固件不再把它们配成
 *   输出。USB-UART 接 CN3（P1.6/P1.7 那一侧）而不是接 U4/U8。
 */
#ifndef ESC_DEBUG_UART_ENABLE
#define ESC_DEBUG_UART_ENABLE  1      /* 兼容兜底，**不是定义点** */
#endif

/* ESC_DEBUG_UART_ENABLE 使用 P1.6/P1.7，ESC_BRINGUP_LED 使用 P3.0/P3.1；
 * 两者现在可以同时开启。旧版调试 UART 曾占用 P3.0/P3.1，那个互斥约束
 * 随 UART 迁移到 P1 后已经失效。
 *
 * ⚠ **production 档这一项是 0**（见 profile 头）：装机固件不带应答式控制台。
 *   service / bench / full-bringup 档才是 1，所以 `@1 ping` 那套台架流程
 *   现在需要显式构建 service 镜像，见 tools/build-profile.sh。 */

/* 只允许专用 bench 镜像打开固定占空比测试；默认安全镜像始终为 0。 */
#ifndef ESC_MOTOR_TEST_ENABLE
#define ESC_MOTOR_TEST_ENABLE  0      /* 兼容兜底，**不是定义点** */
#endif

/* 硬件 UART1 归位 P3.0/P3.1 的最小串口自检镜像。
 * 1 = 整个 main() 在 initAfterJump() 之后就地跑 uartBringupRun()，
 *     **不初始化任何电机外设**、不收 KISS 油门帧，只验串口收发。
 * 用来把软件 UART 的 TMR3/INT4/TM3PS 扩展 SFR/中断优先级全部排除掉。
 *
 * ⚠ 这个镜像把 UART1 用 S1_S = 0b00 挪到原生 P3.0/P3.1，与正常固件的
 *   uart.c（S1_S = 0b10 → P1.6/P1.7）**直接冲突**，所以它必须与
 *   ESC_DEBUG_UART_ENABLE / ESC_BRINGUP_LED 互斥。它**不删**：
 *   它是「P3.0/P3.1 上的 UART1 通路本身是好的」这条历史证据，
 *   而且它和默认镜像的差别只有「引脚切换 + 全轮询」，是排查
 *   P1.6/P1.7 那侧问题时唯一的对照组。 */
#ifndef ESC_UART_BRINGUP
#define ESC_UART_BRINGUP  0            /* 兼容兜底，**不是定义点** */
#endif

/* UART1 bring-up pin selector: 0 = P3.0/P3.1, 1 = P1.6/P1.7. */
#ifndef ESC_UART_BRINGUP_P1
#define ESC_UART_BRINGUP_P1  0         /* 兼容兜底，**不是定义点** */
#endif

#if ESC_UART_BRINGUP && !ESC_UART_BRINGUP_P1 && (ESC_DEBUG_UART_ENABLE || ESC_BRINGUP_LED)
#error "ESC_UART_BRINGUP owns P3.0/P3.1 as a hardware UART; turn the other two off"
#endif

#if ESC_UART_BRINGUP_P1 && !ESC_UART_BRINGUP
#error "ESC_UART_BRINGUP_P1 requires ESC_UART_BRINGUP"
#endif

/* Raw UART receive acknowledgement diagnostic. When enabled, the main loop
 * answers every received byte with fixed `RX\r\n`, bypassing KISS, ASCII
 * demux, node addressing, and the debug console parser. */
#ifndef ESC_UART_RAW_RX_ACK
#define ESC_UART_RAW_RX_ACK  0         /* 兼容兜底，**不是定义点** */
#endif

/* LED/P3.1 UART receive probe. Only meaningful for the P1.6/P1.7 bring-up
 * image, where P3.0/P3.1 are free diagnostic outputs. */
#ifndef ESC_UART_RX_PROBE
#define ESC_UART_RX_PROBE  0           /* 兼容兜底，**不是定义点** */
#endif

#if ESC_UART_RX_PROBE && (!ESC_UART_BRINGUP_P1 || !ESC_BRINGUP_LED)
#error "ESC_UART_RX_PROBE requires the P1 UART bring-up image with ESC_BRINGUP_LED"
#endif

/* 软件 UART（TMR3 + INT4）二分定位镜像的历史遗留开关，两级：
 *
 *   ⚠⚠ 2026-10-03：**软件 UART 已经不存在了。**
 *   调试控制台已迁到硬件 UART1（P1.6/P1.7，115200），debug_uart.c 里的
 *   INT4 + TMR3 位采样通路全部删除 —— 因为手册说得很清楚：Timer3 没有
 *   优先级位（PS3/PS3H 是 UART3 的），INT4 与 TMR4 同为硬件固定 0 级，
 *   起始边沿会被 20kHz 循环压掉超过一个起始位，**无寄存器位可修**。
 *
 *   保留这个开关只是为了让 tools/build-softtest.sh 仍能构建出一个
 *   「UART1 落在 P3.0/P3.1 + 全轮询」的镜像。它现在的行为与
 *   ESC_UART_BRINGUP 镜像基本一致，只是多了完整外设初始化（级别 2）。
 *
 *   1 = 最小环境，不初始化任何电机外设、不开 20kHz 循环、不开看门狗。
 *   2 = 加上完整外设初始化（initCorePeripherals() + enableCorePeripherals()），
 *       但仍然只跑串口轮询循环、**不进 AM32 电机主循环**。
 */
#ifndef ESC_UART_SOFT_TEST
#define ESC_UART_SOFT_TEST  0         /* 兼容兜底，**不是定义点** */
#endif

#if ESC_UART_SOFT_TEST && (ESC_BRINGUP_LED || ESC_UART_BRINGUP)
#error "ESC_UART_SOFT_TEST uses P3.0/P3.1 as a hardware UART; turn the other two off"
#endif

/* 上电是否允许固件拉高 ENABLE。
 * 0 = 保持关断，只能由调试器/命令行显式 driverEnable()；
 * 1 = initCorePeripherals() 末尾在确认 nFAULT 为高后自动使能。
 *
 * ⚠⚠ **profile 头里有编译期硬约束：任何 profile 都不许把它置 1。**
 *   功率级的每一次使能都必须来自运行期的显式调用。原因很直接：这是一块
 *   双路电调，上电即使能意味着没上桨的板子一通电就转。 */
#ifndef ESC_POWER_STAGE_ENABLE
#define ESC_POWER_STAGE_ENABLE  0      /* 兼容兜底，**不是定义点** */
#endif

/* 节点地址（1 = 电机 A 路，2 = 电机 B 路）。
 * 实际取值来自 app/target/{A,B}/esc_node.h，由 `.uvproj` 各 target 的
 * `<IncludePath>` 首项选中 —— C251 命令行不接受 -D 形式的宏定义。 */
#include "esc_node.h"
#if ESC_NODE_ADDRESS != 1 && ESC_NODE_ADDRESS != 2
#error "ESC_NODE_ADDRESS must be 1 or 2"
#endif

/* ------------------------------------------------------------------ *
 * 应用地址
 * 无 bootloader：STC-ISP 直接把 app 烧到 0xFF0000，向量表也在
 * 0xFF0000（uvproj 的 INTVECTOR(0x0000) 与 ReserveString 0xFF0003-0xFF1003）。
 * ------------------------------------------------------------------ */
#define APPLICATION_ADDRESS  (uint32_t)0xFF0000UL
#define EEPROM_START_ADD     (uint32_t)0xFFF800UL

/* ------------------------------------------------------------------ *
 * NVIC_SystemReset()
 *
 * ⚠⚠ 原来是 `while (1)`，而 **STC 根本没有 NVIC**（那是 ARM 的名字），
 * 参考工程 Icey 那边也是同一句 `while (1)`
 * （docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Inc/targets.h:148）。
 * 那不是一个「兜底」，那是一条**死路**：
 *
 *   上游在「信号超时 / 失步 / 拒绝启动」时调它，语义是「复位 ESC 让它重新
 *   握手」。`while (1)` 把它变成永久挂死 —— CPU 停在原地，但 20kHz 中断
 *   还在跑，电机虽然已被 allOff() 关断，**调试口也从此不再有任何输出**。
 *   台架上无飞控帧时必然触发（signaltimeout 一直涨），于是表现为
 *   「串口说两秒然后彻底安静」，很容易被误判成串口坏了或固件挂了。
 *
 * 现在用 STC 真正的软件复位：置 IAP_CONTR.SWRST（bit5）。
 * SWBS（bit6）保持 0 = 复位后从**用户程序**启动，不是回 ISP 下载模式 ——
 * 这点必须确认，写成 0x60 就变成复位进下载模式了。
 * ------------------------------------------------------------------ */
extern void escSoftwareReset(void);
#define NVIC_SystemReset()    escSoftwareReset()

/* 复位诊断（ESC_RESET_DIAG_ENABLE）：
 *   1. 每次触发软件复位前把 `reason / st / armed / cell / vin / tenk`
 *      **记进 RAM 的绝对地址区**，主机用 `@1 status` 的 `rst=` 字段问。
 *      见 app/Src/main.c 的 escResetDiagDump()。
 *   2. ⚠ 2026-10-04：启动横幅后那一行 `RSTCAUSE wdt=<0|1>` **也删了** ——
 *      它同样是每次上电无条件发出去的单向输出，两颗 MCU 会叠加。
 *      复位原因改由 `@1 ping` 的 `rst=` / `boot=` 字段回答。
 *
 * ⚠ 开关保留，语义从「控制输出」改成「控制记录到 RAM」。
 *   关掉时 escResetDiagDump() 展开成 `((void)(reason))`，escResetDiagGet()
 *   永远返回「没有记录」，`status` 就打 `rst=0`。 */
#ifndef ESC_RESET_DIAG_ENABLE
#define ESC_RESET_DIAG_ENABLE  1       /* 兼容兜底，**不是定义点** */
#endif

/* ------------------------------------------------------------------ *
 * 启动轨迹标记（ESC_BOOT_TRACE）
 *
 * 每完成一个启动步骤就记一个单字符，主机用 `@1 status` 的 `trace=` 字段
 * 或 `@1 report` 来问，得到的就是一串「走到了哪一步」：
 *   1 = initCorePeripherals 完成   2 = enableCorePeripherals 完成
 *   3 = runtimeConfigLoad 完成     4 = loadEEpromSettings 完成
 *   5 = escSerialBootReport 完成   6 = 进入主循环前的参数修正完成
 *   7 = playStartupTune 完成       8 = 主循环第一圈跑完 poll+service
 *
 * 用途：实测「关掉看门狗后只输出一次启动信息、LED 常亮、**没有每秒信标**」
 * 说明主循环根本没在转，即固件卡在启动序列某处。轨迹一次定位到步骤：
 * 停在 5 → escSerialBootReport()；停在 7 → playStartupTune()。
 *
 * ⚠⚠ 2026-10-04：宏从 `debugUartWriteByte()` 改成 `escBootTraceMark()` ——
 *   **记录进 RAM，不再发串口**。CN3 上两颗 MCU 的 RX 并联、TX 经 BAT54 二极管
 *   或，两颗同时吐就叠加成乱码。应答式固件「没收到请求就不发一个字节」。
 *   实现见 app/Src/main.c 的 escBootTraceMark()（绝对地址，理由同
 *   esc_reset_diag_t：C251 的 START251.A51 每次启动都清空 EDATA/XDATA/HDATA）。
 *
 * ⚠ 门控结构（两者都为 1 才记 RAM）保持原样，但**关闭分支已改成
 *   `do { } while (0)`**：原来的 `((void)(ch))` 会让 production 产生 7 条
 *   main.c 的 C138，破坏项目自己的「编译期零告警」基线。改动的理由与代价
 *   见下面 ESC_BOOT_STEP 的注释，以及 app/Inc/esc_image_profile.h 的 5.6。
 * ------------------------------------------------------------------ */
#ifndef ESC_BOOT_TRACE
#define ESC_BOOT_TRACE  1              /* 兼容兜底，**不是定义点** */
#endif

#if ESC_BOOT_TRACE && ESC_DEBUG_UART_ENABLE
#define ESC_BOOT_STEP(ch)    escBootTraceMark((uint8_t)(ch))
#else
/* ⚠ 关闭分支写成 `do { } while (0)` 而不是 `((void)(ch))`。
 *
 *   原因：C251 对 `((void)(<字面量>))` 报 warning C138「expression with
 *   possibly no effect」，7 个 ESC_BOOT_STEP 调用点就是 7 条。
 *   `((void)0)` **不能**消掉它（C251 对 `((void)0);` 照样报 C138），
 *   而 `((void)(x), (void)0)` 会报 error C85「'void' illegal with all
 *   types」（逗号运算符两侧不能都是 void）。只有空语句块是干净的。
 *   于是 production 档能满足项目自己的「编译期零 C 告警」标准。
 *
 *   代价：参数 `ch` **不再被求值、也不再做类型检查**。本工程所有调用点
 *   传的都是字符字面量（'2' … '8'），没有副作用会丢。
 *   ⚠ 如果将来有人改成传一个有副作用的表达式或一个类型不同的变量，
 *     这里会静默接受 —— 那时必须换回「保留求值」的写法。
 *
 *   ⚠ 不要写成空的 `for (;;) { }`：C251 会把循环判成死代码报 C183，
 *     见 board_gpio.c 的 beaconDelay 注释。`while (0)` 的条件是常量，
 *     不存在「死赋值」，所以不触发。 */
#define ESC_BOOT_STEP(ch)    do { } while (0)
#endif

#endif /* AM32REF_8051U */

#ifndef FIRMWARE_NAME
#error "Missing defines for target"
#endif

#endif /* INC_TARGET_H_ */
