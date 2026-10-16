#include "targets.h"
#if !ESC_MINIMAL_ENGINE
#include "kiss_telemetry.h"
#include "functions.h"
#include "eeprom.h"
static uint8_t aTxBuffer[49];
void makeTelemPackage(int8_t t,uint16_t v,uint16_t c,uint16_t u,uint16_t r) { kiss_telem_pkt_t *p=(kiss_telem_pkt_t *)aTxBuffer; p->temperature=t; p->voltage_h=(uint8_t)(v>>8); p->voltage_l=(uint8_t)v; p->current_h=(uint8_t)(c>>8); p->current_l=(uint8_t)c; p->consumption_h=(uint8_t)(u>>8); p->consumption_l=(uint8_t)u; p->erpm_h=(uint8_t)(r>>8); p->erpm_l=(uint8_t)r; p->crc=get_crc8(aTxBuffer,9); }
void makeInfoPacket(void) { uint8_t i; for(i=0;i<48;i++) aTxBuffer[i]=eepromBuffer.buffer[i]; aTxBuffer[48]=get_crc8(aTxBuffer,48); }
#endif /* !ESC_MINIMAL_ENGINE */
