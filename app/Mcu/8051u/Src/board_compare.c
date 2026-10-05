/*
 * board_compare.c —— BEMF 零交叉比较器（CMP+ / CMP- / 输出路由 / 中断优先级）
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 原始位置：app/Mcu/8051u/Src/peripherals.c 的「BEMF 比较器」小节
 *           （git show 416657c:app/Mcu/8051u/Src/peripherals.c）
 * 寄存器依据：手册 §19（CMPEXCFG / CMPNS / CMPR1 / CMPR2 / P_SW2.CMPO_S）
 *
 * 职责：唯一拥有比较器配置的翻译单元。选相（每个相函数重选
 * CMPEXCFG）在 phaseouts.c，本文件只负责上电那一次初始选相与使能。
 *
 * ⚠ 中断优先级是**换相链**的一部分：这里把 PCMP/PCMPH 设成级别 3，
 *   与 board_timers.c 的 TMR0_Init() 同级 —— 换相链整体压在 20kHz 主循环
 *   之上。完整论证见下面 CMP_Init() 里的注释，不要单独改这一处。
 */
#include "peripherals.h"
#include "targets.h"

/* ================================================================== *
 * BEMF 比较器
 *
 * 手册 §19：CMP+ 由 CMPEXCFG.CMPPS[1:0] 选，CMP- 由 CMPNS 选；
 *         输出脚由 P_SW2.CMPO_S 选（0 → P4.5，1 → P4.1）。
 * 网表：CMP_O_1 = U1.31 = P4.1 → LED1，所以 CMPO_S = 1。
 * ================================================================== */
void CMP_Init(void)
{
    /* BEMF 输入与虚拟中点：高阻 + 关施密特 + 关数字输入。
     * 施密特必须关 —— 它会在 BEMF 的慢沿上制造多个假过零点。 */
    gpio_mode_set(P4, GPIO_ModePin_4 | GPIO_ModePin_5 | GPIO_ModePin_6, GPIO_Mode_AIN);
    gpio_mode_set(P5, GPIO_ModePin_0 | GPIO_ModePin_1, GPIO_Mode_AIN);

    /* P4.1 = 比较器外部输出（→ LED1）。推挽 + 快驱动，示波器/LED 都看得见。
     * 施密特与数字输入保持开：万一将来要切回 I/O 口中断（向量 41，
     * 需要汇编跳板）就不用重新配。这里不使能 P4INTE。 */
    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_PP);
    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_FAST);
    P4_ST_ENABLE(CMP_OUTPUT_MODE_PIN);
    P4_DIGIT_IN_ENABLE(CMP_OUTPUT_MODE_PIN);

    CMPCR1 = 0x00;
    NIE   = 0;                       /* 手册 §19.4.1：先关边沿中断 */
    PIE   = 0;
    CMPOE = 1;                       /* 输出到 P4.1 */
    CMPEN = 1;

    /* CMPCR2 = 0x29 → DISFLT=0（开 0.1µs 模拟滤波），LCDTY=0b101001=41。
     * 手册 §19.3.2：LCDTY=n 时实际滤波时间 = (n+2) 个 CPU 时钟 = 43 个
     * 时钟 ≈ 1.075µs @40MHz。这个延时是**均匀**的，不影响 RPM 标定，
     * 只把零交叉判定的分辨率下压到约 1µs。 */
    CMPCR2 = 41;
    DISFLT = 0;
    INVCMPO = 0;                     /* 非取反输出：P4.1 高 = CMP+ > CMP- */

    CMPO_S = 1;                      /* 比较器输出路由到 P4.1（手册 §19.2） */

    /* I/O 口中断通道（P4.1）—— 默认**不**使能。
     * 零交叉走比较器自身中断（向量 21），见 commutate.h 的说明。
     * 保留这三行是为了让需要切回方案时有现成的配置。 */
    P4INTE &= ~CMP_OUTPUT_MODE_PIN;
    P4IM0   = 0x00;                  /* P4IM1=0,IM0=0 → 下降沿（手册 §14.1.3） */
    P4IM1   = 0x00;

    /* 初始监视 A 相 BEMF。phaseouts.c 的每个相函数会重新选。 */
    CMPEXCFG = PHASE_A_COMP;         /* CMPPS=00 → P4.6，CMPNS=0 */

    /* 比较器中断优先级：级别 3（PCMP=1, PCMPH=1）。
     * 手册 §19 / IP2[5], IP2H[5]。
     *
     * ⚠ 这里原先写的是「级别 1，与换相定时器同级」，**是错的**：
     *   换相定时器 TMR0 是 PT0=1/PT0H=1 = 级别 3（见 TMR0_Init）。
     *   两边都是 level-1 的说法自相矛盾，实际配出来是
     *   「20kHz 循环(3) > 换相定时器(3) > 比较器(1)」。
     *
     *   后果不是「比较器慢一点」，而是**零交叉判定的延迟等于一整个
     *   20kHz 循环的时长**。而 20kHz 循环的占用率在 20%~90% 之间浮动
     *   （取决于那一圈跑不跑 PID），所以零交叉延迟在 10µs~45µs 之间抖。
     *   换相间隔 50µs 量级下，这直接是换相时刻的抖动，直接吃扭矩。
     *   而且是个正反馈恶化：循环越满 → 零交叉越晚 → 越容易误判失步。
     *
     *   上游 AM32 在 ARM 上的意图是明确的：换相链最重、20kHz 循环最轻。
     *   之前把 20kHz 循环顶到最高级，理由是「它的周期是固定的 50µs，
     *   要压周期误差」—— 但那 20kHz 循环只是累加计数器、跑 1kHz PID、
     *   做占空比换算，**抖几微秒没有任何后果**；真正的命脉是零交叉时刻。
     *   优先级排反了。
     *
     *   现在的排法（见 stc8051u_it.h）：
     *     级别 3  CMP + TMR0   换相链，内部互不抢占、整体抢占 20kHz 循环
     *     级别 2  TMR4          20kHz 循环，可被换相链打断
     */
    PCMP  = 1;
    PCMPH = 1;
}