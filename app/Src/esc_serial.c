/*
 * esc_serial.c —— 阶段 1 的无动作接口桩
 *
 * 阶段 5 用完整的广播油门帧解析 + 按节点地址应答替换本桩；接口
 * （escSerialInit/escSerialPoll）保持不变，AM32 核心只需看见这两个符号。
 */
#include "esc_serial.h"

void escSerialInit(void)
{
}

void escSerialPoll(void)
{
}
