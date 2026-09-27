#ifndef INPUT_H
#define INPUT_H

#include "mcu.h"
#include "common.h"

/* MCU 层输入接口。
   本移植为「纯串口控制」：网表（docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel）
   上 U1/U5 两颗 AI8051U 的引脚已全部分配完毕，没有任何 DShot / PPM / PWM
   输入捕获引脚，因此这些接口全部退化为空实现（实现在 input.c）。
   节流值唯一来源是控制串口，由 app/Src/esc_control.c 写入 newinput。 */
extern void receiveDshotDma(void);
extern void sendDshotDma(void);
extern void computeDshotDMA(void);
extern void receiveDmaBuffer(void);
extern void resetInputCaptureTimer(void);
extern void setInputPolarityRising(void);
extern void enableHalfTransferInt(void);
extern void setInputPullUp(void);
extern void setInputPullDown(void);
extern void setInputPullNone(void);
extern char getInputPinState(void);

#endif /* INPUT_H */
