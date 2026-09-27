/*
 * nstdbool.h
 *
 * 移植蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_Bootloader_AI8051U/Inc/nstdbool.h
 *
 * 刻意不用 app/Inc/nstdbool.h 的 `typedef bit bool`：
 * 协议层有多个需要多状态的标志位（initialized / messagereceived /
 * incoming_payload_no_command / bl_serial_active），1 bit 的 `bit` 类型
 * 在赋值与比较时极易被截断，Bootloader 内存充裕（34KB），
 * 用 unsigned char 换确定性。
 */

#ifndef INC_NSTDBOOL_H_
#define INC_NSTDBOOL_H_

typedef unsigned char bool;

#define true  1
#define false 0

#endif /* INC_NSTDBOOL_H_ */
