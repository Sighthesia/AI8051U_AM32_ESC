#include "targets.h"
#if !ESC_MINIMAL_ENGINE
#include "functions.h"
#include "targets.h"
#include "peripherals.h"

long map(long x,long in_min,long in_max,long out_min,long out_max)
{
    if (x >= in_max) return out_max;
    if (x <= in_min) return out_min;
    if (in_min > in_max) return map(x,in_max,in_min,out_max,out_min);
    if (out_min == out_max) return out_min;
    {
        long in_mid=(in_min+in_max)>>1;
        long out_mid=(out_min+out_max)>>1;
        if (in_min==in_mid) return out_mid;
        if (x<=in_mid) return map(x,in_min,in_mid,out_min,out_mid);
        return map(x,in_mid+1,in_max,out_mid,out_max);
    }
}
uint32_t getAbsDif(int a,int b) { int32_t d=(int32_t)a-(int32_t)b; return (uint32_t)(d<0?-d:d); }
void delayMicros(uint32_t micros) { uint16_t start=TMR1_VALUE(); while ((uint16_t)(TMR1_VALUE()-start)<(uint16_t)micros) { RELOAD_WATCHDOG_COUNTER(); } }
void delayMillis(uint32_t millis) { while (millis-- != 0UL) delayMicros(1000UL); }
uint8_t update_crc8(uint8_t crc,uint8_t seed) { uint8_t i; crc ^= seed; for(i=0;i<8;i++) crc=(crc&0x80)?(uint8_t)(0x07U^(crc<<1)):(uint8_t)(crc<<1); return crc; }
uint8_t get_crc8(uint8_t *buf,uint8_t len) { uint8_t i,crc=0; for(i=0;i<len;i++) crc=update_crc8(buf[i],crc); return crc; }
#endif /* !ESC_MINIMAL_ENGINE */
