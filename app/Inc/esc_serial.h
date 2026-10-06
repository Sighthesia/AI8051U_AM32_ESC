/*
 * esc_serial.h —— 控制总线协议接口（阶段 1 桩）
 *
 * 阶段 1 提供无动作的 escSerialInit()/escSerialPoll()，让骨架在没有
 * AM32 核心、没有 UART HAL 的情况下链接通过。Task 5 用 9 字节油门帧
 * 收帧 + ASCII 地址命令的完整实现替换本桩，接口保持不变。
 */
#ifndef INC_ESC_SERIAL_H_
#define INC_ESC_SERIAL_H_

void escSerialInit(void);
void escSerialPoll(void);

#endif /* INC_ESC_SERIAL_H_ */
