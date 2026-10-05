/*
 * commutate.h —— BEMF 比较器（零交叉检测）的硬件层
 *
 * 契约形状对齐 docs/ref/AM32/Mcu/v203/Inc/comparator.h + g431 的同名文件。
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/commutate.c
 *
 * ⚠ 职责边界（本工程与 Icey 的关键差别）
 *
 *   Icey 把 commutate() / interruptRoutine() / PeriodElapsedCallback() /
 *   getBemfState() / zcfoundroutine() / advanceincrement() / startMotor()
 *   全部搬进了 Mcu/8051u/Src/commutate.c，因为 Icey 改造过 AM32 的文件划分。
 *
 *   本工程按设计书 §5.1「main.c 里的函数体不许改逻辑」，这些算法函数仍然
 *   由 AM32 移植代理放在 app/Src/main.c。所以本文件**只提供比较器硬件层**，
 *   状态变量一律 extern 声明（定义在 app/Src/main.c），
 *   避免与移植层产生重复符号。
 *
 *   因此这里不提供：commutate / interruptRoutine / PeriodElapsedCallback /
 *                 getBemfState / zcfoundroutine / advanceincrement / startMotor
 *
 * 归属：代理 A（硬件层）。
 */
#ifndef INC_8051U_COMMUTATE_H_
#define INC_8051U_COMMUTATE_H_

#include "main.h"
#include "targets.h"

/* ------------------------------------------------------------------ *
 * 零交叉中断源：**比较器自身的中断（向量 21，CMP_VECTOR）**
 *
 * Icey 用的是 P4.1 的 I/O 口中断（向量 41，P4INT_VECTOR）。手册 §14.2 的
 * 范例明确写着「由于中断向量大于 31，在 KEIL 中无法直接编译，必须借用第 13 号
 * 中断入口地址」—— 也就是 Icey 必须额外写一个汇编跳板（interrupt_vectors.asm）。
 *
 * 本工程改用比较器自己的中断，理由有两条：
 *   1) 向量 21 < 32，C251 直接 `interrupt 21` 就能编，**不需要任何汇编跳板**
 *      （设计书 §4.6 的目标）。
 *   2) 触发源与 getCompOutputLevel() 读的是同一个信号（CMPRES），
 *      少一层「CMPO_S 路由 + INVCMPO 极性」的不一致风险。
 *      Icey 走 P4.1 时，触发沿取决于 INVCMPO / CMPO_S / CMPOE 三处设置，
 *      任何一处没配对都会表现为「轮询看得到过零、中断却不来」。
 *
 * P4.1（= CMPO_S=1 时的比较器输出）仍然输出，网表上接 LED1，
 * 调试时可用示波器直接看。P4INTE / P4IM0 / P4IM1 已在 main.h 里定义好，
 * 供需要切回 I/O 口中断时使用（默认不使能）。
 * ------------------------------------------------------------------ */

/* 比较器结果（手册 §19.3.1：CMPRES 只读，0 = CMP+ < CMP-，且是数字滤波后的）
 * ⚠ 上游 main.c 的 getBemfState() 写的是 `!getCompOutputLevel()`（极性已翻转），
 *   这里返回未取反的 CMPRES，与上游取反的用法配套。 */
#define getCompOutputLevel()    (CMPRES)

/* 屏蔽 / 恢复过零中断。
 * mask 用 PIE=NIE=0 而不是只清标志：CMPIF 是锁存的，单纯清标志会在
 * 当前比较器输出电平仍满足条件时立刻重新置位（手册 §19.3.1 只说
 * 「必须用户软件清零」，没说会自动清），所以必须先关边沿使能。 */
#define maskPhaseInterrupts()   (PIE = 0, NIE = 0, CMPIF = 0)
#define enableCompInterrupts()  (CMPIF = 0)

/* 选过零沿。手册 §19.3.1：PIE = 上升沿中断使能，NIE = 下降沿中断使能。
 * 切换沿之前先关掉两边沿并清标志，否则换相瞬间的比较器抖动会立刻误触发。 */
#define ENABLE_RISE_INTERRUPT() (NIE = 0, CMPIF = 0, PIE = 1)
#define ENABLE_FALL_INTERRUPT() (PIE = 0, CMPIF = 0, NIE = 1)

/* 切到下一个相的 BEMF 输入。相函数（phaseouts.c）在换相时已经把
 * CMPEXCFG 选好了浮空相，这里只负责选沿。 */
extern void changeCompInput(void);

/* ------------------------------------------------------------------ *
 * 供 AM32 移植层（app/Src/main.c）使用的状态变量
 *
 * 全部在 app/Src/main.c 里定义（与上游 2.21 的文件划分一致，
 * 见 docs/ref/AM32/Src/main.c:420-570）。这里只声明，不要在这里定义。
 *
 * changeCompInput() 实际只需要 step 与 rising；其余列出是为了给移植层
 * 一份「换相状态都在哪」的索引。
 * ------------------------------------------------------------------ */
extern volatile char   rising;              /* 1 = 等上升沿，0 = 等下降沿 */
/* ⚠ step / old_routine 跨执行上下文：step 由 TMR0 中断的 commutate() 前进，
 *   同时被 main() 的正弦启动与 advanceincrement() 读写；old_routine 由
 *   main() 与 TMR0 中断的 commutate() 写，被 TMR0 的 PeriodElapsedCallback()
 *   与 TMR4 的 20kHz 循环读。缺了 volatile 就是跨 ISR 的陈旧读。
 *   见本文件下方「换相计时」那段注释与 tools/verify-isr-shared-state.py。 */
extern volatile char   step;                /* 1..6 */
extern char           forward;
extern volatile char   old_routine;
extern char           prop_brake_active;
extern volatile char  zcfound;
extern uint8_t        desync_happened;
extern uint8_t        filter_level;
extern uint8_t        stuckcounter;
/* ⚠ 跨两个中断上下文：TMR4 的 20kHz 循环调 getBemfState() 累加它、
 *   TMR0 中断的 commutate() 清零它，两个都不读主循环的中间值。 */
extern volatile uint8_t        bemfcounter;
extern uint8_t        min_bemf_counts_up;
extern uint8_t        min_bemf_counts_down;
extern uint8_t        bemf_timeout;
extern uint8_t        bemf_timeout_happened;
extern uint8_t        bad_count;
extern uint8_t        bad_count_threshold;
extern uint8_t        temp_advance;
extern uint8_t        auto_advance_level;
extern uint8_t        stepper_sine;
extern uint8_t        changeover_step;
/* ⚠⚠ 下面这批「换相计时」状态全部是**跨执行上下文**的，volatile 不是
 *   风格问题而是必需项：写者与读者分属不同的中断或主循环。
 *
 *   lastzctime / thiszctime 由 CMP 中断的 interruptRoutine() 写、被 TMR0
 *   中断的 PeriodElapsedCallback() 读；waitTime 反过来，由 TMR0 写、被
 *   CMP 读并装进换相定时器；commutation_interval 由 TMR0 写、被 TMR4 的
 *   20kHz 循环（失速保护）读；commutation_intervals[] 由 commutate() 写、
 *   被 main() 读来算 e_com_time。
 *
 *   缺了 volatile，C251 可以把值留在寄存器里跨过整个 50µs 窗口或跨过
 *   一次 ISR 返回，换相时序就会用上一轮的间隔。
 *
 *   定义全在 app/Src/main.c，每一处的 extern 视图（含 app/Inc/dshot.h 的
 *   commutation_interval）必须与定义逐字一致，否则 C102。
 *   由 tools/verify-isr-shared-state.py 锁住。 */
extern volatile uint16_t       lastzctime;
extern volatile uint16_t       thiszctime;
extern volatile uint32_t zero_crosses;
extern uint16_t       advance;
extern volatile uint16_t       waitTime;
extern volatile uint32_t average_interval;
extern uint32_t       last_average_interval;
extern volatile uint16_t       commutation_interval;
extern volatile uint16_t       commutation_intervals[6];
extern uint16_t       last_commutation_interval;
extern uint16_t       step_delay;
extern int16_t        phase_A_position;
extern int16_t        phase_B_position;
extern int16_t        phase_C_position;

#endif /* INC_8051U_COMMUTATE_H_ */
