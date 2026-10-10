/*
 * board_compare.c —— BEMF 零交叉比较器（CMP+ / CMP- / 输出路由 / 中断优先级）
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/peripherals.c
 * 寄存器依据：手册 §19（CMPEXCFG / CMPCR1 / CMPCR2 / P_SW2.CMPO_S）
 *
 * 职责：唯一拥有比较器配置的翻译单元。上电那一次初始选相与使能在这里；
 * 每个相函数重选 CMPEXCFG 在 phaseouts.c。
 * 零交叉走比较器自身中断（向量 21，Task 3），不在这里使能。
 *
 * ⚠ 中断优先级是**换相链**的一部分：PCMP/PCMPH = 级别 3，
 *   与 TMR0_Init() 同级 —— 换相链整体压在 20kHz 主循环之上。
 *   20kHz 循环只是累加计数器、跑 1kHz PID、做占空比换算，抖几微秒没后果；
 *   而零交叉延迟直接是换相时刻的误差，换相间隔本身才 50µs。
 */
#include "peripherals.h"
#include "targets.h"

/* ================================================================== *
 * BEMF 比较器
 *
 * 手册 §19：CMP+ 由 CMPEXCFG.CMPPS[1:0] 选，CMP- 由 CMPNS 选；
 *         输出脚由 P_SW2.CMPO_S 选（0 → P4.5，1 → P4.1）。
 * 网表：CMP_O_1 = P4.1 → LED1，所以 CMPO_S = 1。
 * ================================================================== */
void CMP_Init(void)
{
#if ESC_DEBUG_UART_ENABLE && !ESC_POWER_BRINGUP_ENABLE
    /* Service images are UART-only; P4.1 is reserved for the heartbeat. */
    return;
#else
    /* BEMF 输入与虚拟中点：高阻 + 关施密特 + 关数字输入。
     * 施密特必须关 —— 它会在 BEMF 的慢沿上制造多个假过零点。 */
    gpio_mode_set(P4, GPIO_ModePin_4 | GPIO_ModePin_5 | GPIO_ModePin_6, GPIO_Mode_AIN);
    gpio_mode_set(P5, GPIO_ModePin_0 | GPIO_ModePin_1, GPIO_Mode_AIN);

    /* P4.1 = 比较器外部输出（→ LED1）。推挽 + 快驱动。
     * 施密特与数字输入保持开：万一将来要切回 I/O 口中断就不用重新配。
     * 这里不使能 P4INTE。 */
    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_PP);
    gpio_mode_set(CMP_OUTPUT_PORT, CMP_OUTPUT_MODE_PIN, GPIO_Mode_Out_FAST);
    P4_ST_ENABLE(CMP_OUTPUT_MODE_PIN);
    P4_DIGIT_IN_ENABLE(CMP_OUTPUT_MODE_PIN);

    CMPCR1 = 0x00;
    /* Vector 21 is the comparator peripheral interrupt. Keep both edge
     * enables closed until AM32 selects the expected BEMF direction; P4.1
     * remains an output and its GPIO-port interrupt stays disabled below. */
    NIE   = 0;
    PIE   = 0;
    CMPOE = 1;                       /* 输出到 P4.1 */
    CMPEN = 1;

    /* CMPCR2 = 41 → DISFLT=0（开模拟滤波），LCDTY=41。
     * 手册 §19.3.2：LCDTY=n 时实际滤波时间 = (n+2) 个 CPU 时钟 ≈ 0.9µs
     * @48MHz。这个延时是**均匀**的，不影响 RPM 标定，只把零交叉判定的
     * 分辨率下压到约 1µs。 */
    CMPCR2 = 41;
    DISFLT = 0;
    INVCMPO = 0;                     /* 非取反输出：P4.1 高 = CMP+ > CMP- */

    CMPO_S = 1;                      /* 比较器输出路由到 P4.1（手册 §19.2） */

    /* I/O 口中断通道（P4.1）—— 默认**不**使能。
     * 零交叉走比较器自身中断（向量 21）。 */
    P4INTE &= (unsigned char)~CMP_OUTPUT_MODE_PIN;
    P4IM0   = 0x00;
    P4IM1   = 0x00;

    /* 初始监视 A 相 BEMF。phaseouts.c 的每个相函数会重新选。 */
    CMPEXCFG = PHASE_A_COMP;         /* CMPPS=00 → P4.6，CMPNS=0 */

    /* 比较器中断优先级：级别 3（PCMP=1, PCMPH=1）。 */
    PCMP  = 1;
    PCMPH = 1;
#endif
}
