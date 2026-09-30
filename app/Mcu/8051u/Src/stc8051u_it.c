/*
 * stc8051u_it.c —— 中断服务程序
 *
 * ⚠ 全部向量都在 0..31，**不需要任何汇编跳板**（没有 interrupt_vectors.asm，
 *   也没有借用 USER_VECTOR=13）。向量 n 落在 程序基址 + 8n + 3
 *   （uvproj 的 INTVECTOR(0x0000)，程序基址 0xFF0000）。
 *   厂商头 stc8051u_32bit.h 的标注可反证：
 *     TMR0_VECTOR 1 //000BH  → 0 + 8*1 + 3 = 0x0B ✓
 *     UART1_VECTOR 4 //0023H → 0 + 8*4 + 3 = 0x23 ✓
 *     ADC_VECTOR 5   //002BH → 0 + 8*5 + 3 = 0x2B ✓
 *     CMP_VECTOR 21  //00ABH → 0 + 8*21 + 3 = 0xAB ✓
 *   编译后核对：grep '?PR?IV?' app/Listings/AM32_AI8051U.map
 *
 * 优先级 / 寄存器组的分配理由见 stc8051u_it.h。
 *
 * 归属：代理 A（硬件层）。
 */
#include "stc8051u_it.h"
#include "main.h"
#include "targets.h"
#include "adc.h"
#include "uart.h"

/* ------------------------------------------------------------------ *
 * TMR0 —— 换相定时器（COM_TIMER），向量 1，寄存器组 1
 *
 * 上游 main.c 的 PeriodElapsedCallback()：
 *   DISABLE_COM_TIMER_INT();  → ET0 = 0
 *   commutate();              → 换相，里面会 __disable_irq()/__enable_irq__()
 *   再算 advance / waitTime、重新使能比较器中断、zero_crosses++
 * ⚠ TF0 由硬件在向量时自动清零（8051 架构），所以这里不用清。
 *   反过来，SET_AND_ENABLE_COM_INT() 里显式清了 TF0 —— 那一侧才是需要清的
 *   地方（装值与开中断之间不能留着一个待处理的溢出）。
 * ------------------------------------------------------------------ */
void COM_TIMER_IRQHandler(void) INTERRUPT(COM_TIMER_VECTOR) USING(1)
{
    /* PeriodElapsedCallback() 由 AM32 移植代理定义在 app/Src/main.c。
     * 声明放在这里，避免把上游 main.c 的头拉进本翻译单元。 */
    extern void PeriodElapsedCallback(void);
    PeriodElapsedCallback();
}

/* ------------------------------------------------------------------ *
 * UART1 —— 控制总线接收，向量 4，寄存器组 1（与 COM_TIMER 同级，互不抢占）
 * ------------------------------------------------------------------ */
void CONTROL_UART_IRQHandler(void) INTERRUPT(CONTROL_UART_VECTOR) USING(1)
{
    escSerialRxIsr();
}

/* ------------------------------------------------------------------ *
 * ADC —— 电流 / 母线电压，向量 5，寄存器组 3
 * ------------------------------------------------------------------ */
void ADC_IRQHandler(void) INTERRUPT(ADC_SAMPLE_VECTOR) USING(3)
{
    ADC_IRQHandler_body();
}

/* ------------------------------------------------------------------ *
 * TMR4 —— 20kHz 主循环，向量 20，寄存器组 0（独占，最高优先级）
 *
 * ⚠ tenKhzRoutine() 由 AM32 移植代理定义在 app/Src/main.c。
 *   它是本工程最大的 ISR 预算风险（设计书 §7 风险 1）：
 *   40MHz 1T 模式下 50µs 窗口，tenKhzRoutine 是 220 行 32 位 PID + 3 次 map()。
 *   实测超标时**只能**加大 PID_LOOP_DIVIDER（降 PID 频率），
 *   不得改 PID 增益。
 * ------------------------------------------------------------------ */
void TWENTY_KHZ_IRQHandler(void) INTERRUPT(TWENTY_KHZ_VECTOR) USING(0)
{
    extern void tenKhzRoutine(void);
    tenKhzRoutine();
}

/* ------------------------------------------------------------------ *
 * 比较器 —— BEMF 过零，向量 21，寄存器组 2
 *
 * 上游 main.c 的 interruptRoutine()：滤波若干次、屏蔽中断、记 thiszctime、
 * 归零 INTERVAL_TIMER、装 COM_TIMER。
 * ⚠ 手册 §19.3.1：CMPIF 必须由软件清零，而且因为 CMPIF 是**锁存**的
 *   （手册没说会自动清），所以必须先在 maskPhaseInterrupts() 里
 *   PIE=NIE=0 再清标志 —— 那个宏已经含了这个顺序。
 *   只清标志不清边沿使能的话，换相瞬间的比较器抖动会立刻重新置位
 *   CMPIF，表现为「每个换相步多一次过零」。
 *
 * ⚠ 与 Icey 的差别：Icey 走 P4.1 的 I/O 口中断（向量 41，必须借
 *   USER_VECTOR=13 写汇编跳板）；本工程走比较器自身中断，触发源与
 *   getCompOutputLevel() 读的是同一个 CMPRES，少一层不一致风险。
 *   详见 commutate.h。
 * ------------------------------------------------------------------ */
void CMP_IRQHandler(void) INTERRUPT(BEMF_COMP_VECTOR) USING(2)
{
    extern void interruptRoutine(void);
    interruptRoutine();
}
