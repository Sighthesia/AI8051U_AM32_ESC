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
#define ENGINE_MAX_STARTUP_DUTY      14U
#define ENGINE_START_INTERVAL_US     6000U
#define ENGINE_MIN_INTERVAL_US       1200U
#define ENGINE_ACCEL_STEP_US         60U
#define ENGINE_OPEN_LOOP_STEPS       80U
#define ENGINE_BLANKING_US           150U
#define ENGINE_BLANKING_TICKS        3U
#define ENGINE_LOCK_EDGES            6U
#define ENGINE_START_TIMEOUT_TICKS   60000UL
#define ENGINE_MIN_EDGE_US           80U
#define ENGINE_MAX_EDGE_US           30000U
#define ENGINE_EDGE_SAMPLES          3U
#define ENGINE_RESTART_LIMIT         5U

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
static volatile uint8_t engine_restart_count = 0U;
static volatile uint8_t engine_have_last_edge = 0U;
static volatile uint16_t engine_open_interval = ENGINE_START_INTERVAL_US;
static volatile uint16_t engine_closed_interval = ENGINE_START_INTERVAL_US;
static volatile uint32_t engine_start_ticks = 0UL;
static volatile uint16_t engine_commutation_stamp = 0U;
static volatile uint16_t engine_last_edge_stamp = 0U;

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

static void engineFallbackToOpenLoop(void)
{
    uint16_t duty;

    if (engine_restart_count >= ENGINE_RESTART_LIMIT) {
        engineStopOnFault();
        return;
    }
    engine_restart_count++;
    maskPhaseInterrupts();
    DISABLE_COM_TIMER_INT();
    engine_state = ENGINE_OPEN_LOOP;
    engine_open_steps = 0U;
    engine_lock_edges = 0U;
    engine_bad_edges = 0U;
    engine_have_last_edge = 0U;
    engine_start_ticks = 0UL;
    engine_open_interval = ENGINE_START_INTERVAL_US;
    engine_closed_interval = ENGINE_START_INTERVAL_US;
    engine_commutation_stamp = INTERVAL_TIMER_COUNT();
    engine_last_edge_stamp = 0U;
    duty = (uint16_t)(((uint32_t)PWM_AUTORELOAD *
                       ENGINE_START_DUTY_PERCENT) / 100UL);
    SET_DUTY_CYCLE_ALL(duty);
    engine_cmp_waiting = 1U;
    engine_cmp_armed = 0U;
    engine_cmp_blank_ticks = ENGINE_BLANKING_TICKS;
    SET_AND_ENABLE_COM_INT(engine_open_interval);
}

static uint16_t engineFilteredInterval(uint16_t old_interval,
                                       uint16_t measured_interval)
{
    /* AM32 2.21 commutation_interval smoothing, adapted from
     * docs/ref/AM32/Src/main.c:919-929 and zcfoundroutine():1635-1641.
     * The production profile fixes advance=0 because it has no EEPROM input. */
    return (uint16_t)((3UL * (uint32_t)old_interval +
                       (uint32_t)measured_interval) >> 2);
}

static void engineScheduleFallbackCommutation(void)
{
    uint16_t elapsed_us;
    uint16_t delay_us;

    if (engine_state != ENGINE_HANDOFF && engine_state != ENGINE_CLOSED_LOOP) {
        return;
    }
    elapsed_us = (uint16_t)(INTERVAL_TIMER_COUNT() -
                            engine_commutation_stamp);
    if (elapsed_us < engine_closed_interval) {
        delay_us = (uint16_t)(engine_closed_interval - elapsed_us);
    } else {
        delay_us = ENGINE_MIN_EDGE_US;
    }
    if (delay_us < ENGINE_MIN_EDGE_US) delay_us = ENGINE_MIN_EDGE_US;
    SET_AND_ENABLE_COM_INT(delay_us);
}

static void engineRejectComparatorEdge(void)
{
    engine_cmp_armed = 0U;
    /* CMP remains masked until TMR0 performs the next physical commutation. */
    engine_cmp_waiting = 0U;
    engine_cmp_blank_ticks = 0U;
    maskPhaseInterrupts();
    if (engine_state == ENGINE_OPEN_LOOP) {
        engine_lock_edges = 0U;
        return;
    }
    if (engine_bad_edges < 0xFFU) engine_bad_edges++;
    if (engine_bad_edges >= 3U) {
        engineFallbackToOpenLoop();
        return;
    }
    /* Keep the bridge moving, but do not let this rejected edge schedule a
     * high-frequency replacement commutation. The next TMR0 event runs the
     * normal engineApplyStep() blanking/re-arm sequence. */
    engineScheduleFallbackCommutation();
}

static void engineUpdateStartupDuty(void)
{
    uint16_t duty_percent;
    uint16_t duty;

    if (engine_open_steps >= ENGINE_OPEN_LOOP_STEPS) {
        duty_percent = ENGINE_MAX_STARTUP_DUTY;
    } else {
        duty_percent = (uint16_t)(ENGINE_START_DUTY_PERCENT +
            (((uint32_t)(ENGINE_MAX_STARTUP_DUTY - ENGINE_START_DUTY_PERCENT) *
              (uint32_t)engine_open_steps) /
             (uint32_t)ENGINE_OPEN_LOOP_STEPS));
    }
    duty = (uint16_t)(((uint32_t)PWM_AUTORELOAD *
                       (uint32_t)duty_percent) / 100UL);
    SET_DUTY_CYCLE_ALL(duty);
}

static void engineApplyStep(void)
{
    maskPhaseInterrupts();
    CMPIF = 0;
    comStep((int)engine_step);
    engine_rising = (uint8_t)(engine_step & 1U);
    minimal_rising = engine_rising;
    /* TMR1 is free-running. Keep an absolute commutation stamp so the
     * comparator path can measure both commutation-to-ZC and ZC-to-ZC time. */
    engine_commutation_stamp = INTERVAL_TIMER_COUNT();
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
    engine_restart_count = 0U;
    engine_have_last_edge = 0U;
    engine_open_interval = ENGINE_START_INTERVAL_US;
    engine_closed_interval = ENGINE_START_INTERVAL_US;
    engine_start_ticks = 0UL;
    engine_commutation_stamp = INTERVAL_TIMER_COUNT();
    engine_last_edge_stamp = 0U;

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
                                   ENGINE_START_DUTY_PERCENT) / 100UL));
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
    if (engine_cmp_waiting) {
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
        /* A stalled rotor can still make PWM-coupled comparator edges. The
         * timeout is measured from the last physical commutation, not from
         * comparator activity, so noise cannot keep the bridge alive. */
        if ((uint16_t)(INTERVAL_TIMER_COUNT() - engine_commutation_stamp) >
            (uint16_t)((uint32_t)engine_closed_interval * 3UL)) {
            engineFallbackToOpenLoop();
        }
    }
}

void minimalEngineComparatorEdge(void)
{
    uint8_t sample;
    uint8_t level;
    uint16_t edge_us;
    uint16_t period_us;
    uint16_t reference_us;
    uint16_t window_min_us;
    uint16_t window_max_us;

    if (!engine_cmp_armed) return;
    /* AM32's filter_level loop samples the comparator after the interrupt
     * latch (reference docs/ref/AM32/Src/main.c:943-973). The expected
     * post-edge level is the inverse of `rising`; seeing the pre-edge level in
     * any sample rejects this interrupt. */
    level = engine_rising ? 0U : 1U;
    for (sample = 0U; sample < ENGINE_EDGE_SAMPLES; sample++) {
        if ((uint8_t)getCompOutputLevel() != level) {
            engineRejectComparatorEdge();
            return;
        }
    }
    reference_us = (engine_state == ENGINE_OPEN_LOOP) ?
                   engine_open_interval : engine_closed_interval;
    window_min_us = (uint16_t)(reference_us >> 2);
    if (window_min_us < ENGINE_BLANKING_US) window_min_us = ENGINE_BLANKING_US;
    if (window_min_us < ENGINE_MIN_EDGE_US) window_min_us = ENGINE_MIN_EDGE_US;
    window_max_us = (uint16_t)(((uint32_t)reference_us * 3UL) >> 2);
    if (window_max_us > ENGINE_MAX_EDGE_US) window_max_us = ENGINE_MAX_EDGE_US;
    edge_us = (uint16_t)(INTERVAL_TIMER_COUNT() - engine_commutation_stamp);
    if (edge_us < window_min_us || edge_us > window_max_us) {
        engineRejectComparatorEdge();
        return;
    }

    if (engine_have_last_edge) {
        period_us = (uint16_t)(INTERVAL_TIMER_COUNT() - engine_last_edge_stamp);
        if (period_us < (uint16_t)(reference_us >> 1) ||
            (uint32_t)period_us > ((uint32_t)reference_us +
                                   ((uint32_t)reference_us >> 1))) {
            engineRejectComparatorEdge();
            return;
        }
    } else {
        /* The first edge only seeds the edge-to-edge measurement. */
        period_us = reference_us;
    }
    engine_last_edge_stamp = INTERVAL_TIMER_COUNT();
    engine_have_last_edge = 1U;
    engine_cmp_armed = 0U;
    maskPhaseInterrupts();
    if (engine_state == ENGINE_OPEN_LOOP) {
        if (engine_lock_edges < ENGINE_LOCK_EDGES) engine_lock_edges++;
        if (engine_lock_edges >= ENGINE_LOCK_EDGES) {
            /* AM32 uses the filtered 60-degree interval and waits half of it
             * from the zero crossing to the next commutation. */
            engine_closed_interval = engineFilteredInterval(
                engine_open_interval, period_us);
            SET_AND_ENABLE_COM_INT((uint16_t)(engine_closed_interval >> 1));
            engine_state = ENGINE_HANDOFF;
        }
        return;
    }

    if (engine_state == ENGINE_CLOSED_LOOP) {
        engine_closed_interval = engineFilteredInterval(
            engine_closed_interval, period_us);
        /* Minimal production profile has no auto-advance parameter. */
        SET_AND_ENABLE_COM_INT((uint16_t)(engine_closed_interval >> 1));
        engine_bad_edges = 0U;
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
        if (engine_open_steps < 0xFFFFU) engine_open_steps++;
        engineUpdateStartupDuty();
        engineApplyStep();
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
    /* The startup timeout only bounds the open-loop acquisition phase. A
     * successful handoff starts a new closed-loop lifetime; it must not inherit
     * the elapsed open-loop tick count. */
    engine_start_ticks = 0UL;
    /* engineApplyStep() starts blanking; only after this physical commutation
     * may minimalEngineTick() re-arm CMP. */
}

#endif /* ESC_MINIMAL_ENGINE */
