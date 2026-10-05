/*
 * motor_test.c - fixed-duty, time-limited bench test gate
 *
 * The command layer never writes PWM registers. It only supplies a temporary
 * input value to AM32 setInput(), so normal commutation and protections remain
 * in the control path.
 */
#include "motor_test.h"
#include "targets.h"
#include "peripherals.h"
#include "phaseouts.h"
#include "common.h"

extern volatile char armed;
/* ⚠ 必须与 app/Inc/common.h / app/Src/main.c 一致（含 volatile）：running
 *   由 main() 写、被 TMR4 的 20kHz 循环读；signaltimeout 由那个循环累加、
 *   被 main() 的 escSerialPoll() 清零。C102 会抓住限定符不一致，
 *   tools/verify-isr-shared-state.py 会提前抓住。 */
extern volatile uint8_t running;
extern uint16_t duty_cycle_setpoint;
extern volatile uint16_t signaltimeout;
extern volatile uint16_t newinput;
extern volatile char input_ready;

static volatile uint8_t test_armed;
static volatile uint8_t test_active;
static volatile uint8_t test_duty_percent;
static volatile uint16_t test_remaining_ticks;
static volatile uint16_t motor_test_disabled_sink;
static volatile uint8_t test_expired;

void motorTestArm(void)
{
    test_armed = 0;
    test_active = 0;
    test_expired = 0;

#if ESC_MOTOR_TEST_ENABLE
    if (!driverFaultPresent()) {
        test_armed = 1;
        newinput = 1000U;       /* explicit test authorization holds zero throttle */
        input_ready = 1;
        signaltimeout = 0;
    }
#endif
}

uint8_t motorTestRun(uint8_t duty_percent, uint16_t duration_ms)
{
#if ESC_MOTOR_TEST_ENABLE
    if (!test_armed || test_active || driverFaultPresent() || driverFaultLatched()) {
        return 0;
    }
    if (duty_percent == 0U || duty_percent > MOTOR_TEST_MAX_DUTY_PERCENT ||
        duration_ms == 0U || duration_ms > MOTOR_TEST_MAX_DURATION_MS) {
        return 0;
    }
    /* The normal AM32 arming chain must already have completed. The debug
     * command is authorization only; it cannot bypass arming. */
    if (!armed || running) {
        return 0;
    }

    escSetPowerStageEnable(1);
    if (driverFaultPresent() || driverFaultLatched()) {
        escSetPowerStageEnable(0);
        return 0;
    }
    test_duty_percent = duty_percent;
    test_remaining_ticks = (uint16_t)((uint32_t)duration_ms *
                                      (LOOP_FREQUENCY_HZ / 1000UL));
    test_active = 1;
    test_expired = 0;
    signaltimeout = 0;
    return 1;
#else
    /* Keep the safety build warning-free without changing its no-op result. */
    motor_test_disabled_sink = (uint16_t)duty_percent;
    motor_test_disabled_sink = duration_ms;
    return 0;
#endif
}

void motorTestStop(void)
{
    test_active = 0;
    test_armed = 0;
    test_duty_percent = 0;
    test_remaining_ticks = 0;
    test_expired = 0;
    duty_cycle_setpoint = 0;
    newinput = 1000U;
    input_ready = 1;
    allOff();
    driverDisable();
}

void motorTestPoll(void)
{
    if (!test_active) {
        return;
    }
    if (driverFaultPresent() || driverFaultLatched() ||
        signaltimeout > (LOOP_FREQUENCY_HZ >> 1) || test_expired) {
        motorTestStop();
        return;
    }
}

void motorTestTick(void)
{
    if (test_active && test_remaining_ticks != 0U) {
        test_remaining_ticks--;
        if (test_remaining_ticks == 0U) {
            test_expired = 1;
        }
    }
}

uint8_t motorTestIsActive(void)
{
    return test_active;
}

uint8_t motorTestIsArmed(void)
{
    return test_armed;
}

uint16_t motorTestRequestedInput(void)
{
    if (!test_active) {
        return 0;
    }
    return (uint16_t)(47U + ((uint16_t)test_duty_percent * 2000U) / 100U);
}
