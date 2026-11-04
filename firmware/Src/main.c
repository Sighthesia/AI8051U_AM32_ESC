#include "main.h"
#include "commutate.h"
#include "direct_app.h"
#include "bench_run.h"
#include "eeprom.h"
#include "mcu.h"
#include "targets.h"
#include "sounds.h"
#include "phaseouts.h"
#include "input.h"
#include "ushot.h"
#include "stc8051u_it.h"
#include "peripherals.h"
#include "kiss_telemetry.h"
#include "functions.h"
#include "adc.h"

#include "stdio.h"
#include "string.h"
#include "version.h"

// Flags
bool armed = 0;
bool crawler_mode = 0;
bool send_telemetry = 0; // 发送遥测标志
bool send_esc_info_flag = 0;
bool maximum_throttle_change_ramp = 1;
uint8_t drive_by_rpm = 0;
uint8_t use_speed_control_loop = 0;
uint8_t running = 0;
uint8_t fast_accel = 0;
int8_t startup_boost = 50;
int8_t reversing_dead_band = 1;
uint16_t enter_sine_angle = 180;

// Speed Control
uint32_t MINIMUM_RPM_SPEED_CONTROL = 1000;
uint32_t MAXIMUM_RPM_SPEED_CONTROL = 100000;

// PID Controllers
fastPID speedPid = { // commutation speed loop time
        { 0 },		  // err
        { 10 },       // kp
        { 0 },        // ki
        { 100 },      // kd
        { 0 },		  // integral
        { 0 },	  // derivative
        { 0 },		  // last_error
        { 0 },        // pid_output
        { 10000 },    // integral_limit
        { 50000 }     // output_limit
};

fastPID currentPid = { // 1khz loop time
        { 0 },        // err
        { 400 },      // kp
        { 0 },        // ki
        { 1000 },     // kd
        { 0 },		  // integral
        { 0 },	  // derivative
        { 0 },		  // last_error
        { 0 },        // pid_output
        { 20000 },    // integral_limit
        { 100000 }    // output_limit
};

fastPID stallPid = { // 1khz loop time
        { 0 },	  // err
        { 1 },        // kp
        { 0 },        // ki
        { 50 },       // kd
        { 0 },		  // integral
        { 0 },	  // derivative
        { 0 },		  // last_error
        { 0 },        // pid_output
        { 10000 },    // integral_limit
        { 50000 }     // output_limit
};

// RPM and Timing
uint16_t e_rpm;
uint16_t k_erpm;
uint32_t e_com_time;
uint32_t target_e_com_time;

// Battery and Current
uint8_t cell_count = 0; // 电池计数器
uint16_t battery_voltage = 0; // 电池电压
int16_t actual_current = 0; // 实际电流
float consumed_current = 0; // 消耗电流
int16_t use_current_limit_adjust; // 电流限制
uint8_t degrees_celsius;

// Stall Protection
float stall_protection_adjust;
uint16_t stall_protect_target_interval = TARGET_STALL_PROTECTION_INTERVAL;

// Telemetry
uint16_t telem_ms_count = 0; // 遥测计数器
uint8_t telemetry_interval_ms = 30; // 遥测间隔

// Counters
uint8_t adc_counter = 0;
uint16_t ledcounter = 0; // LED计数器
uint16_t one_khz_loop_counter = 0; // 1KHz计数器
uint16_t tenkhzcounter = 0; // 20KHz计数器
uint16_t signaltimeout = 0; // 信号计数器
uint16_t low_voltage_count = 0; // 低电压计数器
uint16_t armed_timeout_count = 0; // 握手超时计数器


void tenKhzRoutine(void){
#if DIRECT_APP_BENCH_RUN
	/* Bench run mode keeps the throttle and armed state pinned at 20 kHz, so
	 * the normal AM32 input path below starts the motor and keeps it running. */
	directAppBenchTick();
#endif
	duty_cycle = duty_cycle_setpoint;
	tenkhzcounter++;
	ledcounter++;
	one_khz_loop_counter++;
	if (!armed) {
		if (cell_count == 0) {
			if (inputSet) {
				if (adjusted_input == 0) {
					armed_timeout_count++;
					if (armed_timeout_count > LOOP_FREQUENCY_HZ) { // one second
						if (zero_input_count > 30) {
							/*
							 * Direct App safety gate (firmware/Inc/direct_app.h):
							 * never arm while a safety blocker is open or while
							 * the gate driver reports nFAULT.
							 */
							if (!directAppMotorEnablePermitted()) {
								armed = 0;
								inputSet = 0;
								armed_timeout_count = 0;
							} else {
							armed = 1;
#ifdef USE_LED_STRIP
                            //	send_LED_RGB(0,0,0);
                            delayMicros(1000);
                            send_LED_RGB(0, 255, 0);
#endif
#ifdef USE_RGB_LED
                            GPIOB->BRR = LL_GPIO_PIN_3; // turn on green
                            GPIOB->BSRR = LL_GPIO_PIN_8; // turn on green
                            GPIOB->BSRR = LL_GPIO_PIN_5;
#endif
							if ((cell_count == 0) && LOW_VOLTAGE_CUTOFF) {
								static uint8_t i;
								cell_count = battery_voltage / 370;
								for (i = 0; i < cell_count; i++) {
									playInputTune();
									delayMillis(100);
									RELOAD_WATCHDOG_COUNTER();
								}
							} else {
#ifdef MCU_AT415
								play_tone_flag = 4;
#else
								playInputTune();
#endif
							}
							if (!servoPwm) {
								eepromBuffer.eeppack.rc_car_reverse = 0;
							}
							}
						} else {
							inputSet = 0;
							armed_timeout_count = 0;
						}
					}
				} else {
					armed_timeout_count = 0;
				}
			}
		}
	}

	if (eepromBuffer.eeppack.telemetry_on_interval) {
        telem_ms_count++;
        if (telem_ms_count > ((telemetry_interval_ms - 1 + eepromBuffer.eeppack.telemetry_on_interval) * 20)) {
            // telemetry_on_interval = 1 is a boolean, but it can also be 2 or more to indicate an identifier
            // by making the interval just slightly different with an unique identifier, we can guarantee that many ESCs can communicate on just one signal
            // there will be some collisions but not as many as if two ESCs always tried to talk at once.
            send_telemetry = 1;
            telem_ms_count = 0;
        }
	}

#ifndef BRUSHED_MODE

	if (!stepper_sine) {
#ifndef CUSTOM_RAMP
		if (old_routine && running) {
			// send_LED_RGB(255, 0, 0);
			maskPhaseInterrupts();
			getBemfState();
			if (!zcfound) {
				if (rising) {
					if (bemfcounter > min_bemf_counts_up) {
						zcfound = 1;
						zcfoundroutine();
					}
				} else {
					if (bemfcounter > min_bemf_counts_down) {
						zcfound = 1;
						zcfoundroutine();
					}
				}
			}
		}
#endif
		if (one_khz_loop_counter > PID_LOOP_DIVIDER) { // 1khz PID loop
			one_khz_loop_counter = 0;
            if (use_current_limit && running) {
                use_current_limit_adjust -= (int16_t)(doPidCalculations(&currentPid, actual_current,
                                                          eepromBuffer.eeppack.limits.current * 2 * 100)
                    / 10000);
                if (use_current_limit_adjust < minimum_duty_cycle) {
                    use_current_limit_adjust = minimum_duty_cycle;
                }
                if (use_current_limit_adjust > 2000) {
                    use_current_limit_adjust = 2000;
                }
            }

			if (eepromBuffer.eeppack.stall_protection && running) { // this boosts throttle as the rpm gets lower, for crawlers
												// and rc cars only, do not use for multirotors.
				stall_protection_adjust += (doPidCalculations(&stallPid, commutation_interval,
                                                stall_protect_target_interval));
                if (stall_protection_adjust > 150UL * 10000) {
                    stall_protection_adjust = 150UL * 10000;
                }
                if (stall_protection_adjust <= 0) {
                    stall_protection_adjust = 0;
                }
			}
			if (use_speed_control_loop && running) {
                input_override += doPidCalculations(&speedPid, e_com_time, target_e_com_time);
                if (input_override > 2047UL * 10000) {
                    input_override = 2047UL * 10000;
                }
                if (input_override < 0) {
                    input_override = 0;
                }
                if (zero_crosses < 100) {
                    speedPid.integral = 0;
                }
			}
		}
		if (maximum_throttle_change_ramp) {
			//	max_duty_cycle_change = map(k_erpm, low_rpm_level,
            // high_rpm_level, 1, 40);
#ifdef VOLTAGE_BASED_RAMP
            uint16_t voltage_based_max_change = map(battery_voltage, 800, 2200, 10, 1);
            if (average_interval > 200) {
                max_duty_cycle_change = voltage_based_max_change;
            } else {
                max_duty_cycle_change = voltage_based_max_change * 3;
            }
#else
            if (zero_crosses < 150 || last_duty_cycle < 150) {
                max_duty_cycle_change = RAMP_SPEED_STARTUP;
            } else {
                if (average_interval > 500) {
                    max_duty_cycle_change = RAMP_SPEED_LOW_RPM;
                } else {
                    max_duty_cycle_change = RAMP_SPEED_HIGH_RPM;
                }
            }
#endif
#ifdef CUSTOM_RAMP
   //         max_duty_cycle_change = eepromBuffer[30];
#endif
            if ((duty_cycle - last_duty_cycle) > max_duty_cycle_change) {
                duty_cycle = last_duty_cycle + max_duty_cycle_change;
                if (commutation_interval > 500) {
                    fast_accel = 1;
					temp_advance = eepromBuffer.eeppack.advance_level;
                } else {
                    fast_accel = 0;
                }

            } else if ((last_duty_cycle - duty_cycle) > max_duty_cycle_change) {
                duty_cycle = last_duty_cycle - max_duty_cycle_change;
                fast_accel = 0;
				temp_advance = eepromBuffer.eeppack.advance_level;
            } else {
				if(duty_cycle < 300 && commutation_interval < 300){
					temp_advance = eepromBuffer.eeppack.advance_level;
				}else{
					temp_advance =  eepromBuffer.eeppack.advance_level;
				}

                fast_accel = 0;
            }
		}
		if ((armed && running) && input > 47) {
			if (eepromBuffer.eeppack.variable_pwm) {
			}
			adjusted_duty_cycle = ((duty_cycle * pwm_arr) / 2000) + 1;

		} else {

			if (prop_brake_active) {
				adjusted_duty_cycle = PWM_MAX_ARR - ((prop_brake_duty_cycle * pwm_arr) / 2000) + 1;
			} else {
				adjusted_duty_cycle = ((duty_cycle * pwm_arr) / 2000);
			}
		}
		last_duty_cycle = duty_cycle;
		SET_AUTO_RELOAD_PWM(pwm_arr);
		SET_DUTY_CYCLE_ALL(adjusted_duty_cycle);
	}
#endif // ndef brushed_mode
#if defined(FIXED_DUTY_MODE) || defined(FIXED_SPEED_MODE)
    if (getInputPinState()) {
        signaltimeout++;
        if (signaltimeout > LOOP_FREQUENCY_HZ) {
            NVIC_SystemReset();
        }
    } else {
        signaltimeout = 0;
    }
#else
    signaltimeout++;

#endif
}


/**********************************************/
void main(void)
{
	/*
	 * Direct App entry: this image starts at the reset vector, there is no
	 * bootloader to hand over and therefore no device info probing at
	 * 0xFF1000 and no RSTFLAG handshake (see initAfterReset()).
	 */
	initAfterReset();

	/* Establish a "nothing drives the bridge" GPIO state before any
	 * peripheral configuration can touch the gate driver inputs. */
	directAppInit();

#if DIRECT_APP_BENCH_RUN
	/* Say why the last reset happened, now that directAppInit() has made the
	 * status LED an output and initAfterReset() has enabled EAXFR (needed to
	 * read RSTFLAG in the XFR space).  Kept before the tunes so the pattern is
	 * not confused with a reset that happens later. */
	directAppBenchReportResetCause();
#endif

	initCorePeripherals();
#if DIRECT_APP_BENCH_DIAG
	directAppBenchDiagInit();
#endif

	// enableCorePeripherals();

#if DIRECT_APP_B1_PROBE
	/* Bench-only comparator probe (see Inc/direct_app.h and
	 * DirectApp/README.md section 6 B1): decides on the board whether P4.4
	 * (CMP-), which shares pin 30 with P4.5, can see the virtual neutral.
	 * Never returns, never enables the driver and never starts PWM. */
	directAppSafeOutputs();
	directAppB1ProbeLoop();
#endif

	loadEEpromSettings();
#if DIRECT_APP_BENCH_DIAG
	directAppBenchDiagStage("eeprom_read");
#endif

#if DIRECT_APP_BENCH_RUN
	/* Bench run mode (firmware/Src/bench_run.c): a blank part would otherwise
	 * be disarmed by the blank-EEPROM rule below and the startup beep would
	 * never be reached.  Provision one minimal settings block, then reload.
	 * This never runs with DIRECT_APP_BENCH_RUN=0. */
	directAppBenchEnsureSettings();
	loadEEpromSettings();
#if DIRECT_APP_BENCH_DIAG
	directAppBenchDiagStage("eeprom_ready");
#endif
#endif

#if DIRECT_APP_BENCH_DIAG
	directAppBenchDiagStage("pre_gate");
#endif

    if (VERSION_MAJOR != eepromBuffer.eeppack.version.major ||
		VERSION_MINOR != eepromBuffer.eeppack.version.minor ||
		eeprom_layout_version > eepromBuffer.eeppack.eeprom_version) {
        /* Keep the defaults in RAM only.  Do not write flash automatically:
         * IAP timing/region has not been bench-validated (blocker B2), and an
         * automatic save could damage application flash. */
        eepromBuffer.eeppack.version.major = VERSION_MAJOR;
        eepromBuffer.eeppack.version.minor = VERSION_MINOR;
	strncpy(eepromBuffer.eeppack.name.firmware_name, FIRMWARE_NAME, 12);
        eepromBuffer.eeppack.input_type = 255; /* invalid => disarmed */
    }

    /* Direct App safety: a blank/malformed EEPROM or a future main-branch edit
     * must never leave the ESC armed.  Force the disarmed state after settings
     * load, independent of the version check above. */
    armed = 0;
    inputSet = 0;
    newinput = 0;
    adjusted_input = 0;
    EDT_ARMED = 0;
    EDT_ARM_ENABLE = 0;

    /* While the B3 throttle input blocker is open there is no input path, so
     * lock the motor path even if a build accidentally sets the enable ack. */
#if !DIRECT_APP_B3_INPUT_CLOSED
    directAppSafeOutputs();
    directAppSafeIdleLoop();
#endif

	/*
	 * Safety gate: while any Direct App blocker is still open (the default)
	 * this never returns.  The bridge stays disabled and the 20 kHz loop stays
	 * off, so "armed" can never be set and no commutation can start.  See
	 * firmware/DirectApp/README.md.
	 */
#if DIRECT_APP_BENCH_DIAG
	/* Report the gate decision without disturbing the guard below, whose three
	 * statements must stay adjacent for the static check. */
	if (!directAppMotorEnablePermitted()) {
		directAppBenchDiagStage("gate_closed");
	}
#endif
	if (!directAppMotorEnablePermitted()) {
		directAppSafeOutputs();
		directAppSafeIdleLoop();
	}
#if DIRECT_APP_BENCH_DIAG
	directAppBenchDiagStage("gate_open");
#endif

	/* Only an explicitly armed build reaches here. */
#if defined(AI8051U_DIRECT_APP) && DIRECT_APP_B1_COMPARATOR_CLOSED
	/* B1 comparator path (see Inc/direct_app.h): comparator on, zero crosses
	 * on the comparator's own interrupt (vector 21), P4.1 stays the status
	 * LED.  This only runs when the whole gate above has let the motor path
	 * through; with B1 open this code is not compiled. */
	directAppEnableComparatorZeroCross();
#endif
	ET0 = 1;
	IE2 |= 0x40;

	if (eepromBuffer.eeppack.dir_reversed == 1) {
		forward = 0;
	} else {
		forward = 1;
	}

	pwm_arr = PWM_MAX_ARR;

	if (!eepromBuffer.eeppack.comp_pwm) {
		eepromBuffer.eeppack.use_sine_start = 0; // sine start requires complementary pwm.
	}

	if (eepromBuffer.eeppack.rc_car_reverse) { // overrides a whole lot of things!
		throttle_max_at_low_rpm = 1000;
		eepromBuffer.eeppack.bi_direction = 1;
		eepromBuffer.eeppack.use_sine_start = 0;
		low_rpm_throttle_limit= 1;
		eepromBuffer.eeppack.variable_pwm = 0;
		// eepromBuffer.eeppack.stall_protection = 1;
		eepromBuffer.eeppack.comp_pwm = 0;
		eepromBuffer.eeppack.stuck_rotor_protection = 0;
        minimum_duty_cycle = minimum_duty_cycle + 50;
        stall_protect_minimum_duty = stall_protect_minimum_duty + 50;
        min_startup_duty = min_startup_duty + 50;
	}

#ifdef MCU_F031
    GPIOF->BSRR = LL_GPIO_PIN_6; // uncomment to take bridge out of standby mode
                                 // and set oc level
    GPIOF->BRR = LL_GPIO_PIN_7; // out of standby mode
    GPIOA->BRR = LL_GPIO_PIN_11;
#endif
#ifdef MCU_G031
    GPIOA->BRR = LL_GPIO_PIN_11;
    GPIOA->BSRR = LL_GPIO_PIN_12;    // Pa12 attached to enable on dev board
#endif
#ifdef STC
    /* Bring the DRV8320H out of shutdown (P3.5).  This call is rate limited by
     * the Direct App safety gate: it does nothing, and re-asserts the safe
     * state instead, while any blocker is open or nFAULT is asserted. */
    directAppEnableDriver();
#if DIRECT_APP_BENCH_DIAG
	directAppBenchDiagStage("driver_wake");
#endif
#if DIRECT_APP_BENCH_RUN
    /* The driver is awake, so the gate pins can now reach the MOSFETs.  Hand
     * them back to PWMA: the Direct App default leaves ENO=0, MOE=0 and the
     * counter stopped, and without this the startup tune below is silent and
     * the motor path would never switch. */
    directAppBenchReleasePwm();
#endif
#endif
#ifdef USE_LED_STRIP
    send_LED_RGB(125, 0, 0);
#endif

#ifdef USE_CRSF_INPUT
    inputSet = 1;
    playStartupTune();
    MX_IWDG_Init();
    LL_IWDG_ReloadCounter(IWDG);
#else
#if defined(FIXED_DUTY_MODE) || defined(FIXED_SPEED_MODE)
    MX_IWDG_Init();
    RELOAD_WATCHDOG_COUNTER();
    inputSet = 1;
    armed = 1;
    adjusted_input = 48;
    newinput = 48;
		comStep(2);
#ifdef FIXED_SPEED_MODE
    use_speed_control_loop = 1;
    eepromBuffer.use_sine_start = 0;
    target_e_com_time = 60000000 / FIXED_SPEED_MODE_RPM / (eepromBuffer.motor_poles / 2);
    input = 48;
#endif

#else
#ifdef BRUSHED_MODE
    // bi_direction = 1;
    commutation_interval = 5000;
    eepromBuffer.use_sine_start = 0;
    maskPhaseInterrupts();
    playBrushedStartupTune();
#else
#ifdef MCU_AT415
    play_tone_flag = 5;
#else
    playStartupTune();
#if DIRECT_APP_BENCH_DIAG
	directAppBenchDiagStage("tune_done");
#endif
#endif
#endif
	zero_input_count = 0;
	IWDG_Init();
	RELOAD_WATCHDOG_COUNTER();
#ifdef GIMBAL_MODE
    eepromBuffer.bi_direction = 1;
    eepromBuffer.use_sine_start = 1;
#endif

#ifdef USE_ADC_INPUT
    armed_count_threshold = 5000;
    inputSet = 1;
#else
	receiveDmaBuffer();
	if (drive_by_rpm) {
		use_speed_control_loop = 1;
	}
#endif

#endif // end fixed duty mode ifdef
#endif // end crsf input

#ifdef MCU_F051
    MCU_Id = DBGMCU->IDCODE &= 0xFFF;
    REV_Id = DBGMCU->IDCODE >> 16;

    if (REV_Id >= 4096) {
        temperature_offset = 0;
    } else {
        temperature_offset = 230;
    }

#endif
#ifdef NEUTRONRC_G071
    setInputPullDown();
#else
	setInputPullUp();
#endif

#ifdef USE_STARTUP_BOOST
	min_startup_duty = min_startup_duty + 200 + ((eepromBuffer.eeppack.pwm_frequency * 100)/24);
	minimum_duty_cycle = minimum_duty_cycle + 50 + ((eepromBuffer.eeppack.pwm_frequency * 50 )/24);
	startup_max_duty_cycle = startup_max_duty_cycle + 400;
#endif

#if DIRECT_APP_BENCH_RUN
	/* Arm only now: the startup tune has finished, so the tune helper is no
	 * longer writing the PWM prescaler and compare registers that the motor
	 * needs.  Arming earlier would let the 20 kHz loop start the motor while
	 * playStartupTune() was still reconfiguring PWMA. */
	directAppBenchInit();
#if DIRECT_APP_BENCH_DIAG
	directAppBenchDiagStage("bench_init_done");
#endif
#endif

	while (1)
	{
#if DIRECT_APP_BENCH_DIAG
		directAppBenchDiagRxPoll();
		directAppBenchDiagPoll();
#endif
		e_com_time = (commutation_intervals[0] + commutation_intervals[1] +
					  commutation_intervals[2] + commutation_intervals[3] +
					  commutation_intervals[4] + commutation_intervals[5] + 4) >> 1;
#if defined(FIXED_DUTY_MODE) || defined(FIXED_SPEED_MODE)
        setInput();
#endif

#ifdef NEED_INPUT_READY
        if (input_ready) {
            processDshot();
            input_ready = 0;
        }
#endif
		/* Consecutive-consistent-sample threshold for the polled zero cross
		 * (getBemfState() runs once per 20 kHz pass, so 2 means 100 us of
		 * agreement).  The old code doubled it whenever zero_crosses < 5,
		 * which is exactly the start-up and the post-desync recovery window:
		 * it made the first crossings 100 us later than the ones that follow.
		 * Keep the doubling only while the estimator has never seen a crossing
		 * at all, and drop it as soon as one is found. */
		if (zero_crosses == 0) {
			min_bemf_counts_up = TARGET_MIN_BEMF_COUNTS * 2;
			min_bemf_counts_down = TARGET_MIN_BEMF_COUNTS * 2;
		} else {
			min_bemf_counts_up = TARGET_MIN_BEMF_COUNTS;
			min_bemf_counts_down = TARGET_MIN_BEMF_COUNTS;
		}

		RELOAD_WATCHDOG_COUNTER();

		if (eepromBuffer.eeppack.variable_pwm) {
			pwm_arr = map(commutation_interval,96,200,PWM_MAX_ARR / 2,PWM_MAX_ARR);
		}
        if (eepromBuffer.eeppack.variable_pwm == 2) {      // uses automatic range
			if(average_interval < 250 && average_interval > 100){
				pwm_arr = average_interval * (CPU_FREQUENCY_MHZ/9);
			}
			if(average_interval < 100 && average_interval > 0){
				pwm_arr = 100 * (CPU_FREQUENCY_MHZ/9);
			}
			if((average_interval >= 250) || (average_interval == 0)){
				pwm_arr = 250 * (CPU_FREQUENCY_MHZ/9);
			}
        }
		if (signaltimeout > (LOOP_FREQUENCY_HZ >> 1)) { // half second timeout when armed;
			static uint8_t i;
			if (armed) {
#if DIRECT_APP_BENCH_RUN
				/* The bench pins the throttle internally and must never reset
				 * itself: a reset replays the tunes, hides why it stopped, and
				 * looks like a boot loop on the bench.  directAppBenchTick()
				 * holds signaltimeout at 0 while it is publishing, so reaching
				 * here means the bench has deliberately stopped (nFAULT or a
				 * guard).  Release the bridge and stay put instead. */
				allOff();
				armed = 0;
				input = 0;
				inputSet = 0;
				signaltimeout = 0;
				SET_DUTY_CYCLE_ALL(0);
#else
				allOff();
				armed = 0;
				input = 0;
				inputSet = 0;
				zero_input_count = 0;
				SET_DUTY_CYCLE_ALL(0);
				resetInputCaptureTimer();
				for (i = 0; i < 64; i++) {
					dma_buffer[i] = 0;
				}
				NVIC_SystemReset();
#endif
			}
			if (signaltimeout > LOOP_FREQUENCY_HZ << 1) { // 2 second when not armed
#if DIRECT_APP_BENCH_RUN
				/* Same reason as the armed branch above: the bench does not
				 * reset itself.  It has no receiver, so signaltimeout would
				 * otherwise always reach this branch. */
				allOff();
				armed = 0;
				input = 0;
				inputSet = 0;
				signaltimeout = 0;
				SET_DUTY_CYCLE_ALL(0);
#else
				allOff();
				armed = 0;
				input = 0;
				inputSet = 0;
				zero_input_count = 0;
				SET_DUTY_CYCLE_ALL(0);
				resetInputCaptureTimer();
				for (i = 0; i < 64; i++) {
					dma_buffer[i] = 0;
				}
				NVIC_SystemReset();
#endif
			}
		}
#ifdef USE_CUSTOM_LED
        if ((input >= 47) && (input < 1947)) {
            if (ledcounter > (2000 >> forward)) {
                GPIOB->BSRR = LL_GPIO_PIN_3;
            } else {
                GPIOB->BRR = LL_GPIO_PIN_3;
            }
            if (ledcounter > (4000 >> forward)) {
                ledcounter = 0;
            }
        }
        if (input > 1947) {
            GPIOB->BSRR = LL_GPIO_PIN_3;
        }
        if (input < 47) {
            GPIOB->BRR = LL_GPIO_PIN_3;
        }
#endif

		if (tenkhzcounter > LOOP_FREQUENCY_HZ) { // 1s sample interval 10000
			consumed_current = (float) actual_current / 360.0 + consumed_current;
			tenkhzcounter = 0;
		}

#ifndef BRUSHED_MODE

		if ((zero_crosses > 1000) || (adjusted_input == 0)) {
			bemf_timeout_happened = 0;
		}
		if (zero_crosses > 100 && adjusted_input < 200) {
			bemf_timeout_happened = 0;
		}
		if (eepromBuffer.eeppack.use_sine_start && adjusted_input < 160) {
			bemf_timeout_happened = 0;
		}

        if (crawler_mode) {
            if (adjusted_input < 400) {
                bemf_timeout_happened = 0;
            }
        } else {
            if (adjusted_input < 150) { // startup duty cycle should be low enough to not burn motor
                bemf_timeout = 100;
            } else {
                bemf_timeout = 10;
            }
        }
#endif
        average_interval = e_com_time / 3;
        if (desync_check && zero_crosses > 10) {
            if ((getAbsDif(last_average_interval, average_interval) > average_interval >> 1) && (average_interval < 2000)) { // throttle resitricted before zc 20.
                zero_crosses = 0;
                desync_happened++;
                /* A desync does not have to stop the motor.  The old condition
                 * also fired whenever commutation_interval > 1000 us, i.e. the
                 * moment the rotor was slowed down by hand, and it set
                 * running = 0.  That threw away the rotor speed estimate and
                 * forced a fresh open-loop start from min_startup_duty/2,
                 * which is the long rattle the bench showed.
                 *
                 * Keep running = 1 and let the chain below re-synchronise:
                 * old_routine = 1 now has a working polled zero cross again
                 * (see the CUSTOM_RAMP note further down) and the commutation
                 * timer keeps stepping, so the loop can pull back in without
                 * stopping the motor.
                 *
                 * A genuinely stuck rotor is still caught: it shows up as a
                 * commutation interval far beyond what the electrical speed
                 * can explain, and as a repeated failure to find any zero
                 * cross.  The commutation timer's own 45 ms timeout and the
                 * BEMF timeout counter remain as the backstop for that. */
                if (!eepromBuffer.eeppack.bi_direction && (input > 47) &&
                    commutation_interval > 1000 && average_interval > 1000) {
                    /* Both the instantaneous and the smoothed interval are
                     * long: the rotor is nowhere near the commanded speed, so
                     * this is not a hand-braked but a non-following rotor. */
                    running = 0;
                }
                old_routine = 1;
                if (zero_crosses > 100) {
                    average_interval = 5000;
                }
                last_duty_cycle = min_startup_duty / 2;
            }
            desync_check = 0;
            //	}
            last_average_interval = average_interval;
        }

#if !defined(MCU_G031) && !defined(NEED_INPUT_READY)
        // if (dshot_telemetry && (commutation_interval > DSHOT_PRIORITY_THRESHOLD)) {
        //      NVIC_SetPriority(IC_DMA_IRQ_NAME, 0);
        //      NVIC_SetPriority(COM_TIMER_IRQ, 1);
        //      NVIC_SetPriority(COMPARATOR_IRQ, 1);
        //  } else {
        //      NVIC_SetPriority(IC_DMA_IRQ_NAME, 1);
        //      NVIC_SetPriority(COM_TIMER_IRQ, 0);
        //      NVIC_SetPriority(COMPARATOR_IRQ, 0);
        //  }
#endif

		if (send_telemetry) {
#ifdef USE_SERIAL_TELEMETRY
			makeTelemPackage(degrees_celsius, battery_voltage, actual_current,consumed_current, e_rpm);
			send_telem_DMA();
			send_telemetry = 0;
#endif
		}else if (send_esc_info_flag){

		}

		adc_counter++;
		if (DMA_ADC_STA) { // for adc and telemetry
#if defined(STMICRO)
            ADC_DMA_Callback();
            LL_ADC_REG_StartConversion(ADC1);
            converted_degrees = __LL_ADC_CALC_TEMPERATURE(3300, ADC_raw_temp, LL_ADC_RESOLUTION_12B);
#endif
#ifdef MCU_GDE23
            ADC_DMA_Callback();
            // converted_degrees = (1.43 - ADC_raw_temp * 3.3 / 4096) * 1000 / 4.3 + 25;
            converted_degrees = ((int32_t)(357.5581395348837f * (1 << 16)) - ADC_raw_temp * (int32_t)(0.18736373546511628f * (1 << 16))) >> 16;
            adc_software_trigger_enable(ADC_REGULAR_CHANNEL);
#endif
#ifdef ARTERY
            ADC_DMA_Callback();
            adc_ordinary_software_trigger_enable(ADC1, TRUE);
            converted_degrees = getConvertedDegrees(ADC_raw_temp);
#endif
#ifdef WCH
            startADCConversion( );
            converted_degrees = getConvertedDegrees(ADC_raw_temp);
#endif
#ifdef STC
			ADC_DMA_Callback();
#endif
			degrees_celsius;
			battery_voltage = (uint32_t)((7 * battery_voltage) + (((float)ADC_raw_volts * 5000 / 4095 * TARGET_VOLTAGE_DIVIDER) / 100)) >> 3;
			actual_current = (((float)ADC_raw_current * 5000 / 41) - (CURRENT_OFFSET * 100)) / (MILLIVOLT_PER_AMP);
			if (actual_current < 0) {
				actual_current = 0;
			}
			if (LOW_VOLTAGE_CUTOFF) {
				if (battery_voltage < (cell_count * low_cell_volt_cutoff)) {
					low_voltage_count++;
					if (low_voltage_count > (20000 - (stepper_sine * 900))) {
						input = 0;
						allOff();
						maskPhaseInterrupts();
						running = 0;
						zero_input_count = 0;
						armed = 0;
					}
				} else {
					low_voltage_count = 0;
				}
			}
            adc_counter = 0;
			DMA_ADC_STA = 0x00;
			Activate_ADC_DMA();
#ifdef USE_ADC_INPUT
            if (ADC_raw_input < 10) {
                zero_input_count++;
            } else {
                zero_input_count = 0;
            }
#endif
		}
#ifdef USE_ADC_INPUT
        signaltimeout = 0;
        ADC_smoothed_input = (((10 * ADC_smoothed_input) + ADC_raw_input) / 11);
        newinput = ADC_smoothed_input / 2;
        if (newinput > 2000) {
            newinput = 2000;
        }
#endif
		stuckcounter = 0;
		if(stepper_sine == 0) {
			e_rpm = running * (600000 / e_com_time); // in tens of rpm
			k_erpm = e_rpm / 10; // ecom time is time for one electrical revolution in microseconds

			if (low_rpm_throttle_limit) { // some hardware doesn't need this, its on
										  // by default to keep hardware / motors
										  // protected but can slow down the response
										  // in the very low end a little.
				duty_cycle_maximum = map(k_erpm, low_rpm_level, high_rpm_level,
						throttle_max_at_low_rpm, throttle_max_at_high_rpm); // for more performance lower the
																			// high_rpm_level, set to a
																			// consvervative number in source.
			} else {
				duty_cycle_maximum = 2000;
			}

			if (degrees_celsius > eepromBuffer.eeppack.limits.temperature) {
	duty_cycle_maximum = map(degrees_celsius, eepromBuffer.eeppack.limits.temperature - 10, eepromBuffer.eeppack.limits.temperature + 10,
	throttle_max_at_high_rpm / 2, 1);
			}

			/* Comparator-interrupt filtering.
			 *
			 * interruptRoutine() requires filter_level consecutive samples of
			 * the same level before it accepts a zero cross, so a larger value
			 * rejects more PWM noise but also delays (or drops) the real
			 * crossing.  The old code used 12 for every slow commutation, which
			 * at low speed means 12 consecutive samples spread over several
			 * PWM periods: the BEMF is smallest exactly there, so a genuine
			 * crossing was often filtered away and the loop fell back to the
			 * 45 ms counter timeout.
			 *
			 * Bench observation this addresses: the motor only rattled at low
			 * speed, and hand-braking a smooth run put it back into the rattle.
			 *
			 * Keep the scale non-zero, but cap the slow end at 6 instead of 12
			 * and shorten it further while the loop is still recovering
			 * (zero_crosses < 100) where the estimator is least trustworthy. */
			if (commutation_interval > 500) {
				/* slowest electrical speed: minimum confidence per sample */
				filter_level = (zero_crosses < 100) ? 3 : 6;
			} else {
				filter_level = map(average_interval, 100, 500, 3, 12);
			}

			/* A commutation interval below 50 us is not a real electrical
			 * speed -- 50 us per step is 6 steps = 300 us per electrical
			 * revolution = 48 krpm electrical, far beyond this motor.  What it
			 * actually means is that the comparator was re-triggered almost
			 * immediately, i.e. the loop is running away on PWM noise.
			 *
			 * This branch used to set filter_level = 2, the weakest value in
			 * the whole function, exactly where the noise is strongest.  That
			 * is a positive feedback loop: a false edge shortens the interval,
			 * the shortened interval weakens the filter, the weaker filter
			 * admits the next false edge.  Measured on the bench (2026-11-04,
			 * /tmp/f2.csv): during the first ~3 s commutation_interval hits
			 * values like 2, 36, 39, 45, 52, 63 us with filter_level = 2, then
			 * the loop finds its feet and settles at 236 us -- so the existing
			 * mechanics do recover, but only after the rotor has been buzzed
			 * for seconds.  That is the "high-pitched squeal, occasionally
			 * spins" report.
			 *
			 * Inverting it breaks the feedback: the implausible interval now
			 * demands the strongest filter, which removes the noise that
			 * produced it.  The cost is that a genuine very-high-speed run
			 * above ~48 krpm electrical would be over-filtered, which this
			 * bench cannot reach and the 10 % throttle limit forbids anyway. */
			if (commutation_interval < 50) {
				filter_level = 10;
			}

            if (eepromBuffer.eeppack.auto_advance) {
	auto_advance_level = map(duty_cycle, 100, 2000, 13, 23);
            }
            /**************** old routine*********************/
            /* Polled zero cross.  This must NOT be conditional on CUSTOM_RAMP:
             * in this port CUSTOM_RAMP is never defined, so the whole block used
             * to compile out.  old_routine is the state startMotor() leaves
             * behind and the state a desync falls back to, and while it is set
             * there is no other zero cross source at all:
             *   - the comparator interrupt is only armed by zcfoundroutine()
             *     (this block) or by PeriodElapsedCallback(), and the latter
             *     only runs with old_routine cleared;
             *   - so with this block gone the motor ran on the commutation
             *     timer alone and waited for the 45 ms counter timeout below.
             * That is what produced the long, high-vibration open loop at
             * start-up and every time the motor was slowed down by hand.
             * CUSTOM_RAMP may change the ramp rate, never whether a zero cross
             * can be detected at all. */
            if (old_routine && running) {
                maskPhaseInterrupts();
                getBemfState();
                if (!zcfound) {
                    if (rising) {
                        if (bemfcounter > min_bemf_counts_up) {
                            zcfound = 1;
                            zcfoundroutine();
                        }
                    } else {
                        if (bemfcounter > min_bemf_counts_down) {
                            zcfound = 1;
                            zcfoundroutine();
                        }
                    }
                }
            }
			if (INTERVAL_TIMER_COUNT() > 45000 && running == 1) {
				bemf_timeout_happened++;

				maskPhaseInterrupts();
				old_routine = 1;
				if (input < 48) {
					running = 0;
					commutation_interval = 5000;
				}
				zero_crosses = 0;
				zcfoundroutine();
			}
		} else { // stepper sine

#ifdef GIMBAL_MODE
            step_delay = 300;
            maskPhaseInterrupts();
            allpwm();
            if (newinput > 1000) {
                desired_angle = map(newinput, 1000, 2000, 180, 360);
            } else {
                desired_angle = map(newinput, 0, 1000, 0, 180);
            }
            if (current_angle > desired_angle) {
                forward = 1;
                advanceincrement();
                delayMicros(step_delay);
                current_angle--;
            }
            if (current_angle < desired_angle) {
                forward = 0;
                advanceincrement();
                delayMicros(step_delay);
                current_angle++;
            }
#else
			if (input > 48 && armed) {
				if (input > 48 && input < 137) { // sine wave stepper
					if (do_once_sinemode) {
						// disable commutation interrupt in case set
						DISABLE_COM_TIMER_INT();
						maskPhaseInterrupts();
						SET_DUTY_CYCLE_ALL(0);
						allpwm();
						do_once_sinemode = 0;
					}
					advanceincrement();
					step_delay = map(input, 48, 120, 7000 / eepromBuffer.eeppack.motor_poles, 810 / eepromBuffer.eeppack.motor_poles);
					delayMicros(step_delay);
					e_rpm = 600 / step_delay; // in hundreds so 33 e_rpm is 3300 actual erpm
				} else {
					do_once_sinemode = 1;
					advanceincrement();
					if (input > 200) {
						phase_A_position = 0;
						step_delay = 80;
					}
					delayMicros(step_delay);
					if (phase_A_position == 0) {
						stepper_sine = 0;
						running = 1;
						old_routine = 1;
						commutation_interval = 9000;
						average_interval = 9000;
						last_average_interval = average_interval;
						SET_INTERVAL_TIMER_COUNT(9000);
						zero_crosses = 20;
						prop_brake_active = 0;
						step = changeover_step;
						// comStep(step);// rising bemf on a same as position 0.
						if (eepromBuffer.eeppack.stall_protection) {
							last_duty_cycle = stall_protect_minimum_duty;
						}
						commutate();
						generatePwmTimerEvent();
					}
				}
			} else {
				do_once_sinemode = 1;
				if (eepromBuffer.eeppack.brake_on_stop) {
#ifndef PWM_ENABLE_BRIDGE
					duty_cycle = (PWM_MAX_ARR - 19) + eepromBuffer.eeppack.drag_brake_strength * 2;
					adjusted_duty_cycle = PWM_MAX_ARR - ((duty_cycle * pwm_arr) / PWM_MAX_ARR) + 1;
					proportionalBrake();
					SET_DUTY_CYCLE_ALL(adjusted_duty_cycle);
					prop_brake_active = 1;
#else
                    // todo add braking for PWM /enable style bridges.
#endif
				} else {
					SET_DUTY_CYCLE_ALL(0);
					allOff();
				}
				e_rpm = 0;
			}
#endif // gimbal mode
		}
#ifdef BRUSHED_MODE
        runBrushedLoop();
#endif
#if DRONECAN_SUPPORT
	DroneCAN_update();
#endif
	}
}
