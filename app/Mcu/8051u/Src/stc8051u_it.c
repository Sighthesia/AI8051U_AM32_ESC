/*
 * stc8051u_it.c —— 中断服务程序
 *
 * ⚠ 全部向量都在 0..31，**不需要任何汇编跳板**。向量 n 落在
 *   程序基址 + 8n + 3（uvproj 的 INTVECTOR(0x0000)，程序基址 0xFF0000）。
 *   厂商头 stc8051u_32bit.h 的标注可反证：
 *     TMR0_VECTOR 1 //000BH  → 0 + 8*1 + 3 = 0x0B ✓
 *     UART1_VECTOR 4 //0023H → 0 + 8*4 + 3 = 0x23 ✓
 *     ADC_VECTOR 5   //002BH → 0 + 8*5 + 3 = 0x2B ✓
 *     TMR4_VECTOR 20 //00A3H → 0 + 8*20 + 3 = 0xA3 ✓
 *     CMP_VECTOR 21  //00ABH → 0 + 8*21 + 3 = 0xAB ✓
 *   编译后核对：grep '?PR?IV?' app/Listings/AM32_AI8051U.map
 *
 * Task 4 boundary: ISR performs only required flag/HAL work and enters the
 * AM32 callbacks. No ISR path performs UART transmission.
 */
#include "stc8051u_it.h"
#include "main.h"
#include "targets.h"
#include "adc.h"
#include "uart.h"
#include "common.h"
#include "peripherals.h"
#include "commutate.h"
#include "minimal_engine.h"

/* 寄存器组分配（每次改动都要重新核对）：
 *
 *   8051 中断进入时硬件压栈当前寄存器组、返回时弹栈还原，Keil 的
 *   `USING(n)` 还会额外生成一组 `PUSH`/`POP`，因此**嵌套中断之间共用
 *   一个寄存器组是安全的**。
 *
 *     ISR              外设        向量  bank  优先级  优先级位写法
 *     ----------------  ----------  ----  ----  ------  --------------------------
 *     CMP_IRQ          比较器      21    2     3      PCMP=1,  PCMPH=1
 *     COM_TIMER_IRQ    TMR0 换相   1     0     3      PT0=1,   PT0H=1
 *     ADC_IRQ          ADC         5     1     2      PADC=1, PADCH=0
 *     CONTROL_UART_IRQ UART1        4     1     2      PS=0,   PSH=1
 *     TWENTY_KHZ_IRQ   TMR4 20kHz   20    2     **0**  ⚠ TMR4 **没有优先级位**
 *
 *   ✅ bank 2 被 CMP(3 级) 与 TMR4(固定 0 级) 共用是**正确的，不要改**。
 *   ⚠⚠ ISR 里**不许调会开中断的函数** —— 同级同组的前提必须「不同时
 *      开中断」。
 */

/* TMR0 —— 换相定时器（COM_TIMER），向量 1，寄存器组 0
 *
 * ⚠ TF0 由硬件在向量时自动清零（8051 架构），所以这里不用清。
 *   SET_AND_ENABLE_COM_INT() 装值同时显式清 TF0 —— 那一侧才是需要清的
 *   地方（装值与开中断之间不能留着一个待处理的溢出）。
 *   Task 4 在这里接入 PeriodElapsedCallback()。 */
void COM_TIMER_IRQHandler(void) INTERRUPT(COM_TIMER_VECTOR) USING(0)
{
#if ESC_MINIMAL_ENGINE
    minimalEngineCommutationTimer();
#else
    PeriodElapsedCallback();
#endif
}

/* UART1 —— 控制总线收发，向量 4，寄存器组 1（与 ADC 同级，互不抢占） */
#if !ESC_MINIMAL_ENGINE
void CONTROL_UART_IRQHandler(void) INTERRUPT(CONTROL_UART_VECTOR) USING(1)
{
    uart1IsrBody();
}
#endif

/* ADC —— 电流 / 母线电压，向量 5，寄存器组 1 */
#if !ESC_MINIMAL_ENGINE
void ADC_IRQHandler(void) INTERRUPT(ADC_SAMPLE_VECTOR) USING(1)
{
    ADC_IRQHandler_body();
}
#endif

/* TMR4 —— 20kHz 主循环，向量 20，寄存器组 2（⚠ 与 CMP 同组，见上方表）
 *
 * Task 4 在这里接入 tenKhzRoutine()。
 * ⚠ 加东西时声明一律放在所有语句之前（C251 是严格 C89）。 */
void TWENTY_KHZ_IRQHandler(void) INTERRUPT(TWENTY_KHZ_VECTOR) USING(2)
{
    T4IF = 0;
#if ESC_MINIMAL_ENGINE
    minimalEngineTick();
#else
#if ESC_TMP_PROD_CONSOLE
    P31 = 1;                     /* temporary ISR occupancy envelope probe */
#endif
    tenKhzRoutine();
#if ESC_TMP_PROD_CONSOLE
    P31 = 0;
#endif
#endif
}

/* 比较器 —— BEMF 过零，向量 21，寄存器组 2。
 * CMPCR1.PIE/NIE 控制本外设中断；P4INTE 是独立 GPIO 中断，保持关闭。
 * 先屏蔽并清锁存 CMPIF，再运行 AM32 滤波。滤波早退负责重武装同一
 * 预期边沿；确认过零则保持屏蔽，之后由换相定时链选择并重武装下一沿。 */
void CMP_IRQHandler(void) INTERRUPT(BEMF_COMP_VECTOR) USING(2)
{
    /* Disable both comparator edges before clearing the latched flag and
     * letting AM32 snapshot/re-arm the next expected edge. */
    maskPhaseInterrupts();
    CMPIF = 0;
#if ESC_MINIMAL_ENGINE
    minimalEngineComparatorEdge();
#else
    interruptRoutine();
#endif
}
