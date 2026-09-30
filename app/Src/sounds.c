/*
 * sounds.c —— 换相输出当蜂鸣器
 *
 * 上游蓝本：docs/ref/AM32/Src/sounds.c（逐字照抄，只做 C251 语法适配）
 * 归属：代理 B（AM32 源移植层）。
 *
 * 本板没有蜂鸣器脚（default_settings[30] beep_volume = 0 → beep_volume
 * 变量算出 0），所以 SET_DUTY_CYCLE_ALL(beep_volume) 写的是 0，
 * comStep(3) 选的那一相不会输出任何电流。保留这些调用是为了让
 * 启动 / 解锁流程与上游同序 —— 里面夹着 RELOAD_WATCHDOG_COUNTER()
 * 和 signaltimeout 的复位，去掉会改变上电时序。
 *
 * C251 语法适配（都不改音调逻辑）：
 *   1. for 循环的 `int i` 提到块首声明（C251 是 C90）。
 *   2. 上游的 `int16_t` / `uint16_t` 算式里有几处 int16 会回绕的地方
 *      显式升到 uint32_t，注释在原地。
 *   3. 删掉 #ifdef NXP 分支（LMX 的 FLEXPWM0，本芯片无关）。
 *   4. 删掉 playDuskingTune / playBrushedStartupTune 之外用不到的：
 *      实际上全部保留，函数清单与上游一致（见 sounds.h）。
 */
#include "sounds.h"
#include "eeprom.h"
#include "functions.h"
#include "peripherals.h"
#include "phaseouts.h"
#include "targets.h"
#include "nstdint.h"
#include "common.h"   /* 必须最后：里面有对 TIMER1_MAX_ARR / VOLTAGE_DIVIDER 的 #undef */

#ifndef ERASED_FLASH_BYTE
#define ERASED_FLASH_BYTE  0xFF
#endif

uint8_t beep_volume;

void pause(uint16_t ms)
{
    SET_DUTY_CYCLE_ALL(0);
    delayMillis(ms);
    SET_DUTY_CYCLE_ALL(beep_volume); /* 占空比，别超过 2000 分之 25 */
}

void setVolume(uint8_t volume)
{
    if (volume > 11) {
        volume = 11;
    }
    beep_volume = (uint8_t)(volume * 3); /* 0..11 → CCR 0..33 */
}

void setCaptureCompare(void)
{
    SET_DUTY_CYCLE_ALL(beep_volume);
}

/*
 * @brief  freq 单位 Hz，bduration 单位 ms
 */
void playBJNote(uint16_t freq, uint16_t bduration)
{
    uint16_t timerOne_reload;

    SET_PRESCALER_PWM(9);
    /* 40MHz × 100000 = 4,000,000，在 C251 的 16 位 int 里放不下，
     * 靠字面量自动升为 long（32 位）才正确 —— 显式写出来更清楚。 */
    timerOne_reload = (uint16_t)(((uint32_t)CPU_FREQUENCY_MHZ * 100000UL) / (uint32_t)freq);
    SET_AUTO_RELOAD_PWM(timerOne_reload);
    SET_DUTY_CYCLE_ALL((uint16_t)(((uint32_t)beep_volume * (uint32_t)timerOne_reload) / (uint32_t)TIM1_AUTORELOAD));
    delayMillis(bduration);
}

uint16_t getBlueJayNoteFrequency(uint8_t bjarrayfreq)
{
    return (uint16_t)(10000000UL / ((uint32_t)bjarrayfreq * 247UL + 4000UL));
}

void playBlueJayTune(void)
{
    uint8_t full_time_count = 0;
    uint32_t duration;
    uint16_t frequency;
    uint8_t t4;
    uint8_t t3;
    int i;

    comStep(3);

    for (i = 4; i < 128; i += 2) {
        RELOAD_WATCHDOG_COUNTER();
        signaltimeout = 0;
        t4 = eepromBuffer.eeppack.tune[i];
        t3 = eepromBuffer.eeppack.tune[i + 1];
        if (t4 == 0 && t3 == 0) {
            break;
        }

        if (t4 == 255 && t3 != 0) {
            full_time_count++;

        } else if (t3 == 0) {
            duration = (uint32_t)full_time_count * 255UL + (uint32_t)t4;
            SET_DUTY_CYCLE_ALL(0);
            delayMillis((uint16_t)duration);
            full_time_count = 0;

        } else {
            uint32_t total_pulses = (uint32_t)full_time_count * 255UL + (uint32_t)t4;
            uint32_t t3_period    = (uint32_t)t3 * 247UL + 4000UL;
            duration              = (total_pulses * t3_period) / 11000UL;

            frequency = getBlueJayNoteFrequency(t3);
            playBJNote(frequency, (uint16_t)duration);
            full_time_count = 0;
        }
        if (eepromBuffer.eeppack.tune[3] > 239) {
            SET_DUTY_CYCLE_ALL(0);
            delayMillis((uint16_t)(10U * (255U - (uint32_t)eepromBuffer.eeppack.tune[3])));
        }
    }

    allOff();
    SET_PRESCALER_PWM(0);
    SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
    signaltimeout = 0;
    RELOAD_WATCHDOG_COUNTER();
}

void playStartupTune(void)
{
    __disable_irq();
    comStep(3);
    if (eepromBuffer.eeppack.tune[0] != ERASED_FLASH_BYTE) {
        playBlueJayTune();
    } else {
        SET_AUTO_RELOAD_PWM(TIM1_AUTORELOAD);
        setCaptureCompare();
        comStep(3); /* 打通一路 PWM */
        SET_PRESCALER_PWM(55);
        delayMillis(200);

        comStep(5);
        SET_PRESCALER_PWM(40);
        delayMillis(200);

        comStep(6);
        SET_PRESCALER_PWM(25);
        delayMillis(200);

        allOff();
        SET_PRESCALER_PWM(0);
        signaltimeout = 0;
    }

    SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
    __enable_irq();
}

void playBrushedStartupTune(void)
{
    __disable_irq();
    SET_AUTO_RELOAD_PWM(TIM1_AUTORELOAD);
    setCaptureCompare();
    comStep(1);
    SET_PRESCALER_PWM(40);
    delayMillis(300);
    comStep(2);
    SET_PRESCALER_PWM(30);
    delayMillis(300);
    comStep(3);
    SET_PRESCALER_PWM(25);
    delayMillis(300);
    comStep(4);
    SET_PRESCALER_PWM(20);
    delayMillis(300);
    allOff();
    SET_PRESCALER_PWM(0);
    signaltimeout = 0;
    SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
    __enable_irq();
}

void playDuskingTune(void)
{
    setCaptureCompare();
    SET_AUTO_RELOAD_PWM(TIM1_AUTORELOAD);
    comStep(2);
    SET_PRESCALER_PWM(60);
    delayMillis(200);
    SET_PRESCALER_PWM(55);
    delayMillis(150);
    SET_PRESCALER_PWM(50);
    delayMillis(150);
    SET_PRESCALER_PWM(45);
    delayMillis(100);
    SET_PRESCALER_PWM(50);
    delayMillis(100);
    SET_PRESCALER_PWM(55);
    delayMillis(100);
    SET_PRESCALER_PWM(25);
    delayMillis(200);
    SET_PRESCALER_PWM(55);
    delayMillis(150);
    allOff();
    SET_PRESCALER_PWM(0);
    SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
}

void playInputTune2(void)
{
    SET_AUTO_RELOAD_PWM(TIM1_AUTORELOAD);
    __disable_irq();
    RELOAD_WATCHDOG_COUNTER();
    SET_PRESCALER_PWM(60);
    setCaptureCompare();
    comStep(1);
    delayMillis(75);
    SET_PRESCALER_PWM(80);
    delayMillis(75);
    SET_PRESCALER_PWM(90);
    RELOAD_WATCHDOG_COUNTER();
    delayMillis(75);
    allOff();
    SET_PRESCALER_PWM(0);
    signaltimeout = 0;
    SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
    __enable_irq();
}

void playInputTune(void)
{
    __disable_irq();
    SET_AUTO_RELOAD_PWM(TIM1_AUTORELOAD);
    RELOAD_WATCHDOG_COUNTER();
    SET_PRESCALER_PWM(80);
    setCaptureCompare();
    comStep(3);
    delayMillis(100);
    SET_PRESCALER_PWM(70);
    delayMillis(100);
    SET_PRESCALER_PWM(40);
    delayMillis(100);
    allOff();
    SET_PRESCALER_PWM(0);
    signaltimeout = 0;
    SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
    __enable_irq();
}

void playDefaultTone(void)
{
    SET_AUTO_RELOAD_PWM(TIM1_AUTORELOAD);
    SET_PRESCALER_PWM(50);
    setCaptureCompare();
    comStep(2);
    delayMillis(150);
    RELOAD_WATCHDOG_COUNTER();
    SET_PRESCALER_PWM(30);
    delayMillis(150);
    allOff();
    SET_PRESCALER_PWM(0);
    signaltimeout = 0;
    SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
}

void playChangedTone(void)
{
    SET_AUTO_RELOAD_PWM(TIM1_AUTORELOAD);
    SET_PRESCALER_PWM(40);
    setCaptureCompare();
    comStep(2);
    delayMillis(150);
    RELOAD_WATCHDOG_COUNTER();
    SET_PRESCALER_PWM(80);
    delayMillis(150);
    allOff();
    SET_PRESCALER_PWM(0);
    signaltimeout = 0;
    SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
}

void playBeaconTune3(void)
{
    int i;

    SET_AUTO_RELOAD_PWM(TIM1_AUTORELOAD);
    __disable_irq();
    setCaptureCompare();
    for (i = 119; i > 0; i = i - 2) {
        RELOAD_WATCHDOG_COUNTER();
        comStep(i / 20);
        SET_PRESCALER_PWM((uint16_t)(10 + (i / 2)));
        delayMillis(10);
    }
    allOff();
    SET_PRESCALER_PWM(0);
    signaltimeout = 0;
    SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
    __enable_irq();
}
