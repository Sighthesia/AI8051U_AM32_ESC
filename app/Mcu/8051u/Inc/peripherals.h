/*
 * peripherals.h —— 板级外设初始化入口契约（阶段 2：安全 HAL）
 *
 * ⚠⚠ 这是**唯一的**对外 HAL 契约头，AM32 移植层只 include 它。
 * 实现按职责拆在六个 board_* 翻译单元 + phaseouts.c 里（见下面的归属表），
 * 但**声明刻意不跟着实现搬走** —— 跟着搬会静默改变 include 契约。
 * 哪个函数属于哪个模块由 tools/verify-board-init-order.py 的
 * BOARD_SOURCES / tools/verify-esc-build-contract.py 的 BOARD_OWNERSHIP
 * 钉住（后者在 Task 4 的 AM32 参数表落地后才生效）。
 *
 *   归属（Task 2 范围）：
 *     board_init.c        initCorePeripherals / enableCorePeripherals（编排）
 *     board_clock.c       configSystemClock / escClockFaultPending /
 *                         escClockFaultBlink
 *     board_gpio.c        GPIO_Init（Task 6 profile extensions remain separate）
 *     board_compare.c     CMP_Init
 *     board_pwm.c         PWMA_Init + 全部 PWM 寄存器访问器
 *     board_timers.c      TMR0/TMR1/TMR4_Init、UN_TIM2_Init、UN_PWMB_Init
 *     board_protection.c  driverEnable/Disable、driverFaultPresent/Latched、
 *                         escSetPowerStageEnable、escPowerStageEnabled、
 *                         initAfterJump、escResetCauseWdtFlag、
 *                         escSoftwareReset、IWDG_Init
 *     phaseouts.c         六步换相输出 + allOff（COM 事件，见 phaseouts.h）
 *     adc.c              ADC_Init + 采样共享值（Task 3）
 *     uart.c             UART1_Init + 收发环（Task 3）
 *     stc8051u_it.c      5 个 ISR 入口（Task 3）
 *
 * 契约形状对齐 docs/ref/AM32 的 peripherals.h。
 * 实现蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 */
#ifndef INC_8051U_PERIPHERALS_H_
#define INC_8051U_PERIPHERALS_H_

#include "main.h"
#include "targets.h"

/* ------------------------------------------------------------------ *
 * 定时器分工
 *
 *  TMR0 → COM_TIMER      换相定时器   中断向量 1
 *  TMR1 → INTERVAL_TIMER 自由运行计数器（只被读，不产生中断）
 *  TMR2 → UART1 波特率发生器          （无中断，装值在 Task 3 的 uart.c）
 *  TMR4 → 20kHz 主循环               中断向量 20
 *
 * ⚠ 1µs LSB 是硬要求：上游 main.c 的换相时间常数全部按 1µs 算。
 * TM0PS/TM1PS/TM4PS 一律 CPU_FREQUENCY_MHZ - 1 且 1T 模式，
 * tick = CPU_FREQUENCY_MHZ/CPU_FREQUENCY_MHZ = 1.000µs。
 * ------------------------------------------------------------------ */

/* COM_TIMER：装入 waitTime+1 µs 后开中断。顺带清 TF0，避免残留标志误触发。 */
#define COM_TIMER_COUNT(value)     (TMR0_RELOAD(value))
#define DISABLE_COM_TIMER_INT()    (ET0 = 0)
#define ENABLE_COM_TIMER_INT()      (ET0 = 1)
#define SET_AND_ENABLE_COM_INT(time) \
    (TF0 = 0, TMR0_RELOAD(time), ET0 = 1)

/* INTERVAL_TIMER：自由运行的 16 位计数器，读它得到「距上次清零过了多少 µs」 */
#define INTERVAL_TIMER_COUNT()     TMR1_VALUE()
#define SET_INTERVAL_TIMER_COUNT(intertime)  TMR1_SET(intertime)

#define RELOAD_WATCHDOG_COUNTER()  (CLR_WDT = 1)

/* ------------------------------------------------------------------ *
 * PWM 寄存器访问（实现在 board_pwm.c；换相输出在 phaseouts.c）
 * ------------------------------------------------------------------ */
extern void SET_PRESCALER_PWM(uint16_t presc);
extern void SET_AUTO_RELOAD_PWM(uint16_t relval);
extern void SET_DUTY_CYCLE_ALL(uint16_t newdc);
extern void setPWMCompare1(uint16_t compareone);
extern void setPWMCompare2(uint16_t comparetwo);
extern void setPWMCompare3(uint16_t comparethree);
/* 产生一次更新事件（UG）：重装 ARR/CCR 影子并把计数器清 0。
 * ⚠ 换相路径用的是 COMG = 0x20，不是这个 —— 见 phaseouts.c。 */
extern void generatePwmTimerEvent(void);
/* 诊断自检（仅 power-bringup 定义）：回读 CCER 里已使能的低边返回相个数。
 * 合法的六步换相每一步必须 ≥1（非互补 1 个；互补模式斩波相自己的下管
 * 也导通，为 2 个）；0 表示只有高边被使能、相线没有回路。 */
extern uint8_t escPhaseLowEnableCount(void);

/* 上电编排入口（实现在 board_init.c；顺序是上电安全契约，
 * 由 tools/verify-board-init-order.py 钉住）。 */
extern void initCorePeripherals(void);
extern void enableCorePeripherals(void);

/* 复位边界入口：在任何写 WDT_CONTR 之前采样复位原因，
 * 只把 IAP 等待周期设对（本工程没有 bootloader）。 */
extern void initAfterJump(void);

/* NVIC_SystemReset() 的真实实现：STC 用 IAP_CONTR.SWRST 触发软件复位，
 * SWBS 保持 0（从用户程序启动，不是回 ISP）。 */
extern void escSoftwareReset(void);

/* 复位原因标志（WDT_CONTR.7，只读；1 = 上电或看门狗，0 = 软件复位）。 */
extern uint8_t escResetCauseWdtFlag(void);

/* ------------------------------------------------------------------ *
 * 分项初始化（调用顺序见 board_init.c；Task 3 在 UN_PWMB_Init 之后
 * 插入 ADC_Init / UART1_Init，不动既有顺序）。
 * ------------------------------------------------------------------ */
extern void configSystemClock(void);
extern void escClockFaultBlink(void);   /* 不返回；时钟没起振时的唯一出口 */
extern void GPIO_Init(void);
extern void CMP_Init(void);
extern void PWMA_Init(void);
extern void TMR0_Init(void);   /* COM_TIMER      */
extern void TMR1_Init(void);   /* INTERVAL_TIMER */
extern void TMR4_Init(void);   /* 20kHz 主循环    */
extern void IWDG_Init(void);
extern void UN_TIM2_Init(void);
extern void UN_PWMB_Init(void);
/* Task 3 拥有定义；先声明以固定 board_init.c 的插入点与 include 契约。
 * （定义现在已在 adc.c / uart.c，本声明保持 board_init.c 的插入点。） */
extern void ADC_Init(void);
extern void ADC_StartNextConversion(void);
extern void UART1_Init(void);   /* Task 3 拥有定义 */

/* ------------------------------------------------------------------ *
 * 栅极驱动硬保护（本板独有，上游与参考移植都没有）
 *
 *  nFAULT_1 低有效（DRV8320 开漏 + R16 10k 上拉到 5V）。
 *  driverFaultPresent() 是**纯读**：只返回引脚当前电平，不锁存、
 *  不做动作、不停机。瞬时保护由 20kHz 环路完成（读低即 allOff +
 *  解除 armed，引脚回高后自动恢复）。
 * ------------------------------------------------------------------ */
extern uint8_t driverEnable(void); /* 1 only if ENABLE was safely asserted */
extern void   driverDisable(void);
extern uint8_t driverFaultPresent(void); /* live nFAULT level, no side effects */
/* 最近一次 driverEnable() 回读到的 ENABLE 引脚电平（纯诊断，控制台用）。 */
extern uint8_t driverEnableReadback(void);

/* 运行期开关功率级。initCorePeripherals() 按 ESC_POWER_STAGE_ENABLE（=0）
 * 初始化它；nFAULT 当前为低时 escSetPowerStageEnable(1) 拒绝但不锁存。
 * 拉高 ENABLE 后的 DRV8320 tWAKE 稳定性由调用方延时并复核。 */
extern uint8_t escSetPowerStageEnable(uint8_t enable); /* ENABLE request accepted */

/* 跨翻译单元只读状态（各自只有一个定义处；都不是 ISR 写的，不用 volatile） */
extern uint8_t escClockFaultPending(void);   /* 1 = 时钟源没起振 */
extern uint8_t escPowerStageEnabled(void);   /* 上电是否允许自动使能功率级 */
extern void PeriodElapsedCallback(void);
extern void tenKhzRoutine(void);

#endif /* INC_8051U_PERIPHERALS_H_ */
