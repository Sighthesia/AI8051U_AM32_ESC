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

/* AM32 2.21 把换相表收进 comStep(newStep) 函数（G071 平台），
   AI8051U 移植保留「函数指针数组 + 调用入口」两种用法 */
extern phaseFUNC_t* comStepTable[6];
extern void comStep(int newStep);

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
