/*
 * input.c —— 节流输入捕获的**空桩**
 *
 * ⚠ 本板没有任何 DShot / PPM / 舵机输入引脚。网表确认：
 *   P0.0..P0.5 全是三相栅极驱动（PWMA）
 *   P1.6/P1.7 是控制总线
 *   剩下的脚在网表里悬空
 * 因此设计书 §5.2.6 把节流来源改成控制串口，newinput 由串口解析器
 * 在 1000..2000（µs 标度）产出，AM32 移植层走上游自带的 USE_ADC_INPUT 路线。
 *
 * 本文件存在的唯一目的：让上游 main.c 里的这些调用能编译、能链接。
 *   setInputPolarityRising / setInputPullDown / setInputPullUp /
 *   setInputPullNone / enableHalfTransferInt / resetInputCaptureTimer /
 *   transfercomplete / changeToOutput / changeToInput /
 *   receiveDshotDma / sendDshotDma
 * 全部空实现。getInputPinState() 在 input.h 里被定义成恒 0（油门未输入），
 * 这样上游的 armed / inputSet 逻辑停在安全侧。
 *
 * 上游契约：docs/ref/AM32/Mcu/v203/Inc/IO.h
 * 归属：代理 A（硬件层）。
 */
#include "input.h"
#include "main.h"
#include "targets.h"

void setInputPolarityRising(void) { }
void setInputPullDown(void)       { }
void setInputPullUp(void)         { }
void setInputPullNone(void)       { }
void enableHalfTransferInt(void)  { }
void resetInputCaptureTimer(void) { }
void transfercomplete(void)       { }
void changeToOutput(void)         { }
void changeToInput(void)          { }
void receiveDshotDma(void)        { }
void sendDshotDma(void)           { }
