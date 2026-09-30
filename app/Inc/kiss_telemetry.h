/*
 * kiss_telemetry.h —— KISS ESC 遥测包（**发送**方向）
 *
 * 上游蓝本：docs/ref/AM32/Inc/kiss_telemetry.h
 * 归属：代理 B（AM32 源移植层）。
 *
 * ⚠⚠ 这不是本板收帧的格式（设计书 §5b 有逐字节的说明）：
 *   本文件是 **ESC → FC** 方向，10 字节，字段是
 *   温度 / 电压 / 电流 / 消耗 / eRPM / CRC，没有帧头、没有 throttle、
 *   没有 counter。本板收的是 **FC → ESC** 方向，帧头 0x0F。
 *   收帧解析器在 app/Src/esc_serial.c，**只借本文件的 get_crc8()**。
 *
 * 与上游的差异（都是 C251 语法适配）：
 *   1. 删掉 GCC 的 `__attribute__((packed))` / `((aligned(4)))`。
 *      packed 对一个 9 个 uint8_t 的结构体本来就是空操作；aligned(4) 只是
 *      对齐提示，本工程改成 16 位对齐（结构体里最宽的成员是 uint8_t，
 *      C251 会给 2 字节对齐），对 UART 发送没有任何影响。
 *   2. kiss_telem_pkt_t 的字段访问方式不变（memcpy 不需要，直接逐字段写）。
 */
#ifndef INC_KISS_TELEMETRY_H_
#define INC_KISS_TELEMETRY_H_

#include "main.h"
#include "nstdint.h"

typedef struct {
    int8_t temperature;  /* 温度，摄氏度 */
    uint8_t voltage_h;   /* 电压，单位 0.01V（高字节） */
    uint8_t voltage_l;
    uint8_t current_h;   /* 电流，单位 0.01A（高字节） */
    uint8_t current_l;
    uint8_t consumption_h; /* 累计电流，单位 mAh（高字节） */
    uint8_t consumption_l;
    uint8_t erpm_h;      /* eRPM × 100（高字节） */
    uint8_t erpm_l;
    uint8_t crc;
} kiss_telem_pkt_t;   /* sizeof = 10，与上游一致 */

/* ⚠ xdata 存储类必须与 kiss_telemetry.c 的定义一致，否则 C53 */
extern uint8_t xdata aTxBuffer[49];

void makeTelemPackage(int8_t temp, uint16_t voltage, uint16_t current,
                      uint16_t consumption, uint16_t e_rpm);
void makeInfoPacket(void);

#endif /* INC_KISS_TELEMETRY_H_ */
