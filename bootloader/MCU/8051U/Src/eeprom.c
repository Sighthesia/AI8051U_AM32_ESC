/*
 * eeprom.c
 *
 * AI8051U flash 烧写 / 读回 —— STC IAP 寄存器直写
 * 移植蓝本：app/Mcu/8051u/Src/eeprom.c（与固件侧同一份实现）
 *
 * 与固件侧的两处刻意差异：
 *  1) 擦除页追踪（erased_page）：STC 的 IAP 只能把位从 1 写成 0，
 *     同一 512B 页内第二次「页对齐写入」会整页擦除，从而抹掉本页先前
 *     已写的数据。Bootloader 要按协议反复分块写参数区，这里记住本次
 *     会话里已擦过的页，避免自毁。
 *  2) 擦写期间关中断：Bootloader 里 EA 是开着的（bl_clock_config 结尾
 *     EA=1），IAP 擦写与取指冲突时行为未定义。
 */

#include "eeprom.h"
#include <string.h>

/* STC8051U / AI8051U 的 IAP 擦除粒度是 512 字节 */
#define page_size 512

/* 本次会话里已擦除的页基址，0xFFFFFFFF 表示「还没有」 */
static uint32_t erased_page = 0xFFFFFFFFUL;

bool save_flash_nolib(uint8_t *dat, uint32_t length, uint32_t add)
{
	uint32_t i;
	uint32_t page;
	uint8_t ea_save;

	ea_save = EA;
	EA = 0;

	page = add & ~(uint32_t)(page_size - 1);
	if (page != erased_page) {
		CMD_FAIL = 0;

		IAP_ERASE();

		IAP_ADDRE = (uint8_t)(page >> 16);
		IAP_ADDRH = (uint8_t)(page >> 8);
		IAP_ADDRL = (uint8_t)page;

		IAP_TRIG = 0x5A;
		IAP_TRIG = 0xA5;
		_nop_();
		_nop_();
		_nop_();
		_nop_();

		while (CMD_FAIL)
			;

		erased_page = page;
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

	EA = ea_save;

	/*
	  memcmp 的长度参数在 C251 里是 16 位 size_t，显式收窄避免
	  warning C188 与超长块时的静默欠校验（本工程最大块 1024）。
	*/
	if (length > 0xFFFFUL) {
		return false;
	}
	return memcmp(dat, (uint8_t volatile far *)add, (unsigned int)length) == 0;
}

void read_flash_bin(uint8_t *dat, uint32_t add, uint32_t out_buff_len)
{
	/* 同 save_flash_nolib：memcpy 长度是 16 位 size_t，显式收窄 */
	if (out_buff_len > 0xFFFFUL) {
		return;
	}
	memcpy(dat, (uint8_t volatile far *)add, (unsigned int)out_buff_len);
}
