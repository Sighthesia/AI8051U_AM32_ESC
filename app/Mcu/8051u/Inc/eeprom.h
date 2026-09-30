/*
 * eeprom.h —— 参数来源（编译期常量，无 NVM）
 *
 * 上游契约：docs/ref/AM32/Inc/eeprom.h
 * 归属：代理 A（硬件层）。
 */
#ifndef INC_8051U_EEPROM_H_
#define INC_8051U_EEPROM_H_

#include "main.h"
#include "targets.h"

/* 上游 2.21 的 loadEEpromSettings() 声明，供移植层照抄。
 *
 * ⚠ 形参名从上游的 `data` 改成 `buf`：**`data` 是 C251 的内存空间关键字**
 *   （near data），写成 `uint8_t *data` 会被解析成「指针 + 存储类」，
 *   紧接着的逗号就报 C25 syntax error。调用方只看类型，不受影响。 */
extern void read_flash_bin(uint8_t *buf, uint32_t add, int out_buff_len);
extern void save_flash_nolib(uint8_t *buf, int length, uint32_t add);

/* 出厂参数镜像，长度必须与上游 EEprom_t.buffer 一致 = 192 字节。
 * 字段偏移见 docs/ref/AM32/Inc/eeprom.h 的注释。
 * 定义在 eeprom.c。 */
#define EEPROM_DEFAULT_SETTINGS_LEN   192

/* ⚠ 刻意**不**提供的东西（设计书 §4.7 / 契约 C-02）：
 *   checkDeviceInfo() / devinfo 页 / 复位进 bootloader /
 *   IAP 擦写 / 参数多次烧录流程 —— 全部属于 bootloader 范畴。
 *   参数是编译期常量，烧一个 app hex 就够。
 *   保留这些会让固件因 magic 不符而自锁。 */

#endif /* INC_8051U_EEPROM_H_ */
