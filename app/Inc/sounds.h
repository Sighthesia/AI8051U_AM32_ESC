/*
 * sounds.h —— 用换相输出当蜂鸣器打音调
 *
 * 上游蓝本：docs/ref/AM32/Inc/sounds.h（函数清单逐字保留）
 * 归属：代理 B（AM32 源移植层）。
 *
 * 本板没有蜂鸣器脚（default_settings[30] beep_volume = 0），
 * playXXX 的净效果是「comStep() 选一相 + 占空比 0」= 不输出任何电流。
 * 上游把这些调用放在 main() 的启动流程和 tenKhzRoutine() 的解锁流程里，
 * 属于**非电机控制**的路径，保留它们可以让启动/解锁的时序与上游一致
 * （其中夹着 RELOAD_WATCHDOG_COUNTER() 和 signaltimeout 的复位）。
 */
#ifndef INC_SOUNDS_H_
#define INC_SOUNDS_H_

#include "main.h"
#include "nstdint.h"

void playStartupTune(void);
void playInputTune(void);
void playBrushedStartupTune(void);
void playInputTune2(void);
void playBeaconTune3(void);
void playDuskingTune(void);
void playDefaultTone(void);
void playChangedTone(void);

void setVolume(uint8_t volume);

extern void delayMillis(uint32_t millis);

#endif /* INC_SOUNDS_H_ */
