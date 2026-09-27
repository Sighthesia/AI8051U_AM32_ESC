/*
 * kiss_telemetry.c
 *
 * 蓝本：docs/ref/AM32/Src/kiss_telemetry.c @ v2.21
 *
 * 本移植的控制串口（P1.6 RX / P1.7 TX）已被 esc_control.c 的广播协议占用，
 * 另一对硬件串口引脚（P3.0/P3.1）被 speed_debug 调试台占用，因此
 * AM32 的 KISS 串口遥测在本目标上不可用（targets.h 未定义 USE_SERIAL_TELEMETRY）。
 * 这里只保留 2.21 签名的报文构造函数，供日后换用其它通道时直接启用。
 */
#include "kiss_telemetry.h"

uint8_t xdata aTxBuffer[49] = { 0 };
uint8_t nbDataToTransmit = sizeof(aTxBuffer);

void makeInfoPacket(void)
{
}

void makeTelemPackage(int8_t temp, uint16_t voltage, uint16_t current, uint16_t consumption, uint16_t e_rpm)
{
	kiss_telem_pkt_t *telem_pkt = (kiss_telem_pkt_t *) aTxBuffer;

	telem_pkt->temperature = temp;
	telem_pkt->voltage_h = (uint8_t)(voltage >> 8);
	telem_pkt->voltage_l = (uint8_t)voltage;
	telem_pkt->current_h = (uint8_t)(current >> 8);
	telem_pkt->current_l = (uint8_t)current;
	telem_pkt->consumption_h = (uint8_t)(consumption >> 8);
	telem_pkt->consumption_l = (uint8_t)consumption;
	telem_pkt->erpm_h = (uint8_t)(e_rpm >> 8);
	telem_pkt->erpm_l = (uint8_t)e_rpm;
	telem_pkt->crc = get_crc8(aTxBuffer, 9);
}
