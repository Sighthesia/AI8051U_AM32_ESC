/*
 * board_init.h —— 板级初始化编排（只声明，不含寄存器细节）
 *
 * 为什么要单独一个文件：`initCorePeripherals()` / `enableCorePeripherals()`
 * 的**语句顺序就是这块板的上电安全契约**，而 C 工具链完全不检查顺序 ——
 * 把两行对调，固件照样编过、照样零告警、其它所有检查照样通过，
 * 但复位瞬间功率级的行为已经变了。寄存器驱动按职责拆在 board_clock.c /
 * board_gpio.c / board_compare.c / board_pwm.c / board_timers.c /
 * board_protection.c 六个模块里，它们各自怎么写寄存器由
 * verify-esc-build-contract.py 钉住；**谁先调谁**由本文件
 * + tools/verify-board-init-order.py 钉住。
 *
 * 上游接口形状不变：main.c 的调用点、函数名、参数都不动
 * （对齐 docs/ref/AM32 各端口的 Inc/peripherals.h 里的
 * initCorePeripherals / enableCorePeripherals）。
 *
 * ⚠ 注释里不要写含通配符的目录路径（`Mcu` + 星号 + `/Inc/...`）：
 *   星号紧邻斜杠会提前结束块注释，后面整段中文就被当代码解析，报的是
 *   error C25 加一串 C16 unprintable character，根因却在三行之上。
 *
 * 归属：Task 4 的板级编排抽取。
 */
#ifndef INC_8051U_BOARD_INIT_H_
#define INC_8051U_BOARD_INIT_H_

#include "main.h"
#include "targets.h"

/* ------------------------------------------------------------------ *
 * 上电初始化入口（调用点见 app/Src/main.c）
 *
 * initCorePeripherals() 的固定顺序：
 *   driverDisable → configSystemClock → GPIO_Init → driverDisable
 *   → CMP_Init → PWMA_Init → TMR0_Init → TMR1_Init → TMR4_Init
 *   → UN_TIM2_Init → UN_PWMB_Init → ADC_Init → UART1_Init
 *   → debugUartInit（只有带控制台的 profile）→ IWDG_Init → EA = 1
 *   → 时钟故障闸门 → nFAULT 预检 / 可选上电使能功率级
 *
 * ⚠ 顺序不要改，也不要在这里「顺手优化」。判据见
 *   tools/verify-board-init-order.py（及其 --selftest）。
 *
 * ⚠ 声明同时保留在 peripherals.h 里：那份是上游形状的对外视图，
 *   main.c / 各参考端口按它 include。两处 extern 必须一致。
 * ------------------------------------------------------------------ */
extern void initCorePeripherals(void);
extern void enableCorePeripherals(void);

#endif /* INC_8051U_BOARD_INIT_H_ */
