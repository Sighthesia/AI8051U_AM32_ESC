/*
 * version.h —— 固件版本
 *
 * 上游蓝本：docs/ref/AM32/Inc/version.h（逐字照抄）
 * 归属：代理 B（AM32 源移植层）。
 *
 * EEPROM_VERSION 仍保留：上游 main() 用它判断「参数页是不是旧格式」，
 * loadEEpromSettings() 里的阶梯也依赖它。本工程的参数是编译期常量，
 * saveEEpromSettings() 不再被调用（契约 C-02），所以它只被读、不被写。
 */
#ifndef INC_VERSION_H_
#define INC_VERSION_H_

#define VERSION_MAJOR 2
#define VERSION_MINOR 21

#define EEPROM_VERSION 4

#endif /* INC_VERSION_H_ */
