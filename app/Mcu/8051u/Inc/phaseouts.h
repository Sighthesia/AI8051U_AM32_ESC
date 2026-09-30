/*
 * phaseouts.h —— 六步换相的相输出 + 制动 / 滑行 / 正弦模式
 *
 * 契约形状对齐 docs/ref/AM32/Mcu/g431/Inc/phaseouts.h（comStep 是**函数**）。
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/phaseouts.c
 *
 * 归属：代理 A（硬件层）。
 */
#ifndef INC_8051U_PHASEOUTS_H_
#define INC_8051U_PHASEOUTS_H_

#include "main.h"
#include "targets.h"

/* ------------------------------------------------------------------ *
 * comp_pwm：低边是否也用互补 PWM 斩波
 *
 * Icey 直接读 `eepromBuffer.eeppack.comp_pwm`，把硬件层和 AM32 的参数结构
 * 绑死了。本工程改成硬件层自己的运行期变量，AM32 移植层在
 * loadEEpromSettings() 里写一行 `HAL_COMP_PWM = eepromBuffer.eeppack.comp_pwm;`
 * 即可 —— 硬件层不必 include eeprom.h，两边可以独立编译。
 * ------------------------------------------------------------------ */
extern uint8_t HAL_COMP_PWM;   /* 1 = 互补（带死区的回馈斩波），0 = 仅高边斩波 */

/* 上游 comStep() 的 step 是 **1 基**（AM32 main.c: `char step = 1;`，回绕到 6）。
 * Icey 用的是 0 基数组下标 + 函数指针表，与上游不一致；
 * 这里采用上游的 1 基 switch，同时导出 6 个相函数便于单测。 */
extern void comStep(int newStep);

extern void phaseAB(void);   /* A 高边斩波, C 悬空, 监视 BEMF(C) */
extern void phaseCB(void);   /* C 高边斩波, A 悬空, 监视 BEMF(A) */
extern void phaseCA(void);   /* C 高边斩波, B 悬空, 监视 BEMF(B) */
extern void phaseBA(void);   /* B 高边斩波, C 悬空, 监视 BEMF(C) */
extern void phaseBC(void);   /* B 高边斩波, A 悬空, 监视 BEMF(A) */
extern void phaseAC(void);   /* A 高边斩波, B 悬空, 监视 BEMF(B) */

extern void allOff(void);            /* 三相全悬空（滑行） */
extern void fullBrake(void);         /* 短接三相下管 —— 见 phaseouts.c 的警告 */
extern void allpwm(void);            /* stepper_sine 用：三相全斩波 */
extern void twoChannelForward(void); /* A+C 斩波 */
extern void twoChannelReverse(void); /* B 斩波 */
extern void proportionalBrake(void); /* 三相下边按 duty 斩波，上边关断 */

#endif /* INC_8051U_PHASEOUTS_H_ */
