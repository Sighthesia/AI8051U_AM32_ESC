/*
 * commutate.c
 *
 * 换相 / BEMF 过零捕获。蓝本：docs/ref/AM32/Src/main.c @ v2.21
 * （commutate / interruptRoutine / PeriodElapsedCallback / zcfoundroutine / getBemfState）
 *
 * AM32 2.21 把全部换相关全局量（step / rising / commutation_* / pwmSin /
 * phase_A_position …）收进了 main.c，本文件只保留换相算法本身，
 * 平台相关的寄存器操作走 Mcu/8051u 层的 peripherals.h / commutate.h 宏。
 */
#include "input.h"
#include "main.h"
#include "eeprom.h"
#include "phaseouts.h"
#include "commutate.h"
#include "peripherals.h"

void changeCompInput(void)
{
	if (rising) {
		ENABLE_FALL_INTERRUPT();
	} else {
		ENABLE_RISE_INTERRUPT();
	}
}

/*
  换相步序 0 基（comStepTable[0..5] = AB,CB,CA,BA,BC,AC），
  与上游 comStep(1..6) 逐一对应（port_step = upstream_step - 1）。

  rising 极性按上游逐支折算，**两支不同**：
   上游正转 `rising = up_step % 2` → 0 基即 `!(step % 2)`
   上游反转 `rising = !(up_step % 2)` → 0 基即 `step % 2`
  2.18 基线移植把两支都写成 `step % 2`，正转极性是错的；
  若两支都写成 `!(step % 2)` 则反转极性是错的。
  改动 BEMF 极性后必须台架确认正转能建立换相。
*/
void commutate(void)
{
	if (forward) {
		step++;
		if (step > 5) {
			step = 0;
			desync_check = 1;
		}
		rising = !(step % 2);
	} else {
		step--;
		if (step < 0) {
			step = 5;
			desync_check = 1;
		}
		rising = step % 2;
	}
#ifdef INVERTED_EXTI
	rising = !rising;
#endif
	__disable_irq();	// don't let dshot interrupt
	if (!prop_brake_active) {
		(*comStepTable[step])();
	}
	__enable_irq();
	changeCompInput();
#ifndef NO_POLLING_START
	if (average_interval > polling_mode_changeover + 500) {
		old_routine = 1;
	}
#endif
	bemfcounter = 0;
	zcfound = 0;
	commutation_intervals[step] = commutation_interval;
}

void interruptRoutine(void)
{
	uint8_t i;
	// 2.21 起不再用 average_interval 做卡死判定（低转速工况会误杀）
	for (i = 0; i < filter_level; i++) {
		if (getCompOutputLevel() == rising) {
			return;
		}
	}
	__disable_irq();
	maskPhaseInterrupts();
	lastzctime = thiszctime;
	thiszctime = INTERVAL_TIMER_COUNT();
	SET_INTERVAL_TIMER_COUNT(0);
	SET_AND_ENABLE_COM_INT(waitTime + 1);	// enable COM_TIMER interrupt
	__enable_irq();
}

void PeriodElapsedCallback(void)
{
	DISABLE_COM_TIMER_INT();	// disable interrupt
	commutate();
	commutation_interval = ((commutation_interval) + ((lastzctime + thiszctime) >> 1)) >> 1;
	if (!eepromBuffer.eeppack.auto_advance) {
		advance = (commutation_interval * temp_advance) >> 6;	// 60 divde 64 0.9375 degree increments
	} else {
		advance = (commutation_interval * auto_advance_level) >> 6;	// 60 divde 64 0.9375 degree increments
	}
	waitTime = (commutation_interval >> 1) - advance;
	if (!old_routine) {
		enableCompInterrupts();
	}
	if (zero_crosses < 10000) {
		zero_crosses++;
	}
}

void zcfoundroutine(void)	// only used in polling mode, blocking routine.
{
	thiszctime = INTERVAL_TIMER_COUNT();
	SET_INTERVAL_TIMER_COUNT(0);
	commutation_interval = (thiszctime + (3 * commutation_interval)) >> 2;
	advance = (temp_advance * commutation_interval) >> 6;	// 0.9375 degree increments
	waitTime = commutation_interval / 2 - advance;

	while ((INTERVAL_TIMER_COUNT()) < (waitTime)) {
		if (zero_crosses < 5) {
			break;
		}
	}

	COM_TIMER_COUNT(waitTime + 1);	// enable COM_TIMER interrupt
	commutate();
	bemfcounter = 0;
	bad_count = 0;

	zero_crosses++;
#ifdef NO_POLLING_START	// changes to interrupt mode after 2 zero crosses, does not re-enter
	if (zero_crosses > 2) {
		old_routine = 0;
		enableCompInterrupts();	// enable interrupt
	}
#else
	if (eepromBuffer.eeppack.stall_protection || eepromBuffer.eeppack.rc_car_reverse) {
		if (zero_crosses >= 20 && commutation_interval <= 2000) {
			old_routine = 0;
			enableCompInterrupts();	// enable interrupt
		}
	} else {
		if (commutation_interval < polling_mode_changeover) {
			old_routine = 0;
			enableCompInterrupts();	// enable interrupt
		}
	}
#endif
}

void getBemfState(void)
{
	static char current_state = 0;
	// Get current comparator output level
	current_state = !getCompOutputLevel();	// polarity reversed
	if (rising) {
		if (current_state) {
			bemfcounter++;
		} else {
			bad_count++;
			if (bad_count > bad_count_threshold) {
				bemfcounter = 0;
			}
		}
	} else {
		if (!current_state) {
			bemfcounter++;
		} else {
			bad_count++;
			if (bad_count > bad_count_threshold) {
				bemfcounter = 0;
			}
		}
	}
}
