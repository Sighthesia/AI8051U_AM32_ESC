#ifndef AM32_FUNCTIONS_H
#define AM32_FUNCTIONS_H
#include "main.h"
uint32_t getAbsDif(int number1, int number2);
void delayMicros(uint32_t micros);
void delayMillis(uint32_t millis);
long map(long x, long in_min, long in_max, long out_min, long out_max);
uint8_t update_crc8(uint8_t crc, uint8_t crc_seed);
uint8_t get_crc8(uint8_t *buf, uint8_t len);
#endif
