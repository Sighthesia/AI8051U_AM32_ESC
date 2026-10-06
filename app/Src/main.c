/*
 * main.c —— 阶段 1 骨架入口
 *
 * 安全契约：进入主循环之前先 driverDisable()（阶段 1 为 no-op、
 * Task 2 接真实 GPIO 路径），随后主循环不使能功率级、不开桥。
 * 本阶段的骨架目标仅是「两颗 target 都能链接出 hex」，全部电机控制
 * 链路由 Task 4 接入。
 */
#include "main.h"
#include "peripherals.h"
#include "targets.h"
#include "esc_serial.h"

int main(void)
{
    driverDisable();     /* 功率级保持关断；Task 2 起为真实 GPIO 操作 */
    escSerialInit();     /* 阶段 1 为 no-op 桩 */

    for (;;) {
        escSerialPoll(); /* 阶段 1 为 no-op 桩 */
    }
}
