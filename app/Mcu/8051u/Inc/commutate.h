/*
 * commutate.h —— 比较器零交叉 HAL 契约（阶段 2：纯硬件部分）
 *
 * 零交叉走比较器自身中断（向量 21，Task 3）：正端随浮空相切
 * （CMPEXCFG = PHASE_A/B/C_COMP），负端固定合成中点通路，输出经
 * CMPO_S = 1 路由到 P4.1。BEMF 脚不是 ADC 输入脚，没有 ADC 退路。
 *
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Inc/commutate.h
 *
 * 本阶段只放不依赖 AM32 全局量的三条宏：
 *   maskPhaseInterrupts / enableCompInterrupts / getCompOutputLevel
 * 选相切换（changeCompInput）、commutate、zcfoundroutine、getBemfState
 * 与全部换相状态量随 commutate.c 在 Task 4 与 AM32 核心一起落地。
 */
#ifndef INC_8051U_COMMUTATE_H_
#define INC_8051U_COMMUTATE_H_

#include "mcu.h"
#include "nstdint.h"

#define getCompOutputLevel()  (CMPRES)
#define maskPhaseInterrupts() (P4INTE &= (unsigned char)~0x02)
#define enableCompInterrupts() (P4INTE |= 0x02)

extern void changeCompInput(uint8_t phase);
extern void getBemfState(void);
extern void zcfoundroutine(void);
extern void interruptRoutine(void);

#endif /* INC_8051U_COMMUTATE_H_ */
