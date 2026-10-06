#ifndef AM32_KISS_TELEMETRY_H
#define AM32_KISS_TELEMETRY_H
#include "nstdint.h"
typedef struct { int8_t temperature; uint8_t voltage_h,voltage_l,current_h,current_l,consumption_h,consumption_l,erpm_h,erpm_l,crc; } kiss_telem_pkt_t;
void makeTelemPackage(int8_t temp,uint16_t voltage,uint16_t current,uint16_t consumption,uint16_t erpm); void makeInfoPacket(void);
#endif
