/*
 * signal.c —— 输入捕获（**只剩状态变量，捕获逻辑全部删除**）
 *
 * 上游蓝本：docs/ref/AM32/Src/signal.c
 * 归属：代理 B（AM32 源移植层）。
 *
 * 理由见 signal.h 的文件头：本板没有 DShot / PPM / 舵机输入引脚
 * （网表：P0.0-P0.5 = 三相栅极驱动，P1.6/P1.7 = 控制总线），
 * 上游 signal.c 的每一个实质函数都从 dma_buffer[]（输入捕获 DMA 环形缓冲）
 * 读边沿时刻，那个数组在本工程不存在。节流唯一来源是控制串口
 * （app/Src/esc_serial.c）。
 *
 * 删掉：computeMSInput / computeServoInput / checkDshot / checkServo
 *       / transfercomplete
 * 保留：common.h 与 signal.h 里被 extern 的那一组状态变量 + 空 detectInput()
 *
 * ⚠ transfercomplete() 刻意不定义：硬件层 app/Mcu/8051u/Src/input.c 已经在
 *   那个位置给了空实现（上游它是 DMA 半传输/传输完成回调）。两处都定义会
 *   撞重复符号。
 */
#include "signal.h"
#include "nstdint.h"
#include "targets.h"
#include "common.h"   /* 必须最后：里面有对 targets.h 的 #undef */

int max_servo_deviation = 250;
int servorawinput;
uint16_t smallestnumber = 20000;
uint8_t enter_calibration_count = 0;
uint8_t calibration_required = 0;
uint8_t high_calibration_counts = 0;
uint8_t high_calibration_set = 0;
uint16_t last_high_threshold = 0;
uint8_t low_calibration_counts = 0;
uint16_t last_input = 0;
char ic_timer_prescaler;
char output_timer_prescaler;
uint8_t buffersize = 32;
uint8_t buffer_padding;
uint8_t average_count;
uint32_t average_signal_pulse;
uint32_t average_packet_length;
uint16_t dshot_frametime_high = 50000;
uint16_t dshot_frametime_low = 0;

/* 上游的 detectInput() 会去 dma_buffer[] 里找最小边沿间隔来猜协议
 * （DShot 还是舵机脉冲）。本板没有输入捕获，恒定不做任何判定 ——
 * eeprom 的 input_type 固定是 SERIAL_IN，节流由串口解析器喂。 */
void detectInput(void)
{
}
