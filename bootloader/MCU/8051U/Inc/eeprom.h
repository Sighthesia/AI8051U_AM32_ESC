/*
 * eeprom.h
 *
 * AI8051U flash 访问 —— STC IAP 寄存器直写
 * 移植蓝本：app/Mcu/8051u/Inc/eeprom.h 与 app/Mcu/8051u/Src/eeprom.c
 */

#ifndef INC_EEPROM_H_
#define INC_EEPROM_H_

#include "main.h"
#include "nstdbool.h"

#define		IAP_STANDBY()	IAP_CMD = 0
#define		IAP_READ()		IAP_CMD = 1
#define		IAP_WRITE()		IAP_CMD = 2
#define		IAP_ERASE()		IAP_CMD = 3

#define		IAP_ENABLE()		IAPEN = 1
#define		IAP_DISABLE()		IAP_CONTR = 0; IAP_CMD = 0; IAP_TRIG = 0; \
							IAP_ADDRH = 0xFF; IAP_ADDRL = 0xFF

void read_flash_bin(uint8_t *dat, uint32_t add, uint32_t out_buff_len);
bool save_flash_nolib(uint8_t *dat, uint32_t length, uint32_t add);

#endif /* INC_EEPROM_H_ */
