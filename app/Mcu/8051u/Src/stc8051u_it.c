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
#if ESC_DEBUG_UART_ENABLE
#include "debug_uart.h"
#endif
#include "motor_test.h"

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
/* 寄存器组分配原则（每次改动都要重新核对这张表）：
 *
 *   8051 只在中断进入/返回时压栈/弹栈保存寄存器组，因此**共用一个寄存器组
 *   的中断必须同级**。优先级不同就会互相踩烂被抢占者的寄存器。
 *   本工程有 7 个 ISR、只有 4 个寄存器组，所以「全部独占」做不到，
 *   只能靠**把同组的中断调到同一级**来保证安全。
 *   优先级位（手册 §13.4.3，位对写作 (PxH, Px)：10→2 级、11→3 级）：
 *
 *     ISR              向量  bank  优先级   同组说明
 *     ----------------  ----  ----  -------  --------------------------------
 *     CMP_IRQ          21    2     3        与 TMR4 同组
 *     COM_TIMER_IRQ    1     0     3        独占（换相链，与零交叉同级）
 *     TWENTY_KHZ_IRQ   20    2     3        与 CMP 同组
 *     ADC_IRQ          5     1     2        与 UART1 同组
 *     CONTROL_UART_IRQ 4     1     2        与 ADC 同组
 *     DEBUG_UART_TIMER 19    3     2        与 INT4 同组
 *     DEBUG_UART_EXTI  16    3     0        ⚠ INT4 优先级位厂商头未定义，
 *                                               复位值 0，无法调整
 *
 *   ⚠ bank 3 是唯一的例外：INT4 固定 0 级、TMR3 是 2 级，不同级。
 *     之所以仍然安全：8051 里低优先级**抢占不了**高优先级，所以只可能是
 *     TMR3 打断 INT4；两者都不调用任何会开中断的函数、不存在被打断到一半的
 *     窗口。反过来（INT4 打断 TMR3）不可能发生。
 *
 *   ⚠ 同组同级的代价：换相链（CMP+TMR0）与 20kHz 循环现在同为 3 级 ——
 *     意味着零交叉**会**被 20kHz 循环抢占。反过来 20kHz 循环被换相链打断，
 *     这正是设计书 §7 要的（换相时刻优先，见 TMR4_Init 的注释）。
 */
void COM_TIMER_IRQHandler(void) INTERRUPT(COM_TIMER_VECTOR) USING(0)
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
void ADC_IRQHandler(void) INTERRUPT(ADC_SAMPLE_VECTOR) USING(1)
{
    ADC_IRQHandler_body();
}

void DEBUG_UART_EXTI_VECTOR_IRQHandler(void) INTERRUPT(DEBUG_UART_EXTI_VECTOR) USING(3)
{
#if ESC_DEBUG_UART_ENABLE
    DEBUG_UART_EXTI_IRQHandler();
#endif
}

void DEBUG_UART_TIMER_VECTOR_IRQHandler(void) INTERRUPT(DEBUG_UART_TIMER_VECTOR) USING(3)
{
#if ESC_DEBUG_UART_ENABLE
    DEBUG_UART_TIMER_IRQHandler();
#endif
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
void TWENTY_KHZ_IRQHandler(void) INTERRUPT(TWENTY_KHZ_VECTOR) USING(2)
{
    /* ⚠ 必须留在所有语句之前：C251 是严格 C89，函数体内一旦出现语句，
     *   后面再写声明会报 error C25（顺带把 tenKhzRoutine 的重定义也带出来）。 */
    extern void tenKhzRoutine(void);

    motorTestTick();
#if ESC_DEBUG_UART_ENABLE
    /* 只做计数和置位，不发送：debugUartWriteByte() 是自旋阻塞的，
     * 放进换相链里会直接毁掉零交叉时刻。 */
    debugUartTick();
#endif
#if ESC_BRINGUP_LED
    /* P3.0 存活心跳：**从 20kHz 中断里**分频出 8Hz 方波。
     *
     * 为什么挂在这里而不挂主循环：
     *   1. 主循环转速取决于电机状态，没法给出可预测的周期；示波器上量出
     *      一个「不知道多少 Hz」的方波，诊断价值接近零。
     *   2. 20kHz 是本工程的时基命脉（换相、ADC、PID 全挂在它下面）。
     *      P3.0 有方波 = 中断确实在跑；周期是 125ms = TMR4 分频对、
     *      中断没丢。这比「LED 亮着」有信息量得多。
     *   3. 这个文件是移植层，不是逐字移植契约保护的对象（main.c 才是），
     *      所以加诊断钩子不违反契约；而且整段被 ESC_BRINGUP_LED 包住，
     *      出厂固件一个字节都不生成。
     *
     * 分频：20kHz ÷ 1250 = 16Hz 翻转率 → 62.5ms 半周期 → **8Hz 方波**。
     * 计数器必须 volatile，否则会被当成常量折叠掉。 */
    static volatile uint16_t hb_div = 0;
    if (++hb_div >= 1250u) {
        hb_div = 0;
        HEARTBEAT_LIVE_PIN = !HEARTBEAT_LIVE_PIN;
    }
#endif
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
