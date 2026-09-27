/*
 * commutate.h
 *
 * 蓝本：docs/ref/AM32/Inc/... @ v2.21（换相中断入口 + 平台比较器宏）
 * AM32 2.21 的换相关全局量全部由 main.c 定义，本头文件只声明算法入口。
 */

#ifndef INC_COMMUTATE_H_
#define INC_COMMUTATE_H_

#include "mcu.h"
#include "common.h"

/* BEMF 比较器通道选择（网表 A=P4.6 / B=P5.1 / C=P5.0） */
#define COMP_P46 0x00
#define COMP_P50 0x01
#define COMP_P51 0x02

#define ENABLE_RISE_INTERRUPT() 		P4IM0 |= 0x02
#define ENABLE_FALL_INTERRUPT()			P4IM0 &= ~0x02

#define getCompOutputLevel() 	(CMPRES)
#define maskPhaseInterrupts() 	P4INTE &= ~0x02
#define enableCompInterrupts() 	P4INTE |= 0x02

extern void changeCompInput(void);
extern void commutate(void);
extern void interruptRoutine(void);
extern void PeriodElapsedCallback(void);
extern void zcfoundroutine(void);
extern void getBemfState(void);

#endif /* INC_COMMUTATE_H_ */
