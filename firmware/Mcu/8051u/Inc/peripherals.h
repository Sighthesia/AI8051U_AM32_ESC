/*
 * periherals.h
 *
 *  Created on: 2024年12月2日
 *      Author: 17263
 */

#ifndef INC_PERIPHERALS_H_
#define INC_PERIPHERALS_H_

#include "mcu.h"

#define COM_TIMER_COUNT(value)					TMR0_RELOAD(value)
#define INTERVAL_TIMER_COUNT()					TMR1_VALUE()
#define RELOAD_WATCHDOG_COUNTER()				(CLR_WDT = 1)
#define DISABLE_COM_TIMER_INT()				(ET0 = 0)
#define ENABLE_COM_TIMER_INT()					(ET0 = 1)
#define SET_AND_ENABLE_COM_INT(time)			(TMR0_RELOAD(time),ET0 = 1)			//使能定时器0中断
#define SET_INTERVAL_TIMER_COUNT(intertime)	TMR1_SET(intertime)

extern void SET_PRESCALER_PWM(uint16_t presc);
extern void SET_AUTO_RELOAD_PWM(uint16_t relval);
extern void SET_DUTY_CYCLE_ALL(uint16_t newdc);
extern void setPWMCompare1(uint16_t compareone);
extern void setPWMCompare2(uint16_t comparetwo);
extern void setPWMCompare3(uint16_t comparethree);
extern void generatePwmTimerEvent(void);


extern void initCorePeripherals(void);
/* Reset entry initialisation (replaces the bootloader's initAfterJump()). */
extern void initAfterReset(void);
extern void configSystemClock(void);
#ifdef AI8051U_DIRECT_APP
extern void directAppReassertSafePins(void);
#endif

extern void GPIO_Init(void);
extern void CMP_Init(void);
extern void IWDG_Init(void);

extern void PWMA_Init(void);
extern void TMR0_Init(void);
extern void TMR1_Init(void);
extern void TMR3_Init(void);
extern void TMR4_Init(void);
extern void TMR11_Init(void);
extern void EXIT3_Init(void);



/* --------------------------------------------------------------------------
 * AM32 2.21 Mcu-layer contract (firmware/Mcu/8051u/Src/am32_221_contract.c)
 *
 * These exist so AM32 2.21's Src/main.c can be linked later.  Nothing in the
 * current firmware/Src/main.c calls them.  Each one documents in the .c file
 * what 2.21 does on the f051 and why the AI8051U version is empty or different.
 *
 * getSmoothedCurrent() is deliberately absent: 2.21 defines it in Src/main.c
 * itself, so providing it here would be a duplicate symbol at link time.
 * -------------------------------------------------------------------------- */
/* 2.21 Src/main.c:335 的 runtime comp_pwm 副本。
 *
 * 保留变量本身（2.21 的 main.c 需要它），但**相函数不要读它**：
 * 实测相函数读这个独立变量会掉速（见 AGENTS.md「相函数读独立变量会掉速」），
 * 读 eepromBuffer.eeppack.comp_pwm 正常。
 *
 * 为了让 2.21 的运行时覆盖仍然生效，凡是写 temp_comp_pwm 的地方都要同时写
 * eeppack.comp_pwm —— 用下面的宏统一，避免漏写。 */
extern volatile uint8_t temp_comp_pwm;

/* 设置 temp_comp_pwm 并同步到相函数实际读的字段。 */
#define SET_TEMP_COMP_PWM(v)  do { temp_comp_pwm = (uint8_t)(v); \
                                   eepromBuffer.eeppack.comp_pwm = (uint8_t)(v); } while (0)
extern void initAfterJump(void);         /* 2.21 peripherals.c:39  (no-op)  */
extern void enableCorePeripherals(void); /* 2.21 peripherals.c:563 (no-op)  */
extern void setIndividualRGBLed(uint8_t red, uint8_t green, uint8_t blue);
#endif /* INC_PERIPHERALS_H_ */
