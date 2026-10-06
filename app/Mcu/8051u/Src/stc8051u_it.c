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
/* 寄存器组分配说明（每次改动都要重新核对这张表）：
 *
 *   8051 中断进入时硬件压栈当前寄存器组、返回时弹栈还原，Keil 的 `USING(n)`
 *   还会额外生成一组 `PUSH`/`POP`，因此**嵌套中断之间共用一个寄存器组是安全的**。
 *   曾有「共用组必须同级，否则互相踩烂寄存器」的错误结论（见
 *   .skills/8051-isr-register-bank-sharing.md），不要再拿它当依据挪 bank。
 *   本工程 5 个 ISR、4 个寄存器组，「全部独占」本来也做不到。
 *   优先级位（手册 §13.3 查询次序表 + §13.4.3 优先级寄存器，位对写作
 *   (PxH, Px)：10→2 级、11→3 级）：
 *
 *     ISR              外设        向量  bank  优先级  优先级位写法
 *     ----------------  ----------  ----  ----  ------  --------------------------
 *     CMP_IRQ          比较器      21    2     3      PCMP=1,  PCMPH=1
 *     COM_TIMER_IRQ    TMR0 换相   1     0     3      PT0=1,   PT0H=1
 *     ADC_IRQ          ADC         5     1     2      PADC=1, PADCH=0（位对 01）
 *     CONTROL_UART_IRQ UART1        4     1     2      PS=0,   PSH=1
 *     TWENTY_KHZ_IRQ   TMR4 20kHz   20    2     **0**  ⚠ TMR4 **没有优先级位**
 *
 *   ⚠⚠ 手册 §13.3 表：Timer2 / INT2 / INT3 / **Timer3** / **Timer4** 这五个
 *     源**没有优先级控制位，硬件固定 0 级（最低）**。厂商头
 *     stc8051u_32bit.h 只给了位地址没写归属，归属必须查手册：
 *       PX4 / PX4H = IP2^4 / IP2H^4   → **INT4**（向量 16），不是 Timer4
 *       PS3 / PS3H = IP3^0 / IP3H^0   → **UART3**（向量 17），不是 Timer3
 *       PS4 / PS4H = IP3^1 / IP3H^1   → **UART4**（向量 18），不是 Timer4
 *     2026-10-03 之前 debug_uart.c 给 TMR3 写 PS3/PS3H、把 PX4 当成 TMR4 的
 *     位，两处都写错了 —— 前者改的是根本没使能的 UART3 的优先级，后者改的是
 *     INT4 的优先级。软件 UART 的 INT4 + TMR3 因此**都固定 0 级**，与同样固定
 *     0 级的 TMR4（占每 50µs 中的 27~55µs）**彼此无法抢占**：起始边沿最多被
 *     压掉一整个 ISR 时长，而起始位只有 52µs。TMR3 的饥饿没有任何寄存器位能
 *     修，软件 UART 在结构上就不可用。调试控制台已改走硬件 UART1。
 *
 *   ✅ bank 2 被 CMP(3 级) 与 TMR4(固定 0 级) 共用是**正确的，不要改**。
 *     曾一度把它当成隐患、打算把 TWENTY_KHZ_IRQHandler 挪到 bank 3 ——
 *     **那个判断是错的**。8051 中断进入时硬件压栈当前寄存器组、返回时弹栈还原，
 *     Keil 的 USING(n) 还会再生成一组 PUSH/POP，所以**嵌套中断共用一个寄存器组
 *     是安全的**，被抢占者的 R0..R7 不会丢。8051 真正的经典坑是中断与**主程序
 *     代码**共用一组。实测也支持：板上两者一直共用 bank 2 在跑，20kHz 循环的
 *     计数器单调递增、电压与电芯数正确。
 *     ⚠ 真正要盯的是 ISR 里**不许调会开中断的函数** —— 上游 playInputTune()
 *       第一行就 __disable_irq()，这正是它安全的原因。
 *
 *   ⚠ 同级同组的只有 bank 1（ADC 与 UART1 都是 2 级）→ 互不抢占，安全。
 *     换相链内部 CMP(3) 与 TMR0(3) 也是同级，CMP 的寄存器在 bank 2、
 *     TMR0 在 bank 0，本来就互不影响。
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

/* ------------------------------------------------------------------ *
 * TMR4 —— 20kHz 主循环，向量 20，寄存器组 2（⚠ 与 CMP 同组，见上方分配表）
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
#if ESC_BRINGUP_LED && !ESC_ISR_TIMING_PROBE
    /* P3.0 存活心跳的分频计数器。⚠⚠ 它**必须和上面的 extern 一起**放在
     *   所有语句之前 —— 它的 #if 块在 motorTestTick() 之后，只要上面多出
     *   任何一个语句（例如 ESC_DEBUG_UART_ENABLE 打开时的 debugUartTick()），
     *   这个 `static` 声明就会变成「语句之后的声明」并报 error C25。
     *   counters 必须 volatile，否则会被当成常量折叠掉。 */
    static volatile uint16_t hb_div = 0;
#endif

    motorTestTick();
    /* ⚠ 2026-10-04：这里原来有一句 `debugUartTick()`（1 Hz 信标的计数器），
     *   **删掉了**。它是「没收到请求就发字节」这条主动发言路径的一环，
     *   而 CN3 上两颗 MCU 的 TX 经 BAT54 二极管或，两片都发就叠加成乱码。
     *   删掉之后本 ISR 里再没有任何调试口的动作 —— 换相链与诊断彻底解耦。
     *
     * ⚠ 上面 hb_div 那段注释提到的「只要上面多出任何一个语句，static 声明
     *   就会变成『语句之后的声明』并报 error C25」这个坑，现在少了一个触发
     *   源，但 hb_div 本身**必须**继续留在所有语句之前（C251 是严格 C89）。 */
#if ESC_BRINGUP_LED && !ESC_ISR_TIMING_PROBE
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
     * 分频：20kHz ÷ 1250 = 16Hz 翻转率 → 62.5ms 半周期 → **8Hz 方波**。 */
    if (++hb_div >= 1250u) {
        hb_div = 0;
        HEARTBEAT_LIVE_PIN = !HEARTBEAT_LIVE_PIN;
    }
#endif
#if ESC_ISR_TIMING_PROBE
    /* ⚠⚠ 20kHz ISR 占空比探针（ESC_ISR_TIMING_PROBE，只由 timing profile
     *   打开）。这**只**是一个编译期 gated 的 P3.0 高脉冲，包住 tenKhzRoutine()：
     *   不写 PWM / 比较器 / ADC / UART，不碰任何 AM32 状态，不改 PID。
     *   示波器上 P3.0 的高脉冲宽度 = 20kHz 窗口被 ISR 吃掉多少，
     *   周期必须是 50µs。见 docs/bringup/ai8051u-am32-validation.md §3。
     *
     * ⚠ 与上面的 8Hz 存活心跳**互斥**（两处都是 `ESC_BRINGUP_LED &&
     *   !ESC_ISR_TIMING_PROBE`）：否则 hb_div 分频和这个探针会同时驱动
     *   P3.0，量到的是一个既非 8Hz 也非 ISR 占空比的合成波形。
     *
     * ⚠ 探针的高电平覆盖的是 tenKhzRoutine() 本身，不含 ISR 进出开销
     *   （约 40–70 时钟）。所以示波器读数是**下界**，真实占用略高一点；
     *   结论看「离 50µs 还有多远」，不要把读数当成精确周期数。 */
    HEARTBEAT_LIVE_PIN = 1;
#endif
    tenKhzRoutine();
#if ESC_ISR_TIMING_PROBE
    HEARTBEAT_LIVE_PIN = 0;
#endif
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
