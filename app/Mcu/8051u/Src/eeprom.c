/*
 * eeprom.c
 *
 * AI8051U flash 访问 —— 通过 STC IAP 寄存器逐字节写入 / 读回。
 *
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/eeprom.c
 * AM32 2.21 把 loadEEpromSettings / saveEEpromSettings 搬回了 Src/main.c，
 * 因此本文件只保留 flash 访问实现。
 */
#include "eeprom.h"
#include "mcu.h"
#include "string.h"

/* STC8051U/AI8051U IAP 擦除粒度为 512 字节 */
#define page_size 512

bool save_flash_nolib(uint8_t *dat, uint32_t length, uint32_t add) {
	static uint32_t i;

	IAP_ENABLE();
	// unlock flash
	// erase page if address even divisable by 512
	if ((add % page_size) == 0) {
		CMD_FAIL = 0;

		IAP_ERASE();

		IAP_ADDRE = (uint8_t) (add >> 16);
		IAP_ADDRH = (uint8_t) (add >> 8);
		IAP_ADDRL = (uint8_t) add;

		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();

		while (CMD_FAIL)
			;
	}

	IAP_WRITE();  			//宏调用, 送字节写命令

	for (i = 0; i < length; i++) {
		CMD_FAIL = 0;

		IAP_ADDRE = (uint8_t) ((add + i) >> 16);
		IAP_ADDRH = (uint8_t) ((add + i) >> 8);
		IAP_ADDRL = (uint8_t) (add + i);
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

	IAP_DISABLE();                      //关闭IAP

	return memcmp(dat, (uint8_t volatile far*)add, length) == 0;
}

void read_flash_bin(uint8_t *dat, uint32_t add, uint32_t out_buff_len) {
	memcpy(dat, (uint8_t volatile far*)add, out_buff_len);
}
