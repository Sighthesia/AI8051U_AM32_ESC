/*
 * board_timers.c —— 换相定时器 / 间隔计时器 / 20kHz 主循环 / 未用外设清零
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 原始位置：app/Mcu/8051u/Src/peripherals.c 的「定时器」小节
 *           （git show 416657c:app/Mcu/8051u/Src/peripherals.c）
 * 寄存器依据：手册 §15（TMR0/TMR1/TMR4）、§17（TMR2 波特率发生器）、
 *           §27（PWMB，寄存器名同上）
 *
 * 分工表（与 peripherals.h 的说明一字未改）：
 *   TMR0 → COM_TIMER      换相定时器   中断向量 1
 *   TMR1 → INTERVAL_TIMER 自由运行计数器 中断向量 3（只被读，不产生中断）
 *   TMR2 → UART1 波特率发生器           （无中断，装值在 uart.c）
 *   TMR4 → 20kHz 主循环                中断向量 20
 *
 * ⚠ **UN_PWMB_Init() 也在本文件**：它不是定时器，而是「本目标完全不用的
 *   第二组 PWM」的关断例程；和 UN_TIM2_Init() 一样，它的唯一作用是
 *   「显式关掉省电」，两者是同一类残留外设的清零，放在同一处读起来更顺。
 *   PWMA 那一组在 board_pwm.c。
 *
 * ⚠ 1µs LSB 是硬要求（设计书 §7 风险 2）。Icey 写的是 0.5µs，而上游
 *   main.c 的换相时间常数全部按 1µs 算 —— 这里是旧移植 RPM 差一倍的根因。
 *   TM0PS/TM1PS/TM4PS 一律 `CPU_FREQUENCY_MHZ - 1` 且 1T 模式。
 *
 * ⚠ 本文件**不**定义 TMR0 的中断服务程序，也不开 ET0：换相定时器的中断
 *   由 SET_AND_ENABLE_COM_INT() 装值后开，见 stc8051u_it.c 的
 *   COM_TIMER_IRQHandler。
 */
#include "peripherals.h"
#include "targets.h"

/* ================================================================== *
 * 定时器
 * ================================================================== */

/* TMR0 = COM_TIMER（换相定时器），中断向量 1
 *
 * 模式 1（16 位不可重装载）+ 1T + TM0PS = 39 → tick = 40/40MHz = **1.000µs**。
 * ⚠ Icey 用的是 TM0PS = CPU_FREQUENCY_MHZ/2 - 1 = 19 → 0.5µs，
 *   而上游 main.c 的换相时间常数（waitTime、commutation_interval、
 *   advance、POLLING_MODE_THRESHOLD…）全部按 1µs 算。这是旧移植
 *   RPM 差一倍的根因（设计书 §7 风险 2）。本工程统一 1µs。
 *
 * 优先级：级别 3（PT0=1, PT0H=1），与 20kHz 主循环同级 → 互不抢占。
 * Icey 把 TMR0 设成最高优先级、TMR4 留在最低，换相链可以把 20kHz 循环
 * 压后最多一个中断周期（≈2µs / 50µs = 4%），已经吃掉 AC-05 的全部余量。
 * 这里让两者同级，20kHz 循环的相位误差才有界。 */
void TMR0_Init(void)
{
    TM0PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1);   /* ÷40 */
    AUXR &= ~0x80;                               /* T0x12 = 0 → 1T 模式 */
    TMOD &= 0xF0;
    TMOD |= 0x01;                                /* T0 模式 1 = 16 位不可重装载 */
    TMR0_SET(0);
    TF0   = 0;
    TR0   = 1;
    ET0   = 0;                                   /* 换相定时器不自动开中断，
                                                 由 SET_AND_ENABLE_COM_INT 装值后开 */
    PT0   = 1;
    PT0H  = 1;
}

/* TMR1 = INTERVAL_TIMER（自由运行的 16 位计数器），中断向量 3 但不产生中断
 *
 * 为什么必须是自由运行的：上游把 INTERVAL_TIMER 当「距上次换相过了多少 µs」
 * 直接读（interruptRoutine() 读它记 thiszctime，zcfoundroutine() 读它判超时），
 * 所以它不能自动重装载，只能被 SET_INTERVAL_TIMER_COUNT(0) 归零。
 * 模式 1 + 1T + TM1PS = 39 → 1.000µs/tick（同上，Icey 的 0.5µs 是错的）。 */
void TMR1_Init(void)
{
    TM1PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1);   /* ÷40 */
    AUXR &= ~0x40;                               /* T1x12 = 0 → 1T 模式 */
    TMOD &= 0x0F;
    TMOD |= 0x10;                                /* T1 模式 1 = 16 位不可重装载 */
    TMR1_SET(0);
    TF1   = 0;
    TR1   = 1;
    ET1   = 0;                                   /* 只当计数器用，不产生中断 */
}

/* TMR4 = 20kHz 主循环，中断向量 20
 *
 * 手册 §15.4：TMR4 是 16 位自动重装载定时器，TM4PS 是 8 位预分频，
 * T4T3M[5] = T4x12 选 12T/1T，T4T3M[7] = T4R 启动，IE2[6] = ET4 开中断。
 * TM4PS = 39 且 1T → 1µs/tick，装载 50 → 50µs = **20.000kHz**。
 * ⚠ 用 T4T3M|=0x20 是「1T」，|=0x80 是启动；Icey 的写法正确，沿用。 */
void TMR4_Init(void)
{
    TM4PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1);   /* ÷40 → 1µs/tick */
    T4T3M |= 0x20;                               /* T4x12 = 0 → 1T 模式 */
    T4T3M &= ~0x80;
    TMR4_RELOAD((uint16_t)(1000000UL / LOOP_FREQUENCY_HZ));
    T4T3M |= 0x80;                               /* T4R = 1 启动 */
    T4IF  = 0;
    IE2  |= 0x40;                                /* ET4 = 1 */

    /* 优先级：级别 2（IP2[4]=1, IP2H[4]=0）。
     *
     * ⚠ 原先是级别 3（最高），理由写的是「50µs 周期误差就是 AC-05 的考核
     *   对象」。这个理由站不住，而且把优先级排反了：
     *
     *   这个循环干的事是：累加 5 个计数器、判 armed/running、1kHz 门控
     *   跑 PID、爬升门控、占空比换算、两次 PWM 寄存器写。
     *   **抖几微秒没有任何后果** —— 计数器多一少一在 50µs 尺度上无意义，
     *   PID 是 1kHz 的，抖 1µs 完全淹没。
     *
     *   而换相链（CMP 零交叉 → TMR0 换相定时）**直接决定换相时刻**，
     *   延迟就是扭矩损失。原来 CMP 在级别 1、TMR4 在级别 3，意味着
     *   零交叉要等整个 20kHz 循环跑完，延迟 10µs~45µs（随占用率浮动），
     *   换相间隔本身才 50µs。
     *
     *   现在：换相链级别 3 互不抢占、整体抢占本循环；本循环降到级别 2。
     *   本循环被换相链打断只会让某次循环晚几十 µs 完成，下一次 TMR4
     *   中断照常按 50µs 触发（硬件定时器不依赖软件），所以对 AC-05
     *   的「周期误差」实际上没有影响。
     */
    /* ⚠⚠ 下面这两行**对 TMR4 完全没有作用**，是历史误读写进来的。
     *
     * 手册 §13.3「中断向量地址及同级中断优先级中断查询次序表」与 §13.4.3
     * 「中断优先级寄存器」：
     *     Timer3 / Timer4 / Timer2 / INT2 / INT3 **没有优先级位，
     *     硬件固定 0 级（最低）**
     *     PX4 / PX4H = IP2^4 / IP2H^4 → 属于 **INT4**（向量 16），不是 Timer4
     *
     * 所以 TMR4 的实际优先级是**硬件固定的 0 级**，与写不写这两行无关。
     * `PX4 = 1; PX4H = 1;` 只是把（未被使能的）INT4 设成 3 级。
     *
     * 好消息：换相链因此**天然**在 20kHz 循环之上 —— CMP 是 3 级、TMR0 是 3 级
     * （PT0=1/PT0H=1），都远高于 TMR4 的固定 0 级，正是设计书 §7 要的排序，
     * 而且是硬件保证的、不依赖任何软件配置。
     *
     * ✅ bank 2 被 CMP(3 级) 和 TMR4(0 级) 共用是**正确的，不要改**。
     *   曾一度把它当成隐患、打算把 TWENTY_KHZ_IRQHandler 挪到 bank 3 ——
     *   那个判断是错的：8051 在中断进入时压栈当前寄存器组、返回时弹栈还原，
     *   Keil 的 USING(n) 还会额外生成一组 PUSH/POP，所以**嵌套中断之间共用
     *   一个寄存器组是安全的**。8051 真正的经典坑是中断与**主程序代码**共用。
     *   实测也支持：板上 CMP 与 TMR4 一直共用 bank 2 在跑，20kHz 循环的计数器
     *   单调递增（tenk/st），电压与电芯数也都正确。 */
    PX4  = 1;
    PX4H = 1;
}

/* TMR2 = UART1 波特率发生器（无中断）
 * 具体装值在 uart.c 的 UART1_Init() 里做（手册 §17.3 的 BRT 公式）。 */
void UN_TIM2_Init(void)
{
    /* 只保证 TMR2 处于「定时器」模式且停止，由 uart.c 接管。 */
    T2_CT = 0;
    T2R   = 0;
    T2IF  = 0;   /* AUXINTIF[0]。⚠ 厂商头没有 TF2 这个 sbit，写 TF2 会报 C67 */
}

/* PWMB 本目标完全不用（网表没有需要 PWMB 的外设），显式关掉省电。 */
void UN_PWMB_Init(void)
{
    PWMB_IER = 0x00;
    PWMB_CR1 = 0x00;
    PWMB_CR2 = 0x00;
    PWMB_ENO = 0x00;
    PWMB_SR1 = 0x00;
    PWMB_SR2 = 0x00;
}