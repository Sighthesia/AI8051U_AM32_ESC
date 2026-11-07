/*
 * comparator.h
 *
 *  Created on: 2024年12月1日
 *      Author: 17263
 */

#ifndef INC_COMMUTATE_H_
#define INC_COMMUTATE_H_

#include "mcu.h"
#include "direct_app.h"

#define COMP_P46 0x00
#define COMP_P50 0x01
#define COMP_P51 0x02

#if defined(AI8051U_DIRECT_APP) && DIRECT_APP_B1_COMPARATOR_CLOSED
/* Direct App + B1 判定通过：过零走比较器自身中断（向量 21 / 00ABH）。
 * CMPCR1 的 PIE（上升沿）/ NIE（下降沿）既是边沿选择也是中断使能，不像
 * P4IM0 那样可以"只选边沿不使能"，所以把边沿选择记在 comp_edge_rising，
 * 真正的使能仍只发生在 PeriodElapsedCallback() 的 enableCompInterrupts()，
 * 否则 zcfoundroutine() 的低速轮询模式（old_routine）会被 changeCompInput()
 * 提前打开中断。
 * P4.1 口中断（向量 41）在 C251 里无法编码，整个 Direct App 生命周期内
 * 都不能使能，因此 CMPOE 保持 0、P4.1 继续作状态灯。 */
extern uint8_t comp_edge_rising; // 比较器中断边沿：1 = 上升沿
#define ENABLE_RISE_INTERRUPT()		(comp_edge_rising = 1)
#define ENABLE_FALL_INTERRUPT()		(comp_edge_rising = 0)
#define maskPhaseInterrupts()		do { PIE = 0; NIE = 0; } while (0)
#define enableCompInterrupts()		do { CMPIF = 0; \
										if (comp_edge_rising) { NIE = 0; PIE = 1; } \
										else { PIE = 0; NIE = 1; } } while (0)
#else
/* 参考分支（非 Direct App，或 B1 未判定的 Direct App）：比较器结果经 CMPOE
 * 送到 P4.1，过零用 P4.1 口中断（向量 41）。 */
#define ENABLE_RISE_INTERRUPT()		P4IM0 |= 0x02
#define ENABLE_FALL_INTERRUPT()			P4IM0 &= ~0x02
#define maskPhaseInterrupts()	P4INTE &= ~0x02
#define enableCompInterrupts()	P4INTE |= 0x02
#endif

#define getCompOutputLevel()	(CMPRES)

extern bool forward; // 正转
extern bool rising; // 上升沿
extern bool desync_check; // 失步检查
extern bool prop_brake_active; // 比例制动激活
extern bool old_routine; // 旧周期
extern bool zcfound; // 零交叉发现
extern bool do_once_sinemode;
extern uint8_t desync_happened; // 失步标志

extern int8_t step; // 换相步骤
extern uint8_t filter_level; // 滤波等级
extern uint8_t stuckcounter; // 卡住计数器
extern uint8_t bemfcounter; // BEMF计数器
extern uint8_t min_bemf_counts_up;
extern uint8_t min_bemf_counts_down;
extern uint8_t bemf_timeout; // BEMF超时
extern uint8_t bemf_timeout_happened; // BEMF超时标志
extern uint8_t bad_count; // 坏计数
extern uint8_t bad_count_threshold; // 坏计数阈值
extern uint8_t temp_advance; // 临时提前
extern uint8_t auto_advance_level; // 自动提前等级
extern uint8_t stepper_sine;
extern uint8_t changeover_step;

extern uint16_t lastzctime; // 当前零交叉时间
extern uint16_t thiszctime; // 当前零交叉时间
extern uint16_t zero_crosses; // 零交叉
extern uint16_t advance; // 提前
extern uint16_t waitTime; // 换相等待时间
extern uint16_t average_interval; // 平均间隔
extern uint16_t last_average_interval;
extern uint16_t commutation_interval; // 换相间隔

/* [2.21] zcfoundroutine 用它判断何时从轮询模式切到中断模式。
 * 定义在 firmware/Src/main.c，赋值在 Mcu/8051u/Src/eeprom.c 的
 * loadEEpromSettings() 里——2.21 原本在它自己的 loadEEpromSettings 里赋值，
 * 而那个函数在本工程被屏蔽。值为 0 会导致永远留在轮询模式、转速上不去。 */
extern volatile uint32_t polling_mode_changeover;
extern uint16_t commutation_intervals[6]; // 换相间隔数组
extern uint16_t last_commutation_interval;
extern uint16_t step_delay;

extern int16_t phase_A_position;
extern int16_t phase_B_position;
extern int16_t phase_C_position;

extern const int32_t pwmSin[];

extern void changeCompInput(void);
extern void commutate(void);
extern void interruptRoutine(void);
extern void PeriodElapsedCallback(void);
extern void zcfoundroutine(void);
extern void getBemfState(void);
extern void advanceincrement(void);
extern void startMotor(void);

#endif /* INC_COMMUTATE_H_ */
