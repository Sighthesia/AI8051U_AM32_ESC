/*
 * eeprom.c
 *
 * AI8051U flash 烧写 / 读回 —— STC IAP 寄存器直写
 * 移植蓝本：app/Mcu/8051u/Src/eeprom.c（与固件侧同一份实现）
 */

#include "eeprom.h"
#include <string.h>

/* STC8051U / AI8051U 的 IAP 擦除粒度是 512 字节 */
#define page_size 512

bool save_flash_nolib(uint8_t *dat, uint32_t length, uint32_t add)
{
	uint32_t i;

	IAP_ENABLE();

	/* 页首才需要先擦除；Bootloader 的写入地址都由 CMD_SET_ADDRESS 给出，
	   调用方按地址递增传入（见 update_EEPROM 的 256 字节分块），
	   因此升序写入时擦除不会破坏已写内容。 */
	if ((add % page_size) == 0) {
		CMD_FAIL = 0;

		IAP_ERASE();

		IAP_ADDRE = (uint8_t)(add >> 16);
		IAP_ADDRH = (uint8_t)(add >> 8);
		IAP_ADDRL = (uint8_t)add;

		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();

		while (CMD_FAIL)
			;
	}

	IAP_WRITE();

	for (i = 0; i < length; i++) {
		CMD_FAIL = 0;

		IAP_ADDRE = (uint8_t)((add + i) >> 16);
		IAP_ADDRH = (uint8_t)((add + i) >> 8);
		IAP_ADDRL = (uint8_t)(add + i);
		IAP_DATA = *(dat + i);

		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();

		while (CMD_FAIL)
			;
	}

	IAP_DISABLE();

	return memcmp(dat, (uint8_t volatile far *)add, length) == 0;
}

void read_flash_bin(uint8_t *dat, uint32_t add, uint32_t out_buff_len)
{
	memcpy(dat, (uint8_t volatile far *)add, out_buff_len);
}
