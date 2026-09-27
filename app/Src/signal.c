/*
 * signal.c
 *
 * AM32 2.21 输入通道骨架。蓝本：docs/ref/AM32/Src/signal.c @ v2.21
 *
 * 本移植为「纯串口控制」：网表（docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel）
 * 上 U1/U5 两颗 AI8051U 的引脚已全部分配完毕，没有任何 DShot / PPM / PWM
 * 输入捕获引脚可用，因此 2.21 的全部输入解码通道退化为空实现。
 *
 * 节流值的唯一来源是控制串口（P1.6 RX / P1.7 TX），由
 * app/Src/esc_control.c 解析帧后写入 newinput。
 *
 * 相关状态量（inputSet / dshot / servoPwm / send_telemetry / crawler_mode）
 * 在 2.21 中由 main.c 定义，此处不重复定义。
 */
#include "signal.h"
#include "common.h"
#include "dshot.h"

/* 无输入捕获通道：这些入口保留是为了满足 main.c 的编译契约 */
void computeMSInput(void) {}
void computeServoInput(void) {}
void transfercomplete(void) {}
void checkDshot(void) {}
void checkServo(void) {}
void detectInput(void) {}
