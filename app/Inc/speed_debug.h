#ifndef SPEED_DEBUG_H
#define SPEED_DEBUG_H

/* uint8_t 从这里来。本头文件以前只有 void 原型，所以没 include 任何东西；
   speed_debug_stage() 是第一个带类型的原型，必须自己把类型引进来。 */
#include "mcu.h"

void speed_debug_init(void);
void speed_debug_poll(void);

/* 启动信标：main() 在初始化关口调用，发 "S<n>\r\n" 报当前进度。
   裸位翻 P3.1，不依赖 debug_uart 的引脚配置。定位用，不是功能代码。 */
void speed_debug_stage(uint8_t stage);

#endif
