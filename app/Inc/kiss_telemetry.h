/*
 * kiss_telemetry.h
 *
 * 蓝本：docs/ref/AM32/Inc/kiss_telemetry.h @ v2.21
 * C251 不支持 GCC 的 __attribute__((packed))，用 1 字节对齐的显式字段实现等价布局。
 */

#ifndef KISS_TELEMETRY_H_
#define KISS_TELEMETRY_H_

#include "mcu.h"
#include "functions.h"

typedef struct {
	int8_t temperature;		/* 温度 ℃ */
	uint8_t voltage_h;		/* 电压，单位 0.01V */
	uint8_t voltage_l;
	uint8_t current_h;		/* 电流，单位 0.01A */
	uint8_t current_l;
	uint8_t consumption_h;	/* 累计电流，单位 mAh */
	uint8_t consumption_l;
	uint8_t erpm_h;			/* eRPM × 100 */
	uint8_t erpm_l;
	uint8_t crc;
} kiss_telem_pkt_t;			/* sizeof = 10 */

extern uint8_t xdata aTxBuffer[];
extern uint8_t nbDataToTransmit;

void makeTelemPackage(int8_t temp, uint16_t voltage, uint16_t current, uint16_t consumption, uint16_t e_rpm);
void makeInfoPacket(void);

#endif /* KISS_TELEMETRY_H_ */
