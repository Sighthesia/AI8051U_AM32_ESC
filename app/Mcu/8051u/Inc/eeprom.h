/*
 * eeprom.h —— AM32 编译期默认参数 + 独立运行配置页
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

/* AM32 的 192 字节电机参数仍然只来自编译期 default_settings。
 * 独立 runtime_config 模块只保存调试配置（当前为节点地址），不改变
 * AM32 参数读取语义，也不引入 bootloader。 */

#endif /* INC_8051U_EEPROM_H_ */
