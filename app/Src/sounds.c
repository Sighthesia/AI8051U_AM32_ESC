/*
 * sounds.c
 *
 * 蓝本：docs/ref/AM32/Src/sounds.c @ v2.21
 * 改动：NXP 分支剔除；for 循环变量提到函数开头（C251 默认 C90）；
 *       PWM_MAX_ARR → TIMER1_MAX_ARR。
 */
#include "sounds.h"
#include "common.h"
#include "eeprom.h"
#include "functions.h"
#include "peripherals.h"
#include "phaseouts.h"
#include "targets.h"

#ifndef ERASED_FLASH_BYTE
#define ERASED_FLASH_BYTE  0xFF
#endif

uint8_t beep_volume;

void pause(uint16_t ms)
{
	SET_DUTY_CYCLE_ALL(0);
	delayMillis(ms);
	SET_DUTY_CYCLE_ALL(beep_volume);
}

void setVolume(uint8_t volume)
{
	if (volume > 11) {
		volume = 11;
	}
	beep_volume = volume * 3;	// volume 0-11 → CCR 0-33
}

void setCaptureCompare(void)
{
	SET_DUTY_CYCLE_ALL(beep_volume);
}

/*
 * @Brief freq in hz, bduration in ms
 */
void playBJNote(uint16_t freq, uint16_t bduration)
{
	uint16_t timerOne_reload;
	SET_PRESCALER_PWM(9);
	timerOne_reload = (uint16_t)(CPU_FREQUENCY_MHZ * 100000 / freq);
	SET_AUTO_RELOAD_PWM(timerOne_reload);
	SET_DUTY_CYCLE_ALL((uint16_t)((int32_t)beep_volume * timerOne_reload / TIM1_AUTORELOAD));
	delayMillis(bduration);
}

uint16_t getBlueJayNoteFrequency(uint8_t bjarrayfreq)
{
	return (uint16_t)(10000000 / ((uint32_t)bjarrayfreq * 247 + 4000));
}

void playBlueJayTune(void)
{
	uint8_t full_time_count = 0;
	uint32_t duration;
	uint16_t frequency;
	uint8_t t4, t3;
	uint16_t i;

	comStep(3);

	for (i = 4; i < 128; i += 2) {
		RELOAD_WATCHDOG_COUNTER();
		signaltimeout = 0;
		t4 = eepromBuffer.eeppack.tune[i];
		t3 = eepromBuffer.eeppack.tune[i + 1];
		if ((t4 == 0) && (t3 == 0)) {
			break;
		}

		if ((t4 == 255) && (t3 != 0)) {
			full_time_count++;
		} else if (t3 == 0) {
			duration = (uint32_t)full_time_count * 255 + t4;
			SET_DUTY_CYCLE_ALL(0);
			delayMillis((uint16_t)duration);
			full_time_count = 0;
		} else {
			uint32_t total_pulses = (uint32_t)full_time_count * 255 + t4;
			uint32_t t3_period = (uint32_t)t3 * 247 + 4000;
			duration = (total_pulses * t3_period) / 11000;

			frequency = getBlueJayNoteFrequency(t3);
			playBJNote(frequency, (uint16_t)duration);
			full_time_count = 0;
		}
		if (eepromBuffer.eeppack.tune[3] > 239) {
			SET_DUTY_CYCLE_ALL(0);
			delayMillis(10 * (255 - eepromBuffer.eeppack.tune[3]));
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
		comStep(3);	// activate a pwm channel
		SET_PRESCALER_PWM(55);	// frequency of beep
		delayMillis(200);	// duration of beep

		comStep(5);
		SET_PRESCALER_PWM(40);	// next beep is higher frequency
		delayMillis(200);

		comStep(6);
		SET_PRESCALER_PWM(25);	// higher again..
		delayMillis(200);

		allOff();
		SET_PRESCALER_PWM(0);	// set prescaler back to 0.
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
	comStep(1);	// activate a pwm channel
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
	uint16_t i;
	SET_AUTO_RELOAD_PWM(TIM1_AUTORELOAD);
	__disable_irq();
	setCaptureCompare();
	for (i = 119; i > 0; i = i - 2) {
		RELOAD_WATCHDOG_COUNTER();
		comStep(i / 20);
		SET_PRESCALER_PWM(10 + (i / 2));
		delayMillis(10);
	}
	allOff();
	SET_PRESCALER_PWM(0);
	signaltimeout = 0;
	SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
	__enable_irq();
}
