/*
 * board_init.c —— 板级初始化编排（阶段 1 最小集）
 *
 * 阶段 1 只保留两个编排入口的空实现，让工程骨架可链接；Task 2 在这里
 * 按「先保护、再时钟、再 GPIO、最后外设」的安全顺序填入真实初始化，
 * 顺序由 tools/verify-board-init-order.py 钉住。
 */
#include "peripherals.h"

void initCorePeripherals(void)
{
    /* Task 2：configSystemClock / GPIO_Init / PWMA_Init / ... 按序填入 */
}

void enableCorePeripherals(void)
{
    /* Task 2：中断与功率级放行 */
}
