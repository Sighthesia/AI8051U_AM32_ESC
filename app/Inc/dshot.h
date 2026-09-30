/*
 * dshot.h —— DShot 帧打包（ESC 侧应答）
 *
 * 上游蓝本：docs/ref/AM32/Inc/dshot.h
 * 归属：代理 B（AM32 源移植层）。
 *
 * ==================================================================== *
 * 本板没有 DShot 输入脚（网表确认），dshot.c 整体不移植（设计书 §5.2.6）
 * ==================================================================== *
 *
 * 上游 main.c 的 processDshot() 里只有两处用到本文件：
 *   computeDshotDMA()  —— 把应答帧从 DMA 踢出去
 *   make_dshot_package() —— 打包 e_com_time
 * 两者在本板都是死代码（compute_dshot_flag 只被 signal.c 的
 * transfercomplete() 置位，而那个函数是硬件层的空桩）。
 *
 * 保留这两个函数名 + 显式空实现，是为了**不改动 processDshot() 的函数体**：
 * 上游 processDshot() 的最后一行是 setInput()，那才是本板节流的注入点
 * （newinput → setInput → duty_cycle_setpoint），一改就断了调用链。
 */
#ifndef INC_DSHOT_H_
#define INC_DSHOT_H_

#include "main.h"
#include "nstdint.h"

/* 无 DShot 输入脚 → 空实现，理由见文件头 */
void computeDshotDMA(void);
void make_dshot_package(uint16_t com_time);

/* main.c / sounds.c 里的音调与参数保存调用点 */
extern void playInputTune(void);
extern void playInputTune2(void);
extern void playBeaconTune3(void);
extern void saveEEpromSettings(void);

extern volatile char dshot_telemetry;
extern volatile char armed;
extern uint8_t last_dshot_command;
/* ⚠ 不能写 volatile：app/Mcu/8051u/Inc/commutate.h 已经声明了
 *   `extern uint16_t commutation_interval;`（无 volatile），main.c 的定义
 *   以它为准。两处不一致会报 C102 different const/volatile qualifiers。 */
extern uint16_t commutation_interval;

#endif /* INC_DSHOT_H_ */
