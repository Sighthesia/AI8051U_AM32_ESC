/*
 * dshot.c —— DShot 应答打包（**整段不移植后的空实现**）
 *
 * 上游蓝本：docs/ref/AM32/Src/dshot.c（346 行）
 * 归属：代理 B（AM32 源移植层）。
 *
 * 设计书 §5.2.6：网表无 DShot 输入脚，dshot.c 整体不移植。节流唯一来源
 * 是控制串口（app/Src/esc_serial.c）。
 *
 * 保留这两个函数名（而不是删掉）是为了让上游 processDshot() 的函数体
 * **一个字符都不用改**：它的最后一行 `setInput();` 正是本板节流的注入点
 * （newinput → setInput → duty_cycle_setpoint），改了调用链就断了。
 * 上游 docs/ref/AM32/Src/main.c:1574-1590 的 processDshot() 里
 * computeDshot_flag 只可能是 0（置位它的 signal.c transfercomplete()
 * 是硬件层的空桩），所以这两处调用本来就走不到。
 */
#include "dshot.h"
#include "functions.h"
#include "nstdint.h"
#include "common.h"   /* 必须最后：里面有对 targets.h 的 #undef */

/* C251 对「不引用的形参」报 warning C47，对 `(void)x` 报 warning C138。
 * 折中：把参数写进一个 volatile 变量 —— 写 volatile 有真实副作用，
 * 优化器删不掉，既消 C47 又不产生 C138。与 app/Mcu/8051u/Src/eeprom.c
 * 里的 hal_param_sink 是同一个手法。 */
static volatile uint16_t dshot_param_sink;

/* 把 e_com_time 打包成 DShot 应答帧并发出去。本板无 DShot，空实现。 */
void make_dshot_package(uint16_t com_time)
{
    dshot_param_sink = com_time;
}

/* 把应答帧从 DMA 踢出去。本板无 DMA（也无 DShot），空实现。
 * ⚠ 绝不能在这里改成「用 escSerialWrite 发出去」：processDshot() 是在
 *   main() 的 while(1) 里被调用的，虽然不在 20kHz 中断里，但应答时机
 *   （换相步之间的固定相位）已经随 DShot 一起没有了。 */
void computeDshotDMA(void)
{
}
