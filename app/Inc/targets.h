/*
 * targets.h —— 板级硬件常量与编译开关（阶段 2：安全 HAL）
 *
 * 阶段 1 只钉住骨架可链接的常量；Task 2 在这里补齐时钟、PWM/死区、
 * 看门狗、功率级开关、ENABLE/nFAULT、比较器、ADC 与相脚的完整常量表。
 * 所有权问题（这个头里有什么）见设计书 §4.2。
 *
 * 硬件唯一权威：docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Inc/targets.h
 */
#ifndef INC_TARGETS_H_
#define INC_TARGETS_H_

#include "mcu.h"                 /* P00/P35 等 sbit 引脚名 */
#include "esc_image_profile.h"  /* profile 开关必须先于下面的 #ifndef 兜底 */
#include "esc_node.h"   /* ESC_NODE_ADDRESS：本 target 是节点 1 还是 2 */

#if ESC_NODE_ADDRESS < 1 || ESC_NODE_ADDRESS > 6
#error "ESC_NODE_ADDRESS must be in the range 1..6"
#endif

/* ------------------------------------------------------------------ *
 * 时钟：默认内部 IRC48M（免晶振生产路径）。
 *   IRCDIV = 48M 档，CLKDIV = 0x00（不分频），CLKSEL = 0x0C（内部 IRC）
 * 起振失败不切其它源（时基全是编译期按 CPU_FREQUENCY_MHZ 算死的），
 * 由 board_clock.c 置故障标志、功率级永不放行。有晶振的板子重编译
 * ESC_CLOCK_SOURCE = ESC_CLOCK_CRYSTAL，常数同步跟上（40MHz）。
 * ------------------------------------------------------------------ */
#define ESC_CLOCK_CRYSTAL  0
#define ESC_CLOCK_IRC      1

#ifndef ESC_CLOCK_SOURCE
#define ESC_CLOCK_SOURCE  ESC_CLOCK_IRC
#endif

#if ESC_CLOCK_SOURCE == ESC_CLOCK_IRC
#define CPU_FREQUENCY_MHZ  48UL
#else
#define CPU_FREQUENCY_MHZ  40UL
#endif

/* 看门狗：手册 §8，溢出时间 = 12*32768*2*(PS+1)/SYSclk，
 * PS=7 -> 48MHz 下约 131ms。
 * ⚠ Task 2 默认 0（关闭）：喂狗点在 Task 4 的 AM32 主循环与延时里，
 *   本阶段 skeleton 主循环没有任何喂狗，装上就复位循环。
 *   Task 4 在喂狗路径落地后把默认值翻成 1。 */
/* ⚠⚠ TEMPORARY DIAGNOSTIC ONLY (2026-10-14): keep the full AM32 control loop
 * (20 kHz TMR4) while also compiling the addressed console, so `@1 status` can
 * report armed/running/input on the production path. Must be 0 in any committed
 * image; revert with the rest of the diagnostic edits. */
#ifndef ESC_TMP_PROD_CONSOLE
#define ESC_TMP_PROD_CONSOLE 0
#endif

#ifndef ESC_WATCHDOG_ENABLE
#define ESC_WATCHDOG_ENABLE  1
#endif
#ifndef ESC_WATCHDOG_PS
#define ESC_WATCHDOG_PS      7
#endif

/* 上电是否允许固件自动拉高 ENABLE：恒 0。功率级的每一次使能都必须
 * 来自运行期显式调用（Task 4 的 AM32 arming 路径），见 board_init.c。 */
#ifndef ESC_POWER_STAGE_ENABLE
#define ESC_POWER_STAGE_ENABLE  0
#endif

/* 软件复位就是 targets.h 里 NVIC_SystemReset() 的语义：
 * STC 没有 NVIC，`while (1)` 是 ARM 残留的死路。Task 4 的信号超时/
 * 失步路径调它，语义是「复位重新握手」。真实实现见 board_protection.c。 */
extern void escSoftwareReset(void);
#define NVIC_SystemReset()    escSoftwareReset()

#define ADC_MILLIVOLT_REF  5000UL
#define VOLTAGE_DIVIDER    80U
#define MILLIVOLT_PER_AMP  50U
#define BAUD_RATE          115200UL
#define LOOP_FREQUENCY_HZ  20000UL
#ifndef ESC_DEBUG_UART_ENABLE
#define ESC_DEBUG_UART_ENABLE 0
#endif
#define TARGET_STALL_PROTECTION_INTERVAL 6500U

/* ------------------------------------------------------------------ *
 * PWM：PWMA 三对互补输出落在 P0.0-P0.5（PWMA_PS = 0x55）。
 * DEAD_TIME 直接是 PWMA->DTR 的 DTG[7:0]：DTG[7:5]=000 时
 * 死区 = DTG × tCK_PSC；PSCR=0 时 tCK_PSC=20.83ns，35 -> 729ns。
 * PWM_FREQUNCY_HZ 的拼写沿用参考移植（Icey targets.h:132），
 * 改名会让对照注释失效，故保留。
 * ------------------------------------------------------------------ */
#define PWM_FREQUNCY_HZ    20000UL
#define PWM_CLOCK_MHZ      CPU_FREQUENCY_MHZ
/* ⚠ 全程 32 位：C251 的 int 是 16 位，`48 * 1000000` 不带 UL 会回绕。 */
#define PWM_AUTORELOAD     ((uint32_t)(PWM_CLOCK_MHZ * 1000000UL / PWM_FREQUNCY_HZ) - 1UL)
#define DEAD_TIME          35

/* 三相互补 PWM 栅极输出（AIN_H_1 = P0.0 … CIN_L_1 = P0.5） */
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
 * BEMF 比较器（A_BEMF_1 = P4.6、B_BEMF_1 = P5.1、C_BEMF_1 = P5.0、
 * 虚拟中点 V_NEUTRAL_1 = P4.5；P4.5 与 P4.4 共用同一 pad，负端取
 * CMPNS = 0 通路；输出 CMP_O_1 = P4.1 -> LED1，CMPO_S = 1）。
 * BEMF 脚不是 ADC 输入脚，没有 ADC 退路。
 * ------------------------------------------------------------------ */
#define COMP_P46            0x00
#define COMP_P50            0x01
#define COMP_P51            0x02
#define PHASE_A_COMP        COMP_P46
#define PHASE_B_COMP        COMP_P51
#define PHASE_C_COMP        COMP_P50

#define CMP_OUTPUT_PIN      P41
#define CMP_OUTPUT_PORT     P4
#define CMP_OUTPUT_MODE_PIN GPIO_ModePin_1

#define PHASE_A_BEMF_PIN    P46
#define PHASE_C_BEMF_PIN    P50
#define PHASE_B_BEMF_PIN    P51
#define PHASE_NEU_BEMF_PIN  P45

/* ------------------------------------------------------------------ *
 * ADC（ADC_I_1 = P0.6 = ADC14；ADC_VBUS_1 = P1.0 = ADC0）。
 * 通道号见手册 §21.1.1。采样实现（ADC_Init + 向量 5）在 Task 3；
 * 本阶段只定引脚与通道，GPIO 模式由 board_gpio.c 先配成模拟输入。
 * ------------------------------------------------------------------ */
#define CURRENT_ADC_CHANNEL  0x0EU
#define CURRENT_ADC_PORT     P0
#define CURRENT_ADC_MODE_PIN GPIO_ModePin_6

#define VOLTAGE_ADC_CHANNEL  0x00U
#define VOLTAGE_ADC_PORT     P1
#define VOLTAGE_ADC_MODE_PIN GPIO_ModePin_0

/* ------------------------------------------------------------------ *
 * 栅极驱动硬保护（ENABLE_1 = P3.5；nFAULT_1 = P3.3）。
 * ENABLE 经 R17（10k）下拉到 GND，DRV8320 EN 高有效——复位瞬间硬件
 * 已经把驱动器拉住，不依赖固件。nFAULT 开漏经 R16（10k）上拉到 5V，
 * 低有效，只做运行期瞬时保护（读低即关断+解 armed，回高自恢复，
 * 不锁存、不停机），不门控启动链。
 * ------------------------------------------------------------------ */
#define DRIVER_ENABLE_PIN       P35
#define DRIVER_ENABLE_PORT      P3
#define DRIVER_ENABLE_MODE_PIN  GPIO_ModePin_5
#define DRIVER_ENABLE_ACTIVE    1
#define DRIVER_ENABLE_LEVEL     1

#define DRIVER_FAULT_PIN        P33
#define DRIVER_FAULT_PORT       P3
#define DRIVER_FAULT_MODE_PIN   GPIO_ModePin_3
#define DRIVER_FAULT_ACTIVE     0

#endif /* INC_TARGETS_H_ */
