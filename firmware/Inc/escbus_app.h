/*
 * escbus_app.h
 *
 * ESC Bus 与 AM32 主环之间的胶水层。分两层：
 *
 *   escbus.c      纯协议：字节 -> 帧 -> CTRL 结构。可在宿主机上测试。
 *   escbus_app.c  硬件相关：从 UART 取字节、驱动 newinput / armed / 超时。
 *
 * 这样分开是为了让协议层能在 gcc 上跑测试（tools/escbus/），而硬件层只有
 * 很少的代码，出错面小。
 */

#ifndef ESCBUS_APP_H
#define ESCBUS_APP_H

#include "mcu.h"
#include "targets.h"   /* ESC_BUS_ENABLED / ESC_BUS_NODE_ADDRESS / ESC_BUS_TIMEOUT_TICKS */
#include "escbus.h"

/* 注意：targets.h 不包含 main.h，所以这里的包含顺序是安全的。
 * 但 main.h 依赖 functions.h 的 fastPID，凡是需要 main.h 的 .c 文件
 * 必须先包含 functions.h（escbus_app.c 已经这么做）。 */

#if ESC_BUS_ENABLED

/* 初始化接收状态机并打开 UART1 的接收。在主环启动前调用一次。 */
void escbusAppInit(void);

/*
 * 20 kHz 主环调用（tenKhzRoutine 里）。做三件事：
 *   1. 从 UART 取最多 8 字节喂给状态机
 *   2. 收到 CTRL 就更新 newinput / armed / 超时计数
 *   3. 超时则把 newinput 归零并保持 disarmed
 *
 * 必须在主环上下文调用，不能在中断里调用：它读 UART 缓冲、写全局油门。
 */
void escbusAppTick(void);
#if ESC_BUS_EXTERNAL_RX
/* Bounded parsing outside the 20 kHz timer ISR; receive-only experiment. */
void escbusAppProcess(void);
#if ESC_BUS_TEL
/* UART ISR：上一个 TEL 字节已移出，通知主环 tick 写下一个。 */
#endif
void escbusAppArmingToneStart(void);
uint8_t escbusAppArmingToneTick(void);
void escbusAppArmingToneCancel(void);
#if DIRECT_APP_RELEASE_DEFAULTS
void escbusAppInhibitOutput(void);
#endif
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
/* 自有输入状态机：由 20 kHz tick 调用，参数见 targets.h。 */
void escbusAppMotorTick(void);
/* tick 末尾的二次确认：抵消 AM32 失步分支对占空比的重置。 */
void escbusAppMotorPostTick(void);
#endif
#endif

/* 本节点地址（1..6），来自 ESC_BUS_NODE_ADDRESS。 */
uint8_t escbusAppAddress(void);

/* 是否已与飞控建立链路（最近一次超时周期内收到过合法 CTRL）。 */
uint8_t escbusAppLinkAlive(void);

/* 供串口/诊断读出：累计计数与最近一帧的 seq/flags。 */
uint16_t escbusAppFramesOk(void);
uint16_t escbusAppFramesBadCrc(void);
uint16_t escbusAppFramesSelf(void);
uint16_t escbusAppTimeoutCount(void);
uint8_t escbusAppLastSeq(void);

#endif /* ESC_BUS_ENABLED */

#endif /* ESCBUS_APP_H */
