/*
 * minimal_engine.c - production-only AM32 motor-control core.
 *
 * The six-step output map is deliberately owned by phaseouts.c and remains
 * the AM32 map from docs/ref/AM32/Mcu/g431/Src/phaseouts.c.  This file owns
 * only the smallest state machine needed to get from open-loop acceleration
 * to comparator-timed 30-degree commutation.
 */
#include "targets.h"
#if ESC_MINIMAL_ENGINE

#include "minimal_engine.h"
#include "main.h"
#include "targets.h"
#include "peripherals.h"
#include "phaseouts.h"
#include "commutate.h"

#define ENGINE_START_DUTY_PERCENT    9U
#define ENGINE_MAX_STARTUP_DUTY      12U
#define ENGINE_START_INTERVAL_US     10000U
#define ENGINE_MIN_INTERVAL_US       350U
#define ENGINE_ACCEL_STEP_US         40U
#define ENGINE_OPEN_LOOP_STEPS       60U
#define ENGINE_BLANKING_US           150U
#define ENGINE_BLANKING_TICKS        3U
#define ENGINE_HANDOFF_MIN_EDGE_US   500U
#define ENGINE_LOCK_EDGES            6U
#define ENGINE_START_TIMEOUT_TICKS   60000UL
#define ENGINE_MIN_EDGE_US           80U
#define ENGINE_MAX_EDGE_US           12000U

typedef enum {
    ENGINE_STOPPED = 0,
    ENGINE_OPEN_LOOP,
    ENGINE_HANDOFF,
    ENGINE_CLOSED_LOOP,
    ENGINE_FAULT
} engine_state_t;

static volatile engine_state_t engine_state = ENGINE_STOPPED;
static volatile uint8_t engine_step = 1U;
static volatile uint16_t engine_open_steps = 0U;
static volatile uint8_t engine_lock_edges = 0U;
static volatile uint8_t engine_rising = 1U;
static volatile uint8_t engine_cmp_waiting = 0U;
static volatile uint8_t engine_cmp_armed = 0U;
static volatile uint8_t engine_cmp_blank_ticks = 0U;
static volatile uint8_t engine_bad_edges = 0U;
static volatile uint16_t engine_open_interval = ENGINE_START_INTERVAL_US;
static volatile uint16_t engine_closed_interval = ENGINE_START_INTERVAL_US;
static volatile uint32_t engine_start_ticks = 0UL;
static volatile uint16_t engine_previous_edge_us = 0U;

/* phaseouts.c uses the AM32 runtime switch for complementary PWM.  The
 * minimal engine always uses the validated non-complementary path. */
volatile uint8_t minimal_temp_comp_pwm = 0U;

/* commutate.h's edge-selection macros intentionally use the AM32 name. */
volatile uint8_t minimal_rising = 1U;

static void engineArmExpectedEdge(void)
{
    minimal_rising = engine_rising;
    engine_cmp_waiting = 0U;
    engine_cmp_armed = 1U;
    engine_cmp_blank_ticks = 0U;
    enableCompInterrupts();
}

static void engineStopOnFault(void)
{
    maskPhaseInterrupts();
    engine_cmp_armed = 0U;
    DISABLE_COM_TIMER_INT();
    allOff();
    engine_state = ENGINE_FAULT;
}

static void engineApplyStep(void)
{
    maskPhaseInterrupts();
    CMPIF = 0;
    comStep((int)engine_step);
    engine_rising = (uint8_t)(engine_step & 1U);
    minimal_rising = engine_rising;
    /* TMR1 measures commutation -> zero-crossing: exactly the 30-degree
     * interval needed for the following TMR0 commutation. */
    SET_INTERVAL_TIMER_COUNT(0U);
    engine_cmp_waiting = 1U;
    engine_cmp_armed = 0U;
    engine_cmp_blank_ticks = ENGINE_BLANKING_TICKS;
}

void changeCompInput(uint8_t phase)
{
    maskPhaseInterrupts();
    CMPIF = 0;
    CMPEXCFG = phase;
}

void minimalEngineStart(void)
{
    EA = 0;
    maskPhaseInterrupts();
    DISABLE_COM_TIMER_INT();
    allOff();
    engine_state = ENGINE_STOPPED;
    engine_step = 1U;
    engine_open_steps = 0U;
    engine_lock_edges = 0U;
    engine_cmp_waiting = 0U;
    engine_cmp_armed = 0U;
    engine_cmp_blank_ticks = 0U;
    engine_bad_edges = 0U;
    engine_open_interval = ENGINE_START_INTERVAL_US;
    engine_closed_interval = ENGINE_START_INTERVAL_US;
    engine_start_ticks = 0UL;
    engine_previous_edge_us = 0U;
    SET_INTERVAL_TIMER_COUNT(0U);

    if (!escSetPowerStageEnable(1U)) {
        engine_state = ENGINE_FAULT;
        return;
    }
    halDelayMs(5U);
    if (driverFaultPresent()) {
        engineStopOnFault();
        return;
    }

    SET_AUTO_RELOAD_PWM((uint16_t)PWM_AUTORELOAD);
    SET_DUTY_CYCLE_ALL((uint16_t)(((uint32_t)PWM_AUTORELOAD *
                                   ((ENGINE_START_DUTY_PERCENT > ENGINE_MAX_STARTUP_DUTY) ?
                                    ENGINE_MAX_STARTUP_DUTY : ENGINE_START_DUTY_PERCENT)) /
                                  100UL));
    engineApplyStep();
    engine_state = ENGINE_OPEN_LOOP;
    SET_AND_ENABLE_COM_INT(engine_open_interval);
}

void minimalEngineTick(void)
{
    if (engine_state == ENGINE_STOPPED || engine_state == ENGINE_FAULT) return;
    if (driverFaultPresent()) {
        engineStopOnFault();
        return;
    }

    if (engine_start_ticks < ENGINE_START_TIMEOUT_TICKS) {
        engine_start_ticks++;
    }
    if (engine_cmp_waiting && INTERVAL_TIMER_COUNT() >= ENGINE_BLANKING_US) {
        if (engine_cmp_blank_ticks != 0U) {
            engine_cmp_blank_ticks--;
        } else if (engine_state == ENGINE_CLOSED_LOOP ||
                   (engine_state == ENGINE_OPEN_LOOP &&
                    engine_open_steps >= ENGINE_OPEN_LOOP_STEPS)) {
            engineArmExpectedEdge();
        }
    }
    if (engine_state == ENGINE_OPEN_LOOP) {
        if (engine_start_ticks >= ENGINE_START_TIMEOUT_TICKS) {
            engineStopOnFault();
            return;
        }
    } else if (engine_state == ENGINE_CLOSED_LOOP) {
        /* Three missing edges is a stalled motor, not a reason to reset the
         * MCU.  The bridge is simply made safe and remains stopped. */
        if (INTERVAL_TIMER_COUNT() > (uint16_t)(engine_closed_interval * 3U)) {
            engineStopOnFault();
        }
    }
}

void minimalEngineComparatorEdge(void)
{
    uint8_t level;
    uint16_t edge_us;
    uint16_t delay_us;

    if (!engine_cmp_armed) return;
    level = (uint8_t)getCompOutputLevel();
    if ((engine_rising && level != 0U) || (!engine_rising && level == 0U)) {
        /* A latched edge with the wrong level is usually PWM ringing. Do not
         * immediately re-arm it: enforce the same blanking window as after a
         * real commutation. */
        engine_cmp_armed = 0U;
        engine_cmp_waiting = 1U;
        engine_cmp_blank_ticks = ENGINE_BLANKING_TICKS;
        if (engine_state == ENGINE_OPEN_LOOP) engine_lock_edges = 0U;
        else if (engine_bad_edges < 0xFFU) engine_bad_edges++;
        return;
    }

    edge_us = INTERVAL_TIMER_COUNT();
    if (edge_us < ENGINE_MIN_EDGE_US || edge_us > ENGINE_MAX_EDGE_US ||
        (engine_state == ENGINE_OPEN_LOOP &&
         edge_us < ENGINE_HANDOFF_MIN_EDGE_US)) {
        engine_cmp_armed = 0U;
        engine_cmp_waiting = 1U;
        engine_cmp_blank_ticks = ENGINE_BLANKING_TICKS;
        if (engine_state == ENGINE_OPEN_LOOP) engine_lock_edges = 0U;
        else if (engine_bad_edges < 0xFFU) engine_bad_edges++;
        return;
    }
    if (engine_previous_edge_us != 0U &&
        ((uint32_t)edge_us * 4UL <
             (uint32_t)engine_previous_edge_us * 3UL ||
         (uint32_t)edge_us * 4UL >
             (uint32_t)engine_previous_edge_us * 5UL)) {
        engine_lock_edges = 0U;
        engine_previous_edge_us = 0U;
        engine_cmp_armed = 0U;
        engine_cmp_waiting = 1U;
        engine_cmp_blank_ticks = ENGINE_BLANKING_TICKS;
        if (engine_state == ENGINE_CLOSED_LOOP && engine_bad_edges < 0xFFU) {
            engine_bad_edges++;
        }
        return;
    }
    engine_previous_edge_us = edge_us;
    if (engine_state == ENGINE_CLOSED_LOOP && engine_bad_edges >= 3U) {
        engineStopOnFault();
        return;
    }
    engine_cmp_armed = 0U;
    engine_bad_edges = 0U;
    maskPhaseInterrupts();
    if (engine_state == ENGINE_OPEN_LOOP) {
        if (engine_lock_edges < ENGINE_LOCK_EDGES) engine_lock_edges++;
        if (engine_lock_edges >= ENGINE_LOCK_EDGES) {
            /* The edge is 30 electrical degrees after commutation.  The same
             * measured interval reaches the next commutation point. */
            delay_us = edge_us;
            engine_closed_interval = edge_us;
            if (delay_us < ENGINE_MIN_EDGE_US) delay_us = ENGINE_MIN_EDGE_US;
            SET_AND_ENABLE_COM_INT(delay_us);
            engine_state = ENGINE_HANDOFF;
        } else {
            /* One accepted edge per open-loop step. The next TMR0 step
             * clears the comparator and starts a fresh blanking interval. */
        }
        return;
    }

    if (engine_state == ENGINE_CLOSED_LOOP) {
        /* BEMF zero crossing is 30 degrees before the next commutation. */
        delay_us = edge_us;
        SET_AND_ENABLE_COM_INT(delay_us);
    }
}

int main(void)
{
    initCorePeripherals();
    minimalEngineStart();
    enableCorePeripherals();
    for (;;) {
        /* The motor engine is entirely interrupt driven. */
        ;
    }
}

void minimalEngineCommutationTimer(void)
{
    if (engine_state == ENGINE_OPEN_LOOP) {
        if (driverFaultPresent()) {
            engineStopOnFault();
            return;
        }
        if (engine_step >= 6U) engine_step = 1U;
        else engine_step++;
        engineApplyStep();
        if (engine_open_steps < 0xFFFFU) engine_open_steps++;
        if (engine_open_interval > ENGINE_MIN_INTERVAL_US + ENGINE_ACCEL_STEP_US) {
            engine_open_interval = (uint16_t)(engine_open_interval - ENGINE_ACCEL_STEP_US);
        } else {
            engine_open_interval = ENGINE_MIN_INTERVAL_US;
        }
        SET_AND_ENABLE_COM_INT(engine_open_interval);
        return;
    }
    if (engine_state != ENGINE_HANDOFF && engine_state != ENGINE_CLOSED_LOOP) return;
    DISABLE_COM_TIMER_INT();
    if (driverFaultPresent()) {
        engineStopOnFault();
        return;
    }
    if (engine_step >= 6U) engine_step = 1U;
    else engine_step++;
    engineApplyStep();
    engine_state = ENGINE_CLOSED_LOOP;
    /* CMP is re-armed by minimalEngineTick() after ENGINE_BLANKING_US. */
}

#endif /* ESC_MINIMAL_ENGINE */
