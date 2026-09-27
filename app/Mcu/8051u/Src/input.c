/*
 * input.c
 *
 * AI8051U 输入层空实现。
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/input.c
 *       docs/ref/AM32/Mcu/g071/Src/IO.c（MCU 层输入接口签名）
 *
 * 本移植为「纯串口控制」：网表无 DShot / PPM / PWM 输入引脚，
 * 所有输入捕获接口退化��空实现，节流值由 esc_control.c 注入 newinput。
 */
#include "input.h"
#include "common.h"
#include "targets.h"

/* out_put / ushot / buffersize 不在 2.21 main.c 中定义，由本文件提供；
   play_tone_flag / brushed_direction_set / return_to_center 等已由 main.c 定义。 */
volatile char out_put = 0;
char ushot = 0;
uint8_t buffersize = 32;

void receiveDshotDma(void) {}
void sendDshotDma(void) {}
void computeDshotDMA(void) {}
void receiveDmaBuffer(void) {}
void resetInputCaptureTimer(void) {}
void setInputPolarityRising(void) {}
void enableHalfTransferInt(void) {}
void setInputPullUp(void) {}
void setInputPullDown(void) {}
void setInputPullNone(void) {}

/* 无信号引脚可读 */
char getInputPinState(void) { return 0; }
