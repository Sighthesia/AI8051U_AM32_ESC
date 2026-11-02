/*
 * am32_221_contract.c
 *
 * Mcu-layer symbols that AM32 2.21's Src/main.c expects the platform layer to
 * provide, prepared ahead of the stage-B adoption of that file.
 *
 * Nothing in this file is called by the current (2.18-derived) firmware/Src/
 * main.c.  It exists so that the 2.21 main.c can link later without having to
 * invent these functions in a hurry, and so that every decision about what
 * each one should mean on an AI8051U is written down next to the code instead
 * of being re-derived then.
 *
 * Reference source of truth: firmware/AM32Core/upstream/ (AM32 2.21, verbatim,
 * checked by tools/am32_provenance.py).  Symbol audit:
 * firmware/AM32Core/upstream/Src/main.c + Mcu/f051/**.
 *
 * Deliberately NOT definitions from here (they are already defined elsewhere,
 * and a duplicate definition would fail the link):
 *
 *   getSmoothedCurrent()  - AM32 2.21 defines it in Src/main.c:820.  A second
 *                           definition in the Mcu layer would be a duplicate
 *                           symbol the moment 2.21's main.c is linked.  The
 *                           f051 Mcu/ tree does not define it either; only
 *                           main.c does.  So: not provided here.  If a future
 *                           non-main.c consumer needs it, it must be moved into
 *                           main.c's interface first, not duplicated.
 *   enableCorePeripherals - see the stub below; provided as a no-op because
 *                           the work is already done by the port's own init
 *                           path, and re-doing it after the gate would be a
 *                           real hazard, not a formality.
 */
#include "peripherals.h"
#include "commutate.h"
#include "targets.h"

/* ========================================================================= */
/* temp_comp_pwm                                                             */
/* ========================================================================= */
/*
 * Source: AM32 2.21, `volatile uint8_t temp_comp_pwm;` in
 *         firmware/AM32Core/upstream/Src/main.c:335, declared extern in
 *         upstream/Inc/common.h:34.
 *
 * Semantics (2.21): a *temporary* copy of the `comp_pwm` setting that the
 * running state machine may override without touching the stored setting.
 * 2.21 writes it in five places, all of them runtime decisions:
 *   Src/main.c:812   loadEEpromSettings() seeds it from the setting
 *   Src/main.c:1515  throttle back above the dead band -> restore the setting
 *   Src/main.c:1522  brake-on-zero-throttle mode 1 (coast) -> force 0
 *   Src/main.c:1526  brake-on-zero-throttle mode 2 (brake) -> force 1
 *   Src/main.c:1837  rc_car_reverse forces it off
 *   Src/main.c:2290  back-EMF timeout (rotation stopped) -> restore the setting
 * The consumers are the phase output functions themselves
 * (upstream/Mcu/f051/Src/phaseouts.c uses `if (!temp_comp_pwm)` in all six
 * steps, allpwm, twoChannelForward and twoChannelReverse), i.e. it selects
 * complementary PWM versus plain PWM at the moment a step is applied.
 *
 * On this port (2.18 lineage) there is no such variable: firmware/Src/main.c
 * has no brake-on-zero-throttle state machine, so nothing ever had to override
 * the setting at runtime and phaseouts.c read eepromBuffer.eeppack.comp_pwm
 * directly.  That is now switched to temp_comp_pwm (same file, nine sites) and
 * the variable is seeded once from the setting in loadEEpromSettings(), so the
 * sampling time and the value are identical to before.
 *
 * Type note: 2.21 declares it `volatile`.  It is not qualified volatile here
 * because this port's only writers are loadEEpromSettings() (foreground, before
 * the 20 kHz loop is enabled) and -- in stage B -- the 2.21 main.c itself; no
 * ISR assigns it while phaseouts.c reads it in the commutation ISR.  Adding
 * `volatile` would only cost code size in the six phase functions.  If a later
 * change makes an ISR write it, the qualifier has to be restored on both the
 * definition and the extern, not just here.
 *
 * UNVERIFIED: that `volatile` is unnecessary on this port is a static reading
 * of the current call graph.  The six-phase PWM waveform has not been
 * re-measured with the variable in place; the only evidence for "no behaviour
 * change" is that the value is the same and the read happens at the same point.
 */
uint8_t temp_comp_pwm;

/* ========================================================================= */
/* initAfterJump                                                             */
/* ========================================================================= */
/*
 * Source: AM32 2.21, `void initAfterJump(void)` in
 *         firmware/AM32Core/upstream/Mcu/f051/Src/peripherals.c:39, declared in
 *         upstream/Mcu/f051/Inc/peripherals.h:28.  Called from
 *         upstream/Src/main.c:1803 (non-NXP branch) as the FIRST of
 *         initAfterJump -> checkDeviceInfo -> initCorePeripherals ->
 *         enableCorePeripherals -> loadEEpromSettings.
 *
 * What 2.21's f051 version actually does (peripherals.c:39-71):
 *   1. copy 48 words of the application's vector table from
 *      APPLICATION_ADDRESS to 0x20000000  (Cortex-M0 has no VTOR)
 *   2. enable the SYSCFG peripheral clock through RCC->APB2ENR
 *   3. set SYSCFG->CFGR1 MEM_MODE to remap SRAM at 0x00000000
 *   4. SysTick_Config(SystemCoreClock / 1000) and __enable_irq()
 *
 * Why none of that can be transcribed:
 *   - there is no vector table to copy: the AI8051U vectors are fixed
 *     hardware addresses (0000H..01FFH in the code space) and the C251
 *     startup module installs the handlers there -- this image has no
 *     bootloader to hand over from (see initAfterReset(), and the Direct App
 *     comment in firmware/Src/main.c above the initAfterReset() call);
 *   - SYSCFG / SRAM remap do not exist on this MCU;
 *   - SysTick does not exist; the 1 ms tick is TMR4 (20 kHz, LOOP_FREQUENCY_HZ)
 *     and the commutation timer is TMR0, both started by TMR0_Init()/
 *     TMR4_Init() inside initCorePeripherals().
 *
 * Why it is empty rather than "do the reset-time init here": every action a
 * reset entry point could take is already performed, in a validated order, by
 * the existing main():
 *     initAfterReset()        CKCON, WTST, EAXFR, IAP_TPS   (main.c, first call)
 *     directAppInit()         safe gate-driver GPIO state
 *     initCorePeripherals()   clock, GPIO, comparator, PWM, timers
 * If this stub duplicated work it would run *after* the Direct App safety gate
 * in any future call order and could re-enable something the gate turned off.
 * An empty function cannot.
 *
 * Known gap, not hidden: `__enable_irq()` has no AI8051U counterpart here.
 * 2.21 relies on initAfterJump() to enable interrupts globally; this port
 * enables them explicitly at the points that need them (ET0 = 1 / IE2 |= 0x40
 * in main(), and __enable_irq() inside the tunes).  A 2.21 main.c that expects
 * initAfterJump() to have enabled EA would therefore run with EA still at its
 * reset value until main() reaches its own `ET0 = 1;`.  That has to be handled
 * when the 2.21 main.c is actually adopted, and the fix belongs in that
 * adoption's call-order review, not silently here.
 */
void initAfterJump(void)
{
	/* Intentionally empty.  2.21's f051 semantics (vector table copy, SYSCFG
	 * clock, SRAM remap, SysTick) have no counterpart on AI8051U; the reset
	 * time setup they stand in for is already done by initAfterReset() and
	 * initCorePeripherals() before this could run.  See the block comment. */
}

/* ========================================================================= */
/* enableCorePeripherals                                                     */
/* ========================================================================= */
/*
 * Source: AM32 2.21, `void enableCorePeripherals()` in
 *         firmware/AM32Core/upstream/Mcu/f051/Src/peripherals.c:563, declared in
 *         upstream/Mcu/f051/Inc/peripherals.h:47.  Called from
 *         upstream/Src/main.c:1802 / 1808, i.e. AFTER initCorePeripherals()
 *         and (in the non-NXP branch) BEFORE loadEEpromSettings().
 *
 * Why 2.21 needs it as a separate step: on the f051 the init functions only
 * program the timers; the outputs stay off until this call enables TIM1 CH1..3,
 * CH1N..CH3N, CH4 (the ADC read trigger) and the input-capture timer, then
 * EnableCounter + EnableAllOutputs + GenerateEvent_UPDATE.
 *
 * Why this port does not, and why repeating it would be wrong:
 *   - PWMA_Init() already programs the whole timer (prescaler, ARR, dead time,
 *     CCMR, CR2) and, for AI8051U_DIRECT_APP, deliberately leaves CCER1/CCER2/
 *     PWMA_ENO at 0, BKR at 0 and CR1 stopped -- the bridge must stay inert
 *     until directAppMotorEnablePermitted() returns true;
 *   - the channel enables are applied per step by phaseouts.c, exactly as the
 *     step requires (CCER1/CCER2 written by phaseAB()..phaseAC());
 *   - the bench path re-enables the timer/outputs explicitly with
 *     directAppBenchReleasePwm() AFTER the DRV8320H is awake, which is the
 *     correct order for this board (the gate pins must not carry PWM while the
 *     driver is still in shutdown);
 *   - so an enableCorePeripherals() that set PWMA_ENO/BKR/CR1 would re-open the
 *     PWM path unconditionally, i.e. it could energise the bridge before the
 *     gate check and before the driver wake-up.  That is the one thing the
 *     Direct App design forbids.
 *
 * Hence: a no-op, kept only so the symbol exists with the 2.21 signature.
 *
 * UNVERIFIED: whether 2.21's main.c depends on any side effect of its own
 * enableCorePeripherals() beyond the timer enables (the f051 body also calls
 * send_LED_RGB()/LED init under USE_LED_STRIP/USE_RGB_LED, neither of which is
 * defined for this target).  Reviewing that is part of stage B, when the file
 * is actually linked.
 */
void enableCorePeripherals(void)
{
	/* Intentionally empty: PWM channel enable, counter start and master output
	 * enable are performed by PWMA_Init() + phaseouts.c per step, and by
	 * directAppBenchReleasePwm() after the driver wake-up.  Doing it here would
	 * bypass the Direct App safety gate.  See the block comment. */
}

/* ========================================================================= */
/* setIndividualRGBLed                                                       */
/* ========================================================================= */
/*
 * Source: AM32 2.21, `void setIndividualRGBLed(uint8_t red, uint8_t green,
 *         uint8_t blue)` in upstream/Mcu/f051/Src/peripherals.c:487, declared
 *         in upstream/Mcu/f051/Inc/peripherals.h:42.  Both the declaration and
 *         the definition sit inside `#ifdef USE_RGB_LED`.
 *
 * Callers in 2.21: Src/main.c:1150, 1374, 1858 -- every one of them is inside
 * `#ifdef USE_RGB_LED` as well.
 *
 * This port does not define USE_RGB_LED, and cannot: the board has one status
 * LED on P4.1 (STATUS_LED_PIN, single colour, already used for state), plus a
 * DRV8320H with no RGB LED net.  So no code path can call this function today.
 *
 * It is still provided (empty) because a future 2.21 main.c may carry the
 * `#ifdef USE_RGB_LED` blocks in a form the preprocessor still compiles, and a
 * missing symbol at link time is a much worse failure mode than an empty one.
 * Emitting nothing is the correct behaviour for a board without the LED: 2.21
 * uses it as a pure status indicator, never as an input to a control decision.
 */
void setIndividualRGBLed(uint8_t red, uint8_t green, uint8_t blue)
{
	/* Unused on this board (no RGB LED, USE_RGB_LED undefined).  The
	 * parameters are cast away so a strict C251 build does not warn. */
	(void)red;
	(void)green;
	(void)blue;
}
