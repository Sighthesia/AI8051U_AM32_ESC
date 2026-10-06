/*
 * phaseouts.h —— 六步换相输出契约（阶段 2）
 *
 * 形状对齐 docs/ref/AM32/Mcu/g431/Inc/phaseouts.h（上游函数名与签名，
 * 占空比经 SET_DUTY_CYCLE_ALL 设，不经参数传）。
 * 实现蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/phaseouts.c
 * CCER 字码依据：手册 §27.9.17（BKR = 0x88 时的输出效果表）。
 */
#ifndef INC_8051U_PHASEOUTS_H_
#define INC_8051U_PHASEOUTS_H_

#include "mcu.h"

extern void phaseAB(void);
extern void phaseCB(void);
extern void phaseCA(void);
extern void phaseBA(void);
extern void phaseBC(void);
extern void phaseAC(void);

extern void allOff(void);
extern void comStep(int newStep);
extern void fullBrake(void);
extern void allpwm(void);
extern void twoChannelForward(void);
extern void twoChannelReverse(void);
extern void proportionalBrake(void);

#endif /* INC_8051U_PHASEOUTS_H_ */
