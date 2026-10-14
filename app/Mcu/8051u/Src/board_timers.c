/*
 * board_timers.c —— 换相定时器 / 间隔计时器 / 20kHz 主循环 / 未用外设清零
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 寄存器依据：手册 §15（TMR0/TMR1/TMR4）、§17（TMR2 波特率发生器）、
 *           §27（PWMB，寄存器名同上）
 *
 * 分工表：
 *   TMR0 → COM_TIMER      换相定时器   中断向量 1（Task 3）
 *   TMR1 → INTERVAL_TIMER 自由运行计数器（只被读，不产生中断）
 *   TMR2 → UART1 波特率发生器           （无中断；装值在 Task 3 的 uart.c）
 *   TMR4 → 20kHz 主循环                中断向量 20（Task 3）
 *
 * ⚠ **UN_PWMB_Init() 也在本文件**：它不是定时器，而是「本目标完全不用的
 *   第二组 PWM」的关断例程；和 UN_TIM2_Init() 一样，唯一作用是显式关掉，
 *   与 PWMA 那组（board_pwm.c）对称。
 *
 * ⚠ 1µs LSB 是硬要求：上游 main.c 的换相时间常数全部按 1µs 算。
 * TM0PS/TM1PS/TM4PS 一律 CPU_FREQUENCY_MHZ - 1 且 1T 模式。
 *
 * ⚠ 本文件**不**定义任何中断服务程序：换相定时器的中断由
 *   SET_AND_ENABLE_COM_INT() 装值后开，ISR 入口在 Task 3 的 stc8051u_it.c。
 */
#include "peripherals.h"
#include "targets.h"

/* ================================================================== *
 * 定时器
 * ================================================================== */

/* TMR0 = COM_TIMER（换相定时器），中断向量 1
 *
 * 模式 1（16 位不可重装载）+ 1T + TM0PS = CPU_FREQUENCY_MHZ-1
 * → tick = 48/48MHz = **1.000µs**。
 *
 * 优先级：级别 3（PT0=1, PT0H=1），与比较器同级 —— 换相链整体在
 * 20kHz 主循环之上（TMR4 硬件固定 0 级，见 TMR4_Init 的注释）。 */
void TMR0_Init(void)
{
#if ESC_DEBUG_UART_ENABLE && !ESC_POWER_BRINGUP_ENABLE
    /* Service images do not run commutation. */
    TR0 = 0;
    ET0 = 0;
#else
    TM0PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1UL);   /* ÷48 → 1µs/tick */
    AUXR |= 0x80;                                /* T0x12 = 1 → 1T 模式 */
    TMOD &= 0xF0;
    TMOD |= 0x01;                                /* T0 模式 1 = 16 位不可重装载 */
    TMR0_SET(0);
    TF0   = 0;
    TR0   = 1;
    ET0   = 0;                                   /* 换相定时器不自动开中断，
                                                 由 SET_AND_ENABLE_COM_INT 装值后开 */
    PT0   = 1;
    PT0H  = 1;
#endif
}

/* TMR1 = INTERVAL_TIMER（自由运行的 16 位计数器）
 *
 * 上游把它当「距上次换相过了多少 µs」直接读，所以它不能自动重装载，
 * 只能被 SET_INTERVAL_TIMER_COUNT(0) 归零。
 * 模式 1 + 1T + TM1PS = CPU_FREQUENCY_MHZ-1 → 1.000µs/tick。 */
void TMR1_Init(void)
{
    TM1PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1UL);   /* ÷48 → 1µs/tick */
    AUXR |= 0x40;                                /* T1x12 = 1 → 1T 模式 */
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
 * TM4PS = CPU_FREQUENCY_MHZ-1 且 1T → 1µs/tick，装载 50 → 50µs = **20.000kHz**。 */
void TMR4_Init(void)
{
#if (ESC_DEBUG_UART_ENABLE || ESC_POWER_BRINGUP_ENABLE) && !ESC_TMP_PROD_CONSOLE
    /* Do not let the 20kHz AM32 interrupt compete with the service console. */
    T4T3M &= (unsigned char)~0x80;
    T4IF = 0;
    IE2 &= (unsigned char)~0x40;
#else
    TM4PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1UL);   /* ÷48 → 1µs/tick */
    T4T3M |= 0x20;                               /* T4x12 = 0 → 1T 模式 */
    T4T3M &= (unsigned char)~0x80;
    TMR4_RELOAD((uint16_t)(1000000UL / LOOP_FREQUENCY_HZ));
    T4T3M |= 0x80;                               /* T4R = 1 启动 */
    T4IF  = 0;
    IE2  |= 0x40;                                /* ET4 = 1 */

    /* ⚠⚠ 下面这两行**对 TMR4 完全没有作用**，是历史误读写进来的，不要删
     *   （删了后人会重新「补」上），也不要当成依据。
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
     * 好消息：换相链因此**天然**在 20kHz 循环之上 —— CMP 是 3 级、TMR0 是 3 级，
     * 都远高于 TMR4 的固定 0 级，正是设计书要的排序，而且是硬件保证的、
     * 不依赖任何软件配置。 */
    PX4  = 1;
    PX4H = 1;
#endif
}

/* TMR2 = UART1 波特率发生器（无中断）。
 * 具体装值在 Task 3 的 uart.c 里做（手册 §17.3 的 BRT 公式，
 * BAUD_RATE_RELOAD 见 uart.h）。这里只保证 TMR2 处于定时器模式且停止，
 * 由 uart.c 接管。 */
void UN_TIM2_Init(void)
{
    T2_CT = 0;
    T2R   = 0;
    T2IF  = 0;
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
