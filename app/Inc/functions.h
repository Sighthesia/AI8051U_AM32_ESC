/*
 * functions.h —— 通用小函数（映射 / 绝对差 / 延时 / CRC8）
 *
 * 上游蓝本：docs/ref/AM32/Inc/functions.h
 * 归属：代理 B（AM32 源移植层）。
 *
 * 与上游的差异：
 *   1. getAbsDif 的两个形参从 `int` 改成 `int32_t`。上游的 int 在 ARM 上是
 *      32 位，而 main.c 的调用方传进来的是 uint32_t（last_average_interval /
 *      average_interval）。C251 的 int 只有 16 位，照抄会把 65535 级的时间
 *      差截成负数。仅类型宽度变化，函数体逐字不变。
 *   2. 删掉 ARTERY / MCU_AT421 / MCU_AT415 的 gpio_mode_* —— 那是别的芯片的
 *      寄存器组操作，本板 gpio_mode_set() 是宏，在 main.h 里。
 *   3. 补上 get_crc8 / update_crc8 的声明：上游把它们放在 functions.c 里当
 *      静态以外的东西用（kiss_telemetry.c 用 extern 声明），这里给正式声明，
 *      免得每个使用者都自己 extern。
 */
#ifndef INC_FUNCTIONS_H_
#define INC_FUNCTIONS_H_

#include "main.h"
#include "nstdint.h"
#include "targets.h"

/* uint32_t / int32_t：与上游 `int`（ARM 上 32 位）等宽，见文件头说明 */
uint32_t getAbsDif(int32_t number1, int32_t number2);

/* long 在 C251 上是 32 位，与 ARM 一致，map() 的标度不需要额外处理 */
long map(long x, long in_min, long in_max, long out_min, long out_max);

/* 纯软件忙等延时，不占用任何定时器（理由见 functions.c 里的说明） */
void delayMicros(uint32_t micros);
void delayMillis(uint32_t millis);

/* X.Over 8 位 CRC，KISS / AM32 串口协议共用 */
uint8_t update_crc8(uint8_t crc, uint8_t crc_seed);
uint8_t get_crc8(uint8_t *buf, uint8_t bufLen);

#endif /* INC_FUNCTIONS_H_ */
