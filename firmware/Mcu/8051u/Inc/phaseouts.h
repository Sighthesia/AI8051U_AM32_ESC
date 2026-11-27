/*
 * phaseout.h
 *
 *  Created on: 2024年12月1日
 *      Author: 17263
 */

#ifndef INC_PHASEOUT_H_
#define INC_PHASEOUT_H_

#include "mcu.h"

typedef void(phaseFUNC_t)(void);

/* 表保留自己的名字，现有调用点（sounds.c）仍是表查找。 */
extern phaseFUNC_t* comStepTable[6];

/* AM32 2.21 的 main.c 调用 comStep(step)，参数是 1..6 的步号。
 * 上游用 switch 实现，这里用表查找。参数是 char，越界必须挡掉，
 * 否则会把未定义的相组合加到桥上。 */
extern void comStep(char newStep);

extern void phaseAB(void);
extern void phaseCB(void);
extern void phaseCA(void);
extern void phaseBA(void);
extern void phaseBC(void);
extern void phaseAC(void);


extern void allOff(void);
extern void fullBrake(void);
extern void allpwm(void);
extern void twoChannelForward(void);
extern void twoChannelReverse(void);
extern void proportionalBrake(void);



#endif /* INC_PHASEOUT_H_ */
