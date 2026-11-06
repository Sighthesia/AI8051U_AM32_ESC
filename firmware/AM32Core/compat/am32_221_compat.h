/* AM32 2.21 main.c 的兼容层。
 *
 * 为什么需要这一层：2.21 的 upstream/Src/main.c 依赖 upstream/Inc/common.h 和
 * upstream/Inc/eeprom.h，那两套头文件假定的是**扁平全局变量**
 * （`extern EEprom_t eepromBuffer;`、`extern uint16_t TIMER1_MAX_ARR;`），
 * 而本工程用的是嵌套结构（`eepromBuffer.eeppack.xxx`）和不同的定时器命名
 * （`pwm_arr` / `PWM_MAX_ARR`）。直接把两套头文件一起 include 会冲突。
 *
 * 这一层不修改上游文件，也不修改本工程的头文件，只在 2.21 的 main.c 编译时
 * 把上游的名字映射到本工程的实体上。名字映射是显式的、可审查的，不是宏骗局：
 * 每一条都注明了本工程的实际来源。
 *
 * 使用方式：2.21 的 main.c 用这个头文件**替代** upstream/Inc/common.h。
 * 其余上游头文件（dshot.h、signal.h 等）如果与本工程同名冲突，同样在这里
 * 提供替代声明，不要同时 include 两套。
 *
 * 注意：`#define eepromBuffer` 之类的**不能**做——那会让
 * `eepromBuffer.eeppack.xxx` 变成 `xxx.eeppack.xxx`，两边都不可读。
 * 所以上游对 eepromBuffer 的每个字段访问都要在 main.c 里改写为
 * `eepromBuffer.eeppack.字段`，这一层只提供结构体本身和改名映射。
 */

#ifndef AM32_221_COMPAT_H
#define AM32_221_COMPAT_H

#include "mcu.h"
#include "targets.h"
#include "eeprom.h"          /* 本工程的 EEprom_t 与 eepromBuffer */
#include "peripherals.h"
#include "commutate.h"
#include "input.h"
#include "main.h"
#include "ushot.h"

/* --------------------------------------------------------------------------
 * 定时器命名
 *
 * 上游 2.21 的 PWM 定时器叫 TIM1，寄存器变量是 tim1_arr、上限是
 * TIMER1_MAX_ARR。本工程用 PWMA，对应 pwm_arr / PWM_MAX_ARR（都在 eeprom.h
 * 里声明为 uint16_t 变量，不是宏）。
 * -------------------------------------------------------------------------- */
#define TIMER1_MAX_ARR   PWM_MAX_ARR
#define tim1_arr         pwm_arr

/* --------------------------------------------------------------------------
 * 存储区限定符
 *
 * 上游代码里出现的 `near` / `far` 是 Keil C251 的存储类，本工程已在
 * targets.h 里按同样的含义使用，无需重定义。此处仅作说明，不生成代码。
 * -------------------------------------------------------------------------- */

/* --------------------------------------------------------------------------
 * 上游专有、本工程没有对应物的符号
 *
 * 这些只在 2.21 的 STM32 分支里使用（GPIO/COMP 外设句柄、GCR 编码表、
 * DShot 帧时间）。AI8051U 上走的是不同的硬件路径，接入时若 main.c 引用到
 * 它们，说明那段代码属于不编译的 #ifdef 分支；如果真的编译到了，应该在这里
 * 给出空实现并在 main.c 里标注，而不是伪造一个类型。
 *
 * 当前不提供任何伪造定义——让编译错误暴露出来，比静默给一个错值好。
 * -------------------------------------------------------------------------- */

#endif /* AM32_221_COMPAT_H */
