/*
 * peripherals.h —— 换相定时器 / 20kHz 主循环定时器 / PWM 寄存器宏 + 初始化入口
 *
 * ⚠⚠ 这是**唯一的**对外 HAL 契约头，AM32 代码（main.c / motor_test.c /
 *   functions.c / sounds.c / esc_serial.c / runtime_config.c）都只 include 它。
 *   实现按职责拆在六个 board_* 翻译单元里（见下面的归属表），但**声明刻意
 *   不跟着实现搬走** —— 跟着搬会静默改变 include 契约，让「上游形状」的引用
 *   全部失效，而这恰恰是本工程要保持的东西。
 *
 *   app/Mcu/8051u/Src/ 下的归属：
 *     board_init.c        initCorePeripherals / enableCorePeripherals（编排）
 *     board_clock.c       configSystemClock / escClockFaultPending /
 *                         escClockFaultBlink
 *     board_gpio.c        GPIO_Init / escBringupBeacon / escBringupPulse /
 *                         escHeartbeatInit
 *     board_compare.c     CMP_Init
 *     board_pwm.c         PWMA_Init + 全部 PWM 寄存器访问器
 *     board_timers.c      TMR0/1/4_Init、UN_TIM2_Init、UN_PWMB_Init
 *     board_protection.c  driverEnable/Disable、driverFaultPresent/Latched、
 *                         escSetPowerStageEnable、escPowerStageEnabled、
 *                         initAfterJump、escResetCauseWdtFlag、
 *                         escSoftwareReset、IWDG_Init
 *
 *   没有任何 board_* 头：peripherals.h 已经 include 了 main.h 与 targets.h，
 *   而各模块需要的 SFR、宏与库声明都在那两处；再加一层头只会多一次包含而
 *   不增加任何契约。**哪个函数属于哪个模块由
 *   tools/verify-esc-build-contract.py 的 BOARD_OWNERSHIP 钉住**，所以这里的
 *   归属表走样会被门禁发现。
 *
 * 契约形状对齐 docs/ref/AM32/Mcu/v203/Inc/peripherals.h 与 g431 的同名文件。
 * 实现蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 *
 * 归属：代理 A（硬件层）。
 */
#ifndef INC_8051U_PERIPHERALS_H_
#define INC_8051U_PERIPHERALS_H_

#include "main.h"
#include "targets.h"

/* ------------------------------------------------------------------ *
 * 定时器分工（与 Icey 相同，理由见每条的注释）
 *
 *  TMR0  → COM_TIMER      换相定时器   中断向量 1
 *  TMR1  → INTERVAL_TIMER 自由运行计数器 中断向量 3（只被读，不产生中断）
 *  TMR2  → UART1 波特率发生器           （无中断）
 *  TMR4  → 20kHz 主循环                中断向量 20
 *
 * ⚠ 1µs LSB 是硬要求（设计书 §7 风险 2）。Icey 写的是
 *   TM0PS = CPU_FREQUENCY_MHZ/2 - 1 且 1T 模式 → tick = 20/40MHz = **0.5µs**，
 *   而上游 main.c 的换相时间常数全部按 1µs 算 —— 这是旧移植 RPM 差一倍的
 *   根因。本工程统一 TM0PS/TM1PS = CPU_FREQUENCY_MHZ - 1 且 1T 模式，
 *   tick = 40/40MHz = **1.000µs**，与上游假设严格一致。
 * ------------------------------------------------------------------ */

/* COM_TIMER：装入 waitTime+1 µs 后开中断。
 * 顺带清 TF0 —— 换相间隔最长 65ms < 65536µs，理论上计数器不会二次溢出，
 * 但清一次只要 1 个时钟，换来「绝不会被残留标志立刻误触发」的确定性。 */
#define COM_TIMER_COUNT(value)     (TMR0_RELOAD(value))
#define DISABLE_COM_TIMER_INT()    (ET0 = 0)
#define ENABLE_COM_TIMER_INT()     (ET0 = 1)
#define SET_AND_ENABLE_COM_INT(time) \
    (TF0 = 0, TMR0_RELOAD(time), ET0 = 1)

/* INTERVAL_TIMER：自由运行的 16 位计数器，读它得到「距上次清零过了多少 µs」 */
#define INTERVAL_TIMER_COUNT()     TMR1_VALUE()
#define SET_INTERVAL_TIMER_COUNT(intertime)  TMR1_SET(intertime)

#define RELOAD_WATCHDOG_COUNTER()  (CLR_WDT = 1)

/* 固定换相间隔（台架调试用）。0 = 用实测的 commutation_interval。
 * 上游 2.21 没有这个宏，设计书 §4.3 要求保留占位；置 1 后
 * SET_AND_ENABLE_COM_INT 会忽略传入值，一律用 COM_TIMER_OVERRIDE_US。 */
#ifndef COMMUTATION_INTERVAL_OVERRIDE
#define COMMUTATION_INTERVAL_OVERRIDE  0
#endif
#ifndef COM_TIMER_OVERRIDE_US
#define COM_TIMER_OVERRIDE_US          500U   /* 2kHz 电角频率 */
#endif

/* ------------------------------------------------------------------ *
 * PWM 寄存器访问
 * 上游是宏，Icey 改成了函数（因为 16 位寄存器要写两字节，且需要 far 指针）。
 * 这里沿用 Icey 的函数形式，名字保持上游大写以便 main.c 直接调用。
 * ------------------------------------------------------------------ */
extern void SET_PRESCALER_PWM(uint16_t presc);
extern void SET_AUTO_RELOAD_PWM(uint16_t relval);
extern void SET_DUTY_CYCLE_ALL(uint16_t newdc);
extern void setPWMCompare1(uint16_t compareone);
extern void setPWMCompare2(uint16_t comparetwo);
extern void setPWMCompare3(uint16_t comparethree);
/* 产生一次更新事件（UG）：重装 ARR/CCR 影子并把计数器清 0 */
extern void generatePwmTimerEvent(void);

/* 上游 main.c 还会调用的复位/使能入口 */
extern void initAfterJump(void);

/* ⚠ 编排入口 initCorePeripherals() / enableCorePeripherals() 的**实现**
 *   在 app/Mcu/8051u/Src/board_init.c（Task 4 从当时的 peripherals.c 抽离；
 *   Task 5 又把 peripherals.c 剩下的驱动按职责拆进六个 board_* 模块）。
 *   声明见 board_init.h，同时**刻意**保留在上游形状的这个头里：
 *   main.c 与各参考端口按 peripherals.h 拿入口，把声明跟着实现一起搬走
 *   会静默改变 include 契约。 */
extern void initCorePeripherals(void);
extern void enableCorePeripherals(void);

/* NVIC_SystemReset() 的真实实现：STC 用 IAP_CONTR.SWRST 触发软件复位。
 * 原来是 targets.h 里的 `while (1)`（从 ARM 移植残留），那会让调试口在
 * 「信号超时」后永久安静。详见 targets.h 里那段注释。 */
extern void escSoftwareReset(void);

/* 复位原因标志（WDT_CONTR.7，只读）。在 initAfterJump() 里、任何写
 * WDT_CONTR 之前采样。1 = 上电或看门狗复位；0 = 软件复位（SWRST）。
 * 用它一次分开「软件复位」与「看门狗复位」，时序推算分不开。 */
extern uint8_t escResetCauseWdtFlag(void);

/* ------------------------------------------------------------------ *
 * 分项初始化
 *
 * initCorePeripherals()（在 board_init.c）依次调用下面这些，也可单独调用
 * 便于单测。**调用顺序本身是上电安全契约**，由
 * tools/verify-board-init-order.py 钉住。
 * ------------------------------------------------------------------ */
extern void configSystemClock(void);
extern void escClockFaultBlink(void);   /* 不返回；时钟没起振时的唯一出口 */
extern void escBringupBeacon(uint8_t stage);  /* 阶段信标，见 targets.h */
#if ESC_BRINGUP_LED
extern void escBringupPulse(uint8_t count);   /* UART RX 诊断脉冲 */
#endif
extern void escHeartbeatInit(void);           /* P3.0/P3.1 示波器心跳 */
extern void GPIO_Init(void);
extern void CMP_Init(void);
extern void PWMA_Init(void);
extern void TMR0_Init(void);   /* COM_TIMER      */
extern void TMR1_Init(void);   /* INTERVAL_TIMER */
extern void TMR4_Init(void);   /* 20kHz 主循环    */
extern void IWDG_Init(void);
extern void UN_TIM2_Init(void);
extern void UN_PWMB_Init(void);

/* ------------------------------------------------------------------ *
 * 栅极驱动硬保护（本板独有，上游与 Icey 都没有）
 *
 *  nFAULT_1 低有效（DRV8320 开漏 + R16 10k 上拉到 5V）。
 *  driverFaultPresent() **不是纯读**：一旦读到低就立刻
 *      allOff() → driverDisable() → 置锁存位
 *  并且此后一直返回 1。锁存后不自动重启 —— 理由见 board_protection.c
 *  里 driver_fault_latched 的注释。
 *  从任何地方调用它都是安全的（幂等），所以 AM32 移植层在 20kHz 循环里
 *  顺手调一次即可，不必记得先判故障。
 * ------------------------------------------------------------------ */
extern void   driverEnable(void);
extern void   driverDisable(void);
extern uint8_t driverFaultPresent(void);
extern uint8_t driverFaultLatched(void);   /* 只读锁存状态，不做动作 */

/* 运行期开关功率级。initCorePeripherals()（在 board_init.c）会按
 * targets.h 的 ESC_POWER_STAGE_ENABLE 初始化它；之后可随时改，不必重烧。
 * ⚠ escSetPowerStageEnable(1) 在故障锁存后是**无效**的 ——
 *   driverEnable() 会检查锁存位并直接返回。 */
extern void   escSetPowerStageEnable(uint8_t enable);

/* 上电状态的只读取值。编排搬到 board_init.c 之后，file-static 的
 * `esc_clock_fault`（board_clock.c）/ `power_stage_enable`
 * （board_protection.c）需要跨翻译单元暴露给编排层；每份状态**仍然只有
 * 各自那一个定义**，没有变成两份判据。
 * ⚠ 这两个变量都不是 ISR 写的，所以不需要 volatile（对照
 *   tools/verify-isr-shared-state.py）。 */
extern uint8_t escClockFaultPending(void);   /* 1 = 时钟源没起振 */
extern uint8_t escPowerStageEnabled(void);   /* 上电是否允许自动使能功率级 */

#endif /* INC_8051U_PERIPHERALS_H_ */
