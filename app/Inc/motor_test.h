/* motor_test.h - guarded fixed-duty bench test state */
#ifndef INC_MOTOR_TEST_H_
#define INC_MOTOR_TEST_H_

#include "nstdint.h"

#define MOTOR_TEST_MAX_DUTY_PERCENT 20U
#define MOTOR_TEST_MAX_DURATION_MS  2000U

extern void motorTestArm(void);
extern uint8_t motorTestRun(uint8_t duty_percent, uint16_t duration_ms);
extern void motorTestStop(void);
extern void motorTestPoll(void);
extern void motorTestTick(void);
extern uint8_t motorTestIsActive(void);
extern uint8_t motorTestIsArmed(void);
extern uint16_t motorTestRequestedInput(void);

#endif /* INC_MOTOR_TEST_H_ */
