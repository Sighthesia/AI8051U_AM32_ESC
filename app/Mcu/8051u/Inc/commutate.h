/*
 * commutate.h —— 比较器零交叉 HAL 契约（阶段 2：纯硬件部分）
 *
 * 零交叉走比较器自身中断（向量 21，Task 3）：正端随浮空相切
 * （CMPEXCFG = PHASE_A/B/C_COMP），负端固定合成中点通路，输出经
 * CMPO_S = 1 路由到 P4.1。BEMF 脚不是 ADC 输入脚，没有 ADC 退路。
 *
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Inc/commutate.h
 *
 * maskPhaseInterrupts/enableCompInterrupts 控制 CMPCR1.PIE/NIE；AM32
 * rising=1 时启用负沿 NIE，否则启用正沿 PIE。CMP_IRQHandler 屏蔽并清
 * CMPIF 后调用 interruptRoutine：滤波早退重武装当前预期沿，确认过零则
 * 保持屏蔽，待换相链选好下一相和方向后重武装。P4INTE 始终关闭。
 */
#ifndef INC_8051U_COMMUTATE_H_
#define INC_8051U_COMMUTATE_H_

#include "mcu.h"
#include "nstdint.h"

#define getCompOutputLevel()  (CMPRES)
/* The CMP peripheral owns vector 21; P4INTE only controls the routed P4.1
 * GPIO interrupt and remains disabled. AM32 rising=1 means the comparator
 * output is expected to fall next, so arm NIE; otherwise arm PIE. */
#define maskPhaseInterrupts() do { PIE = 0; NIE = 0; } while (0)
#if ESC_MINIMAL_ENGINE
extern volatile uint8_t minimal_rising;
#define enableCompInterrupts() do { \
    PIE = (minimal_rising ? 0 : 1); \
    NIE = (minimal_rising ? 1 : 0); \
} while (0)
#else
#define enableCompInterrupts() do { \
    PIE = (rising ? 0 : 1); \
    NIE = (rising ? 1 : 0); \
} while (0)
#endif

extern void changeCompInput(uint8_t phase); /* 屏蔽/清旧事件后切浮空相 */
extern void getBemfState(void);
extern void zcfoundroutine(void);
extern void interruptRoutine(void);

#endif /* INC_8051U_COMMUTATE_H_ */
