/*
 * input.h —— 节流输入捕获
 *
 * ⚠ 本板**没有**任何 DShot / PPM / 舵机输入引脚（网表确认，P0.0-P0.5 全是
 *   三相栅极驱动，P1.6/P1.7 是控制总线）。设计书 §5.2.6 因此把节流来源改成
 *   上游自带的 USE_ADC_INPUT 路线，newinput 由串口解析器在 1000..2000
 *   （µs 标度）产出。
 *
 * 本文件因此只提供**空桩**，作用是让上游 main.c 里
 * `setInputPolarityRising() / setInputPullDown() / resetInputCaptureTimer() …`
 * 这些调用能编译、能链接，不会因为缺符号而失败。
 *
 * 契约形状对齐 docs/ref/AM32/Mcu/v203/Inc/IO.h。
 * 归属：代理 A（硬件层）。
 */
#ifndef INC_8051U_INPUT_H_
#define INC_8051U_INPUT_H_

#include "main.h"
#include "targets.h"

/* 没有任何输入捕获外设在跑。getInputPinState() 恒返回 0，
 * 即「油门未输入」，这样上游的 armed / inputSet 逻辑会停在安全侧。 */
#define getInputPinState()          (0)

extern void setInputPolarityRising(void);
extern void setInputPullDown(void);
extern void setInputPullUp(void);
extern void setInputPullNone(void);
extern void enableHalfTransferInt(void);
extern void resetInputCaptureTimer(void);
extern void transfercomplete(void);
extern void changeToOutput(void);
extern void changeToInput(void);
extern void receiveDshotDma(void);
extern void sendDshotDma(void);

#endif /* INC_8051U_INPUT_H_ */
