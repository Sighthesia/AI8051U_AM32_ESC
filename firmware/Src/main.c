
/* AM32- multi-purpose brushless controller firmware for the stm32f051 */

//===========================================================================
//=============================== Changelog =================================
//===========================================================================
/*
 * 1.54 Changelog;
 * --Added firmware name to targets and firmware version to main
 * --added two more dshot to beacons 1-3 currently working
 * --added KV option to firmware, low rpm power protection is based on KV
 * --start power now controls minimum idle power as well as startup strength.
 * --change default timing to 22.5
 * --Lowered default minimum idle setting to 1.5 percent duty cycle, slider
range from 1-2.
 * --Added dshot commands to save settings and reset ESC.
 *
 *1.56 Changelog.
 * -- added check to stall protection to wait until after 40 zero crosses to fix
high startup throttle hiccup.
 * -- added TIMER 1 update interrupt and PWM changes are done once per pwm
period
 * -- reduce commutation interval averaging length
 * -- reduce false positive filter level to 2 and eliminate threshold where
filter is stopped.
 * -- disable interrupt before sounds
 * -- disable TIM1 interrupt during stepper sinusoidal mode
 * -- add 28us delay for dshot300
 * -- report 0 rpm until the first 10 successful steps.
 * -- move serial ADC telemetry calculations and desync check to 10Khz
interrupt.
 *
 * 1.57
 * -- remove spurious commutations and rpm data at startup by polling for longer
interval on startup
 *
 * 1.58
 * -- move signal timeout to 10khz routine and set armed timeout to one quarter
second 2500 / 10000
 * 1.59
 * -- moved comp order definitions to target.h
 * -- fixed update version number if older than new version
 * -- cleanup, moved all input and output to IO.c
 * -- moved comparator functions to comparator.c
 * -- removed ALOT of useless variables
 * -- added siskin target
 * -- moved pwm changes to 10khz routine
 * -- moved basic functions to functions.c
 * -- moved peripherals setup to periherals.c
 * -- added crawler mode settings
 *
 * 1.60
 * -- added sine mode hysteresis
 * -- increased power in stall protection and lowered start rpm for crawlers
 * -- removed onehot125 from crawler mode
 * -- reduced maximum startup power from 400 to 350
 * -- change minimum duty cycle to DEAD_TIME
 * -- version and name moved to permanent spot in FLASH memory, thanks mikeller
 *
 * 1.61
 * -- moved duty cycle calculation to 10khz and added max change option.
 * -- decreased maximum interval change to 25%
 * -- reduce wait time on fast acceleration (fast_accel)
 * -- added check in interrupt for early zero cross
 *
 * 1.62
 * --moved control to 10khz loop
 * --changed condition for low rpm filter for duty cycle from || to &&
 * --introduced max deceleration and set it to 20ms to go from 100 to 0
 * --added configurable servo throttle ranges
 *
 *
 *1.63
 *-- increase time for zero cross error detection below 250us commutation
interval
 *-- increase max change a low rpm x10
 *-- set low limit of throttle ramp to a lower point and increase upper range
 *-- change desync event from full restart to just lower throttle.

 *1.64
 * --added startup check for continuous high signal, reboot to enter bootloader.
 *-- added brake on stop from eeprom
 *-- added stall protection from eeprom
 *-- added motor pole divider for sinusoidal and low rpm power protection
 *-- fixed dshot commands, added confirmation beeps and removed blocking
behavior
 *--
 *1.65
 *-- Added 32 millisecond telemetry output
 *-- added low voltage cutoff , divider value and cutoff voltage needs to be
added to eeprom
 *-- added beep to indicate cell count if low voltage active
 *-- added current reading on pa3 , conversion factor needs to be added to
eeprom
 *-- fixed servo input capture to only read positive pulse to handle higher
refresh rates.
 *-- disabled oneshot 125.
 *-- extended servo range to match full output range of receivers
 *-- added RC CAR style reverse, proportional brake on first reverse , double
tap to change direction
 *-- added brushed motor control mode
 *-- added settings to EEPROM version 1
 *-- add gimbal control option.
 *--
 *1.66
 *-- move idwg init to after input tune
 *-- remove reset after save command -- dshot
 *-- added wraith32 target
 *-- added average pulse check for signal detection
 *--
 *1.67
 *-- Rework file structure for multiple MCU support
 *-- Add g071 mcu
 *--
 *1.68
 *--increased allowed average pulse length to avoid double startup
 *1.69
 *--removed line re-enabling comparator after disabling.
 *1.70 fix dshot for Kiss FC
 *1.71 fix dshot for Ardupilot / Px4 FC
 *1.72 Fix telemetry output and add 1 second arming.
 *1.73 Fix false arming if no signal. Remove low rpm throttle protection below
300kv *1.74 Add Sine Mode range and drake brake strength adjustment *1.75
Disable brake on stop for PWM_ENABLE_BRIDGE Removed automatic brake on stop on
neutral for RC car proportional brake. Adjust sine speed and stall protection
speed to more closely match makefile fixes from Cruwaller Removed gd32 build,
until firmware is functional *1.76 Adjust g071 PWM frequency, and startup power
to be same frequency as f051. Reduce number of polling back emf checks for g071
 *1.77 increase PWM frequency range to 8-48khz
 *1.78 Fix bluejay tunes frequency and speed.
           Fix g071 Dead time
           Increment eeprom version
 *1.79 Add stick throttle calibration routine
           Add variable for telemetry interval
 *1.80 -Enable Comparator blanking for g071 on timer 1 channel 4
           -add hardware group F for Iflight Blitz
           -adjust parameters for pwm frequency
           -add sine mode power variable and eeprom setting
           -fix telemetry rpm during sine mode
           -fix sounds for extended pwm range
           -Add adjustable braking strength when driving
 *1.81 -Add current limiting PID loop
           -fix current sense scale
           -Increase brake power on maximum reverse ( car mode only)
           -Add HK and Blpwr targets
           -Change low kv motor throttle limit
           -add reverse speed threshold changeover based on motor kv
           -doubled filter length for motors under 900kv
*1.82  -Add speed control pid loop.
*1.83  -Add stall protection pid loop.
           -Improve sine mode transition.
           -decrease speed step re-entering sine mode
           -added fixed duty cycle and speed mode build option
           -added rpm_controlled by input signal ( to be added to config tool )
*1.84  -Change PID value to int for faster calculations
           -Enable two channel brushed motor control for dual motors
           -Add current limit max duty cycle
*1.85  -fix current limit not allowing full rpm on g071 or low pwm frequency
                -remove unused brake on stop conditional
*1.86  - create do-once in sine mode instead of setting pwm mode each time.
*1.87  - fix fixed mode max rpm limits
*1.88  - Fix stutter on sine mode re-entry due to position reset
*1.89  - Fix drive by rpm mode scaling.
           - Fix dshot px4 timings
*1.90  - Disable comp interrupts for brushed mode
           - Re-enter polling mode after prop strike or desync
           - add G071 "N" variant
           - add preliminary Extended Dshot
*1.91  - Reset average interval time on desync only after 100 zero crosses
*1.92  - Move g071 comparator blanking to TIM1 OC5
           - Increase ADC read frequency and current sense filtering
           - Add addressable LED strip for G071 targets
*1.93  - Optimization for build process
       - Add firmware file name to each target hex file
       -fix extended telemetry not activating dshot600
       -fix low voltage cuttoff timeout
*1.94  - Add selectable input types
*1.95  - reduce timeout to 0.5 seconds when armed
*1.96  - Improved erpm accuracy dshot and serial telemetry, thanks Dj-Uran
             - Fix PID loop integral.
                 - add overcurrent low voltage cuttoff to brushed mode.
*1.97    - enable input pullup
*1.98    - Dshot erpm rounding compensation.
*1.99    - Add max duty cycle change to individual targets ( will later become
an settings option)
                 - Fix dshot telemetry delay f4 and e230 mcu
*2.00    - Cleanup of target structure
*2.01    - Increase 10khztimer to 20khz, increase max duty cycle change.
*2.02	 - Increase startup power for inverted output targets.
*2.03    - Move chime from dshot direction change commands to save command.
*2.04    - Fix current protection, max duty cycle not increasing
                 - Fix double startup chime
                 - Change current averaging method for more precision
                 - Fix startup ramp speed adjustment
*2.05		 - Fix ramp tied to input frequency
*2.06    - fix input pullups
         - Remove half xfer insterrupt from servo routine
                                 - update running brake and brake on stop
*2.07    - Dead time change f4a
*2.08		 - Move zero crosss timing
*2.09    - filter out short zero crosses
*2.10    - Polling only below commutation intverval of 1500-2000us
				 - fix tune frequency again
*2.11    - RC-Car mode fix
*2.12    - Reduce Advance on hard braking
*2.13    - Remove Input capture filter for dshot2400
         - Change dshot 300 speed detection threshold 
*2.14    - Reduce G071 zero cross checks
         - Assign all mcu's duty cycle resolution 2000 steps
*2.15    - Enforce 1/2 commutation interval as minimum for g071
         - Revert timing change on braking
				 - Add per target over-ride option to max duty cycle change.
				 - todo fix signal detection
*2.16    - add L431 
				 - add variable auto timing
				 - add droneCAN
*/
#include "am32_221_compat.h"
/* phaseouts.h 提供 comStep(char) 与 comStepTable 的原型；commutate.h 提供
 * step / rising / old_routine 等。缺这两个头文件时 C90 会做隐式声明
 * （假定返回 int、参数未知），实测后果是 comStep 收到的参数恒为 0，
 * 相函数一次都没执行、CCER 始终是 0、电机不转。 */
#include "phaseouts.h"
#include "commutate.h"
#include "direct_app.h"
#include "direct_app_hooks.h"
#include "bench_run.h"
#include "adc.h"
#include "functions.h"
#include "kiss_telemetry.h"
#include "escbus_app.h"
#include "sounds.h"
#include <string.h>

#ifndef NXP
#ifdef USE_LED_STRIP
#include "WS2812.h"
#endif
#endif

#ifdef USE_CRSF_INPUT
#include "crsf.h"
#endif

#if DRONECAN_SUPPORT
#include "DroneCAN/DroneCAN.h"
#endif

#include "version.h"

void zcfoundroutine(void);

// firmware build options !! fixed speed and duty cycle modes are not to be used
// with sinusoidal startup !!

//#define FIXED_DUTY_MODE  // bypasses signal input and arming, uses a set duty
// cycle. For pumps, slot cars etc 
//#define FIXED_DUTY_MODE_POWER 100     //
// 0-100 percent not used in fixed speed mode

// #define FIXED_SPEED_MODE  // bypasses input signal and runs at a fixed rpm
// using the speed control loop PID 
//#define FIXED_SPEED_MODE_RPM  1000  //
// intended final rpm , ensure pole pair numbers are entered correctly in config
// tool.

// #define BRUSHED_MODE         // overrides all brushless config settings,
// enables two channels for brushed control 
//#define GIMBAL_MODE     // also
// sinusoidal_startup needs to be on, maps input to sinusoidal angle.

//===========================================================================
//=============================  Defaults =============================
//===========================================================================

uint8_t drive_by_rpm = 0;
uint32_t MAXIMUM_RPM_SPEED_CONTROL = 10000;
uint32_t MINIMUM_RPM_SPEED_CONTROL = 1000;

// assign speed control PID values values are x10000
/* C251 是 C90：不支持设计化初始化器，改为按结构体字段顺序（见 Inc/functions.h） */
fastPID speedPid = { 0, 10, 0, 100, 0, 0, 0, 0, 10000, 50000 };

fastPID currentPid = { 0, 400, 0, 1000, 0, 0, 0, 0, 20000, 100000 };

fastPID stallPid = { 0, 1, 0, 50, 0, 0, 0, 0, 10000, 50000 };

/* [compat] provided by the local firmware: EEprom_t eepromBuffer; */
volatile uint32_t polling_mode_changeover;
volatile uint8_t ramp_divider;
volatile uint8_t max_ramp_startup = RAMP_SPEED_STARTUP;
volatile uint8_t max_ramp_low_rpm = RAMP_SPEED_LOW_RPM;
volatile uint8_t max_ramp_high_rpm = RAMP_SPEED_HIGH_RPM;
/* [compat] provided by the local firmware: char send_esc_info_flag; */
/* [compat] provided by the local firmware: uint32_t eeprom_address = EEPROM_START_ADD; */
/* [compat] provided by the local firmware: uint16_t prop_brake_duty_cycle = 0; */
uint16_t ledcounter = 0;
uint16_t ramp_count;
uint32_t process_time = 0;
uint32_t start_process = 0;
uint16_t one_khz_loop_counter = 0;
uint16_t target_e_com_time_high;
uint16_t target_e_com_time_low;
volatile uint8_t compute_dshot_flag = 0;
uint8_t crsf_input_channel = 1;
uint8_t crsf_output_PWM_channel = 2;
uint8_t telemetry_interval_ms = 30;
/* [compat] provided by the local firmware: uint8_t temp_advance; */
/* [compat] provided by the local firmware: uint16_t motor_kv = 2000; */
/* [compat] provided by the local firmware: uint8_t dead_time_override = DEAD_TIME; */
uint16_t stall_protect_target_interval = TARGET_STALL_PROTECTION_INTERVAL;
uint16_t enter_sine_angle = 180;
/* [compat] provided by the local firmware: char do_once_sinemode = 0; */
/* [compat] provided by the local firmware: uint8_t auto_advance_level; */
volatile uint8_t zero_throttle_brake_active;
/* [compat] provided by the local firmware: volatile uint8_t temp_comp_pwm; */
uint8_t brake_countdown;

//============================= Servo Settings ==============================
/* [compat] provided by the local firmware: uint16_t servo_low_threshold = 1100; // anything below this point considered 0 */
/* [compat] provided by the local firmware: uint16_t servo_high_threshold = 1900; // anything above this point considered 2000 (max) */
/* [compat] provided by the local firmware: uint16_t servo_neutral = 1500; */
/* [compat] provided by the local firmware: uint8_t servo_dead_band = 100; */

//========================= Battery Cuttoff Settings ========================
/* [compat] provided by the local firmware: char LOW_VOLTAGE_CUTOFF = 0; // Turn Low Voltage CUTOFF on or off */
/* [compat] provided by the local firmware: uint16_t low_cell_volt_cutoff = 330; // 3.3volts per cell */

//=========================== END EEPROM Defaults ===========================

/* [compat] AM32_FLASH_SECTION 是 Keil ARM/STM32 的段属性语法，C251 不支持。
   固件名已经由本工程的 eeprom.h / version.h 管理，这里不再重复定义。 */
/* const char filename[30] = FILE_NAME; */
/* C251 是 C90，没有 _Static_assert；改为负数组大小的传统技巧 */
typedef char firmware_name_length_check[(sizeof(FIRMWARE_NAME) <= 13) ? 1 : -1];   // max 12 character firmware name plus NULL 

// move these to targets folder or peripherals for each mcu
uint16_t ADC_CCR = 30;
uint16_t current_angle = 90;
uint16_t desired_angle = 90;
/* [compat] provided by the local firmware: char return_to_center = 0; */
/* [compat] target_e_com_time 由 Inc/main.h 声明为 uint32_t，定义在 main.c 里保持一致 */
uint32_t target_e_com_time = 0;
int16_t Speed_pid_output;
/* [compat] use_speed_control_loop 的类型以本工程头文件为准 */
/* [compat] provided by the local firmware: int32_t input_override = 0; */
int16_t use_current_limit_adjust = 2000;
/* [compat] provided by the local firmware: char use_current_limit = 0; */
/* [compat] stall_protection_adjust 在 Inc/main.h 里是 float */
uint32_t MCU_Id = 0;
uint32_t REV_Id = 0;

uint16_t armed_timeout_count;
/* [compat] provided by the local firmware: uint16_t reverse_speed_threshold = 1500; */
#if DRONECAN_SUPPORT
/* [compat] provided by the local firmware: uint32_t desync_happened = 0; */
#else
/* [compat] provided by the local firmware: uint8_t desync_happened = 0; */
#endif
/* [compat] provided by the local firmware: char maximum_throttle_change_ramp = 1; */

/* [compat] crawler_mode 在 Inc/main.h 里是 bool */
uint16_t velocity_count = 0;
uint16_t velocity_count_threshold = 75;

/* [compat] provided by the local firmware: char low_rpm_throttle_limit = 1; */

uint16_t low_voltage_count = 0;
uint16_t telem_ms_count;

uint16_t VOLTAGE_DIVIDER = TARGET_VOLTAGE_DIVIDER; // 100k upper and 10k lower resistor in divider
uint16_t
    battery_voltage; // scale in volts * 10.  1260 is a battery voltage of 12.60
/* [compat] cell_count 的类型以本工程头文件为准 */
/* [compat] provided by the local firmware: char brushed_direction_set = 0; */

uint16_t tenkhzcounter = 0;
/* [compat] 定义放这里，类型与头文件一致 */
float consumed_current = 0;
int32_t smoothed_raw_current = 0;
int16_t actual_current = 0;

char lowkv = 0;

/* [compat] provided by the local firmware: uint16_t min_startup_duty = 120; */
uint16_t sin_mode_min_s_d = 120;
/* [compat] provided by the local firmware: char bemf_timeout = 10; */

/* [compat] provided by the local firmware: char startup_boost = 50; */
char reversing_dead_band = 1;

uint16_t low_pin_count = 0;

/* [compat] provided by the local firmware: uint8_t max_duty_cycle_change = 2; */
/* [compat] provided by the local firmware: char fast_accel = 1; */
char fast_deccel = 0;
/* [compat] provided by the local firmware: uint16_t last_duty_cycle = 0; */
/* [compat] provided by the local firmware: uint16_t duty_cycle_setpoint = 0; */
/* [compat] provided by the local firmware: char play_tone_flag = 0; */

typedef enum { GPIO_PIN_RESET = 0U,
    GPIO_PIN_SET } GPIO_PinState;

/* [compat] provided by the local firmware: uint16_t startup_max_duty_cycle = 200; */
/* [compat] provided by the local firmware: uint16_t minimum_duty_cycle = DEAD_TIME; */
/* [compat] provided by the local firmware: uint16_t stall_protect_minimum_duty = DEAD_TIME; */
/* [compat] provided by the local firmware: char desync_check = 0; */
char low_kv_filter_level = 20;

/* [compat] tim1_arr -> pwm_arr，由本工程 eeprom.c 提供 */
/* [compat] TIMER1_MAX_ARR -> PWM_MAX_ARR，由本工程 eeprom.c 提供 */
/* [compat] provided by the local firmware: uint16_t duty_cycle_maximum = 2000; // restricted by temperature or low rpm throttle protect */
/* [compat] provided by the local firmware: uint16_t low_rpm_level = 20; // thousand erpm used to set range for throttle resrictions */
/* [compat] provided by the local firmware: uint16_t high_rpm_level = 70; // */
/* [compat] provided by the local firmware: uint16_t throttle_max_at_low_rpm = 400; */
/* [compat] provided by the local firmware: uint16_t throttle_max_at_high_rpm = 2000; */

/* [compat] provided by the local firmware: uint16_t commutation_intervals[6] = { 0 }; */
/* [compat] provided by the local firmware: volatile uint32_t average_interval = 0; */
/* [compat] provided by the local firmware: uint32_t last_average_interval; */
/* [compat] e_com_time provided by commutate.c */

uint16_t ADC_smoothed_input = 0;
/* [compat] 定义放这里，类型与头文件一致 */
uint8_t degrees_celsius = 0;
int16_t converted_degrees;
uint8_t temperature_offset;
#ifdef NXP	// raw temperature uses two 16-bit values
uint16_t ADC_raw_temp[2] = {0};
#else
uint16_t ADC_raw_temp;
#endif
/* [compat] provided by the local firmware: uint16_t ADC_raw_volts; */
/* [compat] provided by the local firmware: uint16_t ADC_raw_current; */
uint16_t ADC_raw_input;
uint16_t ADC_raw_ntc;
uint8_t PROCESS_ADC_FLAG = 0;
/* [compat] 定义放这里，类型与头文件一致 */
bool send_telemetry = 0;
char telemetry_done = 0;
/* [compat] provided by the local firmware: char prop_brake_active = 0; */

volatile char dshot_telemetry = 0;

uint8_t last_dshot_command = 0;
/* [compat] provided by the local firmware: char old_routine = 1; */
/* [compat] provided by the local firmware: uint16_t adjusted_input = 0; */

#define TEMP30_CAL_VALUE ((uint16_t*)((uint32_t)0x1FFFF7B8))
#define TEMP110_CAL_VALUE ((uint16_t*)((uint32_t)0x1FFFF7C2))

uint16_t smoothedcurrent = 0;
const uint8_t numReadings = 50; // the readings from the analog input
uint8_t readIndex = 0; // the index of the current reading
uint32_t total = 0;
uint16_t readings[50];

/* [compat] provided by the local firmware: uint8_t bemf_timeout_happened = 0; */
/* [compat] provided by the local firmware: uint8_t changeover_step = 5; */
/* [compat] provided by the local firmware: uint8_t filter_level = 5; */
uint8_t running = 0;
/* [compat] provided by the local firmware: uint16_t advance = 0; */
uint8_t advancedivisor = 6;
/* [compat] provided by the local firmware: volatile char rising = 1; */

////Space Vector PWM ////////////////
// const int pwmSin[] ={128, 132, 136, 140, 143, 147, 151, 155, 159, 162, 166,
// 170, 174, 178, 181, 185, 189, 192, 196, 200, 203, 207, 211, 214, 218, 221,
// 225, 228, 232, 235, 238, 239, 240, 241, 242, 243, 244, 245, 246, 247, 248,
// 248, 249, 250, 250, 251, 252, 252, 253, 253, 253, 254, 254, 254, 255, 255,
// 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254, 254, 254, 253,
// 253, 253, 252, 252, 251, 250, 250, 249, 248, 248, 247, 246, 245, 244, 243,
// 242, 241, 240, 239, 238, 239, 240, 241, 242, 243, 244, 245, 246, 247, 248,
// 248, 249, 250, 250, 251, 252, 252, 253, 253, 253, 254, 254, 254, 255, 255,
// 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254, 254, 254, 253,
// 253, 253, 252, 252, 251, 250, 250, 249, 248, 248, 247, 246, 245, 244, 243,
// 242, 241, 240, 239, 238, 235, 232, 228, 225, 221, 218, 214, 211, 207, 203,
// 200, 196, 192, 189, 185, 181, 178, 174, 170, 166, 162, 159, 155, 151, 147,
// 143, 140, 136, 132, 128, 124, 120, 116, 113, 109, 105, 101, 97, 94, 90, 86,
// 82, 78, 75, 71, 67, 64, 60, 56, 53, 49, 45, 42, 38, 35, 31, 28, 24, 21, 18,
// 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 8, 7, 6, 6, 5, 4, 4, 3, 3, 3, 2, 2, 2,
// 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 5, 6, 6, 7, 8,
// 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9,
// 8, 8, 7, 6, 6, 5, 4, 4, 3, 3, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
// 1, 2, 2, 2, 3, 3, 3, 4, 4, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 15, 16,
// 17, 18, 21, 24, 28, 31, 35, 38, 42, 45, 49, 53, 56, 60, 64, 67, 71, 75, 78,
// 82, 86, 90, 94, 97, 101, 105, 109, 113, 116, 120, 124};

////Sine Wave PWM ///////////////////
/* [compat] pwmSin 由本工程提供 */
#if 0
int16_t pwmSin[] = {
    180, 183, 186, 189, 193, 196, 199, 202, 205, 208, 211, 214, 217, 220, 224,
    227, 230, 233, 236, 239, 242, 245, 247, 250, 253, 256, 259, 262, 265, 267,
    270, 273, 275, 278, 281, 283, 286, 288, 291, 293, 296, 298, 300, 303, 305,
    307, 309, 312, 314, 316, 318, 320, 322, 324, 326, 327, 329, 331, 333, 334,
    336, 337, 339, 340, 342, 343, 344, 346, 347, 348, 349, 350, 351, 352, 353,
    354, 355, 355, 356, 357, 357, 358, 358, 359, 359, 359, 360, 360, 360, 360,
    360, 360, 360, 360, 360, 359, 359, 359, 358, 358, 357, 357, 356, 355, 355,
    354, 353, 352, 351, 350, 349, 348, 347, 346, 344, 343, 342, 340, 339, 337,
    336, 334, 333, 331, 329, 327, 326, 324, 322, 320, 318, 316, 314, 312, 309,
    307, 305, 303, 300, 298, 296, 293, 291, 288, 286, 283, 281, 278, 275, 273,
    270, 267, 265, 262, 259, 256, 253, 250, 247, 245, 242, 239, 236, 233, 230,
    227, 224, 220, 217, 214, 211, 208, 205, 202, 199, 196, 193, 189, 186, 183,
    180, 177, 174, 171, 167, 164, 161, 158, 155, 152, 149, 146, 143, 140, 136,
    133, 130, 127, 124, 121, 118, 115, 113, 110, 107, 104, 101, 98, 95, 93,
    90, 87, 85, 82, 79, 77, 74, 72, 69, 67, 64, 62, 60, 57, 55,
    53, 51, 48, 46, 44, 42, 40, 38, 36, 34, 33, 31, 29, 27, 26,
    24, 23, 21, 20, 18, 17, 16, 14, 13, 12, 11, 10, 9, 8, 7,
    6, 5, 5, 4, 3, 3, 2, 2, 1, 1, 1, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 1, 1, 1, 2, 2, 3, 3, 4, 5, 5,
    6, 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 18, 20, 21, 23,
    24, 26, 27, 29, 31, 33, 34, 36, 38, 40, 42, 44, 46, 48, 51,
    53, 55, 57, 60, 62, 64, 67, 69, 72, 74, 77, 79, 82, 85, 87,
    90, 93, 95, 98, 101, 104, 107, 110, 113, 115, 118, 121, 124, 127, 130,
    133, 136, 140, 143, 146, 149, 152, 155, 158, 161, 164, 167, 171, 174, 177
};
#endif

// int sin_divider = 2;
/* [compat] provided by the local firmware: int16_t phase_A_position; */
/* [compat] provided by the local firmware: int16_t phase_B_position; */
/* [compat] provided by the local firmware: int16_t phase_C_position; */
/* [compat] provided by the local firmware: uint16_t step_delay = 100; */
/* [compat] provided by the local firmware: char stepper_sine = 0; */
/* [compat] provided by the local firmware: char forward = 1; */
uint16_t gate_drive_offset = DEAD_TIME;

/* [compat] provided by the local firmware: uint8_t stuckcounter = 0; */
uint16_t k_erpm;
uint16_t e_rpm; // electrical revolution /100 so,  123 is 12300 erpm

/* [compat] provided by the local firmware: uint16_t adjusted_duty_cycle; */

/* [compat] provided by the local firmware: uint8_t bad_count = 0; */
/* [compat] provided by the local firmware: uint8_t bad_count_threshold = CPU_FREQUENCY_MHZ / 24; */
uint8_t dshotcommand;
uint16_t armed_count_threshold = 1000;

/* [compat] 定义放这里，类型与头文件一致 */
bool armed = 0;
/* [compat] provided by the local firmware: uint16_t zero_input_count = 0; */

/* [compat] provided by the local firmware: uint16_t input = 0; */
/* [compat] provided by the local firmware: volatile uint16_t newinput = 0; */
/* [compat] provided by the local firmware: volatile char inputSet = 0; */
char dshot = 0;
/* [compat] provided by the local firmware: volatile char servoPwm = 0; */
/* [compat] provided by the local firmware: volatile uint32_t zero_crosses; */

/* [compat] provided by the local firmware: volatile uint8_t zcfound = 0; */

/* [compat] provided by the local firmware: volatile uint8_t bemfcounter; */
/* [compat] provided by the local firmware: uint8_t min_bemf_counts_up = TARGET_MIN_BEMF_COUNTS; */
/* [compat] provided by the local firmware: uint8_t min_bemf_counts_down = TARGET_MIN_BEMF_COUNTS; */

/* [compat] provided by the local firmware: volatile uint16_t lastzctime; */
/* [compat] provided by the local firmware: volatile uint16_t thiszctime; */

/* [compat] provided by the local firmware: volatile uint16_t duty_cycle = 0; */
/* [compat] provided by the local firmware: char step = 1; */
/* [compat] provided by the local firmware: volatile uint32_t commutation_interval = 12500; */
/* [compat] waitTime 由本工程提供 */
uint16_t signaltimeout = 0;
uint8_t ubAnalogWatchdogStatus = 0;

#if defined(NEED_INPUT_READY) || defined(NXP)
volatile char input_ready = 0;
#endif

/* [compat] doPidCalculations 由本工程 functions.c 提供 */
#if 0
int32_t doPidCalculations(struct fastPID* pidnow, int actual, int target)
{

    pidnow->error = actual - target;
    pidnow->integral = pidnow->integral + pidnow->error * pidnow->Ki;
    if (pidnow->integral > pidnow->integral_limit) {
        pidnow->integral = pidnow->integral_limit;
    }
    if (pidnow->integral < -pidnow->integral_limit) {
        pidnow->integral = -pidnow->integral_limit;
    }

    pidnow->derivative = pidnow->Kd * (pidnow->error - pidnow->last_error);
    pidnow->last_error = pidnow->error;

    pidnow->pid_output = pidnow->error * pidnow->Kp + pidnow->integral + pidnow->derivative;

    if (pidnow->pid_output > pidnow->output_limit) {
        pidnow->pid_output = pidnow->output_limit;
    }
    if (pidnow->pid_output < -pidnow->output_limit) {
        pidnow->pid_output = -pidnow->output_limit;
    }
    return pidnow->pid_output;
}

#endif

/* [compat] loadEEpromSettings 由本工程的 eeprom.c / input.c 提供，避免重复定义 */
#if 0
void loadEEpromSettings()
{
    /* [Direct App] 这个函数实际是 eeprom.c 的版本（见下方 #if 0 的说明），
     * 但 2.21 的 main.c 里还有一份同名定义，两处必须保持一致的行为：
     *   - C251 是 C90：变量必须在块首声明
     *   - 2.21 新增的 polling_mode_changeover 必须在这里赋值，否则它停在 0，
     *     zcfoundroutine 的 `ci < polling_mode_changeover` 永不成立
     *   - SET_TEMP_COMP_PWM 让运行时覆盖能到达相函数（相函数只读设置字段）
     * 见 docs/AM32_221_PORTING_PITFALLS.md §一。 */
    uint8_t rpm_level_div;

    read_flash_bin(eepromBuffer.buffer, eeprom_address, sizeof(eepromBuffer.buffer));
    if(eepromBuffer.eeppack.eeprom_version < 3){ // eeprom versions less than 3 had a firmware name string in these bytes 
      eepromBuffer.eeppack.name.v4.max_ramp = 160;    // 0.1% per ms to 25% per ms 
      eepromBuffer.eeppack.name.v4.minimum_duty_cycle = 1; // 0.2% to 51 percent
      eepromBuffer.eeppack.name.v4.disable_stick_calibration = 0; // 
      eepromBuffer.eeppack.name.v4.absolute_voltage_cutoff = 10;  // voltage level 1 to 100 in 0.5v increments
      eepromBuffer.eeppack.name.v4.current_P = 100; // 0-255
      eepromBuffer.eeppack.name.v4.current_I = 0; // 0-255
      eepromBuffer.eeppack.name.v4.current_D = 100; // 0-255
      eepromBuffer.eeppack.name.v4.active_brake_power = 0; // 1-5 percent duty cycle
      eepromBuffer.eeppack.name.v4.brake_on_zero_throttle = 0;
      eepromBuffer.eeppack.name.v4.reserved_eeprom_3[0] = 0; //14-16  for crsf input
      eepromBuffer.eeppack.name.v4.reserved_eeprom_3[1] = 0;
      eepromBuffer.eeppack.name.v4.reserved_eeprom_3[2] = 0;
    }
    if(eepromBuffer.eeppack.name.v4.brake_on_zero_throttle > 9){ // byte 13 held a firmware name character (0x30 or similar) before eeprom version 4
      eepromBuffer.eeppack.name.v4.brake_on_zero_throttle = 0;
    }
    // eepromBuffer.eeppack.advance_level can either be set to 0-3 with config tools less than 1.90 or 10-42 with 1.90 or above 
    if (eepromBuffer.eeppack.advance_level > 42 || (eepromBuffer.eeppack.advance_level < 10 && eepromBuffer.eeppack.advance_level > 3)){
        temp_advance = 16;
    }
    if (eepromBuffer.eeppack.advance_level < 4) {         // old format needs to be converted to 0-32 range
        temp_advance = (eepromBuffer.eeppack.advance_level<<3);
        eepromBuffer.eeppack.advance_level = temp_advance + 10;
    }
    if (eepromBuffer.eeppack.advance_level < 43 && eepromBuffer.eeppack.advance_level > 9 ) { // new format subtract 10 from advance
        temp_advance = eepromBuffer.eeppack.advance_level - 10;
    }

    if (eepromBuffer.eeppack.pwm_frequency < 145 && eepromBuffer.eeppack.pwm_frequency > 7) {
      int divider = eepromBuffer.eeppack.pwm_frequency * 100 / 6;
      TIMER1_MAX_ARR =   PWM_MAX_ARR * 400 / divider;
      SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
    } else {
      tim1_arr = PWM_MAX_ARR;
      SET_AUTO_RELOAD_PWM(tim1_arr);
    }
    if(eepromBuffer.eeppack.name.v4.minimum_duty_cycle < 51 && eepromBuffer.eeppack.name.v4.minimum_duty_cycle > 0){
    minimum_duty_cycle = eepromBuffer.eeppack.name.v4.minimum_duty_cycle * 10;
    }else{
    minimum_duty_cycle = 0;
    }
    if (eepromBuffer.eeppack.startup_power < 151 && eepromBuffer.eeppack.startup_power > 49) {
            min_startup_duty = minimum_duty_cycle + eepromBuffer.eeppack.startup_power;
    } else {
        min_startup_duty = minimum_duty_cycle;
    }
    startup_max_duty_cycle = minimum_duty_cycle + 400;  

    motor_kv = (eepromBuffer.eeppack.motor_kv * 40) + 20;
#ifdef THREE_CELL_MAX
		motor_kv =  motor_kv / 2;
#endif
#ifdef ONE_TWO_CELL_MAX
		motor_kv =  motor_kv / 16;
#endif
    setVolume(2);
    if (eepromBuffer.eeppack.eeprom_version > 0) { // these commands weren't introduced until eeprom version 1.
#ifdef CUSTOM_RAMP

#else
        if (eepromBuffer.eeppack.beep_volume > 11) {
            setVolume(5);
        } else {
            setVolume(eepromBuffer.eeppack.beep_volume);
        }
#endif
        servo_low_threshold = (eepromBuffer.eeppack.servo.low_threshold * 2) + 750; // anything below this point considered 0
        servo_high_threshold = (eepromBuffer.eeppack.servo.high_threshold * 2) + 1750; // anything above this point considered 2000 (max)
        servo_neutral = (eepromBuffer.eeppack.servo.neutral) + 1374;
        servo_dead_band = eepromBuffer.eeppack.servo.dead_band;

        low_cell_volt_cutoff = eepromBuffer.eeppack.low_cell_volt_cutoff + 250; // 2.5 to 3.5 volts per cell range
        
        
#ifndef HAS_HALL_SENSORS
        eepromBuffer.eeppack.use_hall_sensors = 0;
#endif

        if (eepromBuffer.eeppack.sine_mode_changeover_thottle_level < 5 || eepromBuffer.eeppack.sine_mode_changeover_thottle_level > 25) { // sine mode changeover 5-25 percent throttle
            eepromBuffer.eeppack.sine_mode_changeover_thottle_level = 5;
        }
        if (eepromBuffer.eeppack.drag_brake_strength == 0 || eepromBuffer.eeppack.drag_brake_strength > 10) { // drag brake 1-10
            eepromBuffer.eeppack.drag_brake_strength = 10;
        }

        if (eepromBuffer.eeppack.driving_brake_strength == 0 || eepromBuffer.eeppack.driving_brake_strength > 9) { // motor brake 1-9
            eepromBuffer.eeppack.driving_brake_strength = 10;
        }

        if(eepromBuffer.eeppack.driving_brake_strength < 10){
            dead_time_override = DEAD_TIME + (150 - (eepromBuffer.eeppack.driving_brake_strength * 10));
            if (dead_time_override > 200) {
                dead_time_override = 200;
            }
        min_startup_duty = min_startup_duty + dead_time_override;
        minimum_duty_cycle = minimum_duty_cycle + dead_time_override;
        throttle_max_at_low_rpm = throttle_max_at_low_rpm + dead_time_override;
        startup_max_duty_cycle = startup_max_duty_cycle + dead_time_override;
#ifdef STMICRO
        TIM1->BDTR |= dead_time_override;
#endif
#ifdef ARTERY
        TMR1->brk |= dead_time_override;
#endif
#ifdef GIGADEVICES
        TIMER_CCHP(TIMER0) |= dead_time_override;
#endif
#ifdef NXP
    	for (int submodule = 0; submodule <= 2; submodule++) {
    		FLEXPWM0->SM[submodule].DTCNT0 = PWM_DTCNT0_DTCNT0(dead_time_override);	//PWMA deadtime
    		FLEXPWM0->SM[submodule].DTCNT1 = PWM_DTCNT1_DTCNT1(dead_time_override);	//PWMB deadtime
    	}
#endif
#ifdef WCH
            TIM1->BDTR |= dead_time_override;
#endif
        }
        if (eepromBuffer.eeppack.limits.temperature < 70 || eepromBuffer.eeppack.limits.temperature > 140) {
            eepromBuffer.eeppack.limits.temperature = 255;
        }

        if (eepromBuffer.eeppack.limits.current > 0 && eepromBuffer.eeppack.limits.current <= 100) {
            use_current_limit = 1;
        }
        
        currentPid.Kp = eepromBuffer.eeppack.name.v4.current_P*2;
        currentPid.Ki = eepromBuffer.eeppack.name.v4.current_I;
        currentPid.Kd = eepromBuffer.eeppack.name.v4.current_D*2;
        
        if (eepromBuffer.eeppack.sine_mode_power == 0 || eepromBuffer.eeppack.sine_mode_power > 10) {
            eepromBuffer.eeppack.sine_mode_power = 5;
        }

        // unsinged int cant be less than 0
        if (eepromBuffer.eeppack.input_type < 10) {
            switch (eepromBuffer.eeppack.input_type) {
            case AUTO_IN:
                dshot = 0;
                servoPwm = 0;
                EDT_ARMED = 1;
                break;
            case DSHOT_IN:
                dshot = 1;
                EDT_ARMED = 1;
                break;
            case SERVO_IN:
                servoPwm = 1;
                break;
            case SERIAL_IN:
                break;
            case EDTARM_IN:
                EDT_ARM_ENABLE = 1;
                EDT_ARMED = 0;
                dshot = 1;
                break;
            };
        } else {
            dshot = 0;
            servoPwm = 0;
            EDT_ARMED = 1;
        }
        
        if(eepromBuffer.eeppack.name.v4.max_ramp < 10){
          ramp_divider = 9;
          max_ramp_startup = eepromBuffer.eeppack.name.v4.max_ramp;
          max_ramp_low_rpm = eepromBuffer.eeppack.name.v4.max_ramp;
          max_ramp_high_rpm = eepromBuffer.eeppack.name.v4.max_ramp;
        }else{
          ramp_divider = 0;
          if((eepromBuffer.eeppack.name.v4.max_ramp / 10) < max_ramp_startup){
            max_ramp_startup = eepromBuffer.eeppack.name.v4.max_ramp / 10;
          }
          if((eepromBuffer.eeppack.name.v4.max_ramp / 10) < max_ramp_low_rpm){
            max_ramp_low_rpm = eepromBuffer.eeppack.name.v4.max_ramp / 10;
          }
          if((eepromBuffer.eeppack.name.v4.max_ramp / 10) < max_ramp_high_rpm){
            max_ramp_high_rpm = eepromBuffer.eeppack.name.v4.max_ramp / 10;
          }
        }
        
        if (motor_kv <= 20) {
            low_rpm_throttle_limit = 0;
        }
        // guard divisions for an erased eeprom (motor_poles 0 or 0xff),
        // ARM hardware division returns 0 but it is UB in C
        rpm_level_div = 0;
        if (eepromBuffer.eeppack.motor_poles != 0) {
            rpm_level_div = 32 / eepromBuffer.eeppack.motor_poles;
        }
        if (rpm_level_div != 0) {
            low_rpm_level = motor_kv / 100 / rpm_level_div;
            high_rpm_level = motor_kv / 12 / rpm_level_div;
        } else {
            low_rpm_level = 0;
            high_rpm_level = 0;
        }
    }
    reverse_speed_threshold = map(motor_kv, 300, 3000, 1000, 500);
    if (eepromBuffer.eeppack.bi_direction){
      polling_mode_changeover = 500 / 2;
    }else{
      polling_mode_changeover = 500;
    }
    SET_TEMP_COMP_PWM(eepromBuffer.eeppack.comp_pwm);
}
#endif /* [compat] loadEEpromSettings 由本工程提供 */

/* [compat] saveEEpromSettings 由本工程的 eeprom.c / input.c 提供，避免重复定义 */
#if 0
void saveEEpromSettings()
{
    save_flash_nolib(eepromBuffer.buffer, sizeof(eepromBuffer.buffer), eeprom_address);
}
#endif /* [compat] saveEEpromSettings 由本工程提供 */

uint16_t getSmoothedCurrent()
{
    total = total - readings[readIndex];
    readings[readIndex] = ADC_raw_current;
    total = total + readings[readIndex];
    readIndex = readIndex + 1;
    if (readIndex >= numReadings) {
        readIndex = 0;
    }
    smoothedcurrent = total / numReadings;
    return smoothedcurrent;
}

/* [bisect] getBemfState：禁用 2.21 版本，改用原版 commutate.c */
#if 1 /* [bisect] getBemfState 用 2.21 */
void getBemfState()
{
    uint8_t current_state = 0;
#if defined(MCU_F031) || defined(MCU_G031)
    if (step == 1 || step == 4) {
        current_state = PHASE_C_EXTI_PORT->IDR & PHASE_C_EXTI_PIN;
    }
    if (step == 2 || step == 5) { //        in phase two or 5 read from phase A Pf1
        current_state = PHASE_A_EXTI_PORT->IDR & PHASE_A_EXTI_PIN;
    }
    if (step == 3 || step == 6) { // phase B pf0
        current_state = PHASE_B_EXTI_PORT->IDR & PHASE_B_EXTI_PIN;
    }
#else
    //Get current comparator output level
    current_state = !getCompOutputLevel(); // polarity reversed
#endif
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
#endif /* [bisect] getBemfState 用原版 commutate.c */

/* [bisect] commutate：改回原版 commutate.c。
 *
 * 关键：其余七个核心函数（interruptRoutine / PeriodElapsedCallback /
 * zcfoundroutine / getBemfState / advanceincrement / startMotor /
 * changeCompInput）全部来自原版 commutate.c，它们按 step 0..5 理解。
 * 只有 commutate() 用 2.21 的 1..6 编号，导致同一 step 值在两边含义错开一相，
 * 换相时刻整体偏移——实测表现为转速低、电流 1.1A→4A、抖动。
 *
 * map 文件证据：?PR?COMMUTATE?_?MAIN vs 其余 ?_?COMMUTATE。 */
#if 1 /* [bisect] commutate 用 2.21 */
#if ESC_BUS_EXTERNAL_RX
volatile uint16_t escbus_commutations;
volatile uint16_t escbus_starts;
#endif
void commutate()
{
#if ESC_BUS_EXTERNAL_RX
    escbus_commutations++;
#endif
    if (forward == 1) {
        step++;
        if (step > 6) {
            step = 1;
            desync_check = 1;
        }
        /* [Direct App] 用 2.21 原本的 `step % 2`，不做 (step-1) 平移。
         *
         * 试过平移成 (step-1)%2 让 rising 序列与原版一致（0,1,0,1,0,1），
         * 结果 BEMF 判定正确率只有 51-60%（IN=800 BD=531），
         * 表现为剧烈力矩抖动。原因：getBemfState() 里已经有一层
         * `current_state = ~getCompOutputLevel()` 取反，changeCompInput()
         * 里 rising→边沿又是一层取反。再平移 step 就变成三重取反，
         * 过零极性整体翻错。
         *
         * 保持 step % 2 与 2.21 一致，让那两层取反互相抵消。 */
        /* [Direct App] 用 (step-1)%2 而不是 step%2。
         *
         * 2.21 的 step 是 1..6、comStep(step) 内部做 step-1 查表；原版 step 是
         * 0..5、直接查表。同一个相函数，2.21 的 step%2 得到 1,0,1,0,1,0，
         * 原版得到 0,1,0,1,0,1——**六相全部反相**。
         *
         * rising 决定 interruptRoutine() 等哪个边沿，反相后过零在错误的边沿
         * 触发，换相时刻整体错乱，实测表现为转速低、电流 1.1A→4A、力矩抖动。 */
        rising = (step - 1) % 2;
    } else {
        step--;
        if (step < 1) {
            step = 6;
            desync_check = 1;
        }
        rising = !((step - 1) % 2);
    }
#ifdef INVERTED_EXTI
    rising = !rising;
#endif
    __disable_irq(); // don't let dshot interrupt
    if (!prop_brake_active) {
        comStep(step);
    }
    __enable_irq();
    changeCompInput();
#ifndef NO_POLLING_START
	/* [Direct App] 阈值用本工程的值 2500，不是 2.21 的
	 * polling_mode_changeover + 500。
	 *
	 * polling_mode_changeover 是 2.21 新增的变量，它的赋值在 2.21 的
	 * loadEEpromSettings() 里——而那个函数在本工程是屏蔽的（用 eeprom.c 的
	 * 版本），所以它永远是 0。阈值于是变成 500，而本工程原版是 2500。
	 *
	 * 后果很直接：启动阶段 average_interval 立刻超过 500，old_routine 被置 1，
	 * input.c 里 `if (!old_routine) startMotor()` 永不成立，电机永远不转。
	 * 这和实测现象一致：LED 正常闪、有启动音、P0.0 无任何波形。 */
	if (average_interval > 2500) {
      old_routine = 1;
   }
#endif
    bemfcounter = 0;
    zcfound = 0;
    commutation_intervals[step - 1] = commutation_interval; // just used to calulate average
    
#ifdef USE_PULSE_OUT
	if(step == 1 || step == 4  ){
    WRITE_REG(RPM_PULSE_PORT->ODR, READ_REG(RPM_PULSE_PORT->ODR) ^ RPM_PULSE_PIN);
	}
#endif
}
#endif /* [bisect] commutate 用原版 commutate.c */

/*
 * @brief 	Called by the COM_TIMER interrupt handler after the set wait time
 * 			This computes how much to advance in a commutation step.
 * 			This disables the COM_TIMER interrupt.
 * 			Then it enables the comparator to generate its interrupt.
 */
/* [bisect] PeriodElapsedCallback：禁用 2.21 版本，改用原版 commutate.c */
#if 1 /* [bisect] PeriodElapsedCallback 用 2.21 */
void PeriodElapsedCallback()
{
    DISABLE_COM_TIMER_INT(); // disable interrupt
#if ESC_BUS_EXTERNAL_RX
    if (!armed || !running) {
        return; // Ignore an already pending timer after an external stop.
    }
#endif
    commutate();
    commutation_interval = ((commutation_interval)+((lastzctime + thiszctime) >> 1))>>1;
  	if (!eepromBuffer.eeppack.auto_advance) {
	  advance = (commutation_interval * temp_advance) >> 6; // 60 divde 64 0.9375 degree increments
	} else {
	  advance = (commutation_interval * auto_advance_level) >> 6; // 60 divde 64 0.9375 degree increments
    }
    waitTime = (commutation_interval >> 1) - advance;
    if (!old_routine) {
        enableCompInterrupts(); // enable comp interrupt
    }
    if (zero_crosses < 10000) {
        zero_crosses++;
    }
}
#endif /* [bisect] PeriodElapsedCallback 用原版 commutate.c */

/*
 * @brief 	Called by the comparator interrupt handler.
 * 			Disables the comparator interrupt.
 * 			Enables the COM_TIMER and sets it to generate an interrupt after the wait time.
 */
/* [bisect] interruptRoutine：禁用 2.21 版本，改用原版 commutate.c */
#if 1 /* [bisect] interruptRoutine 用 2.21 */
void interruptRoutine()
{
    int i; /* C90 */
//   if (average_interval > 125) {
//        if ((INTERVAL_TIMER_COUNT() < 125) && (duty_cycle < 600) && (zero_crosses < 500)) { // should be impossible, desync?exit anyway
//           return;
//        }
//        stuckcounter++; // stuck at 100 interrupts before the main loop happens
//                        // again.
//        if (stuckcounter > 100) {
//            maskPhaseInterrupts();
//            zero_crosses = 0;
//            return;
//        }
//    }
        for (i = 0; i < filter_level; i++) {
#if defined(MCU_F031) || defined(MCU_G031)
            if (((current_GPIO_PORT->IDR & current_GPIO_PIN) == !(rising))) {
#else
            if (getCompOutputLevel() == rising) {
#endif
                return;
            }
        }
    __disable_irq();
    maskPhaseInterrupts();
    lastzctime = thiszctime;
    thiszctime = INTERVAL_TIMER_COUNT();  
    SET_INTERVAL_TIMER_COUNT(0);
    SET_AND_ENABLE_COM_INT(waitTime+1); // enable COM_TIMER interrupt
    __enable_irq();
}
#endif /* [bisect] interruptRoutine 用原版 commutate.c */

/* [bisect] startMotor：禁用 2.21 版本，改用原版 commutate.c */
#if 1 /* [bisect] startMotor 用 2.21 */
void startMotor()
{
    if (running == 0) {
#if ESC_BUS_EXTERNAL_RX
        escbus_starts++;
#endif
        commutate();
        commutation_interval = 10000;
        SET_INTERVAL_TIMER_COUNT(5000);
        running = 1;
    }
#if ESC_BUS_EXTERNAL_RX
    if (!old_routine) {
        enableCompInterrupts();
    } else {
        maskPhaseInterrupts();
    }
#else
    enableCompInterrupts();
#endif
}
#endif /* [bisect] startMotor 用原版 commutate.c */

/* [compat] setInput 由本工程的 eeprom.c / input.c 提供，避免重复定义 */
#if 0
void setInput()
{
    if (eepromBuffer.eeppack.bi_direction) {
        if (dshot == 0) {
            if (eepromBuffer.eeppack.rc_car_reverse) {
                if (newinput > (1000 + (servo_dead_band << 1))) {
                    if (forward == eepromBuffer.eeppack.dir_reversed) {
                        adjusted_input = 0;
                        //               if (running) {
                        prop_brake_active = 1;
                        if (return_to_center) {
                            forward = 1 - eepromBuffer.eeppack.dir_reversed;
                            prop_brake_active = 0;
                            return_to_center = 0;
                        }
                    }
                    if (prop_brake_active == 0) {
                        return_to_center = 0;
                        adjusted_input = map(newinput, 1000 + (servo_dead_band << 1), 2000, 47, 2047);
                    }
                }
                if (newinput < (1000 - (servo_dead_band << 1))) {
                    if (forward == (1 - eepromBuffer.eeppack.dir_reversed)) {
                        adjusted_input = 0;
                        prop_brake_active = 1;
                        if (return_to_center) {
                            forward = eepromBuffer.eeppack.dir_reversed;
                            prop_brake_active = 0;
                            return_to_center = 0;
                        }
                    }
                    if (prop_brake_active == 0) {
                        return_to_center = 0;
                        adjusted_input = map(newinput, 0, 1000 - (servo_dead_band << 1), 2047, 47);
                    }
                }
                if (newinput >= (1000 - (servo_dead_band << 1)) && newinput <= (1000 + (servo_dead_band << 1))) {
                    adjusted_input = 0;
                    if (prop_brake_active) {
                        prop_brake_active = 0;
                        return_to_center = 1;
                    }
                }
            } else {
                if (newinput > (1000 + (servo_dead_band << 1))) {
                    if (forward == eepromBuffer.eeppack.dir_reversed) {
                        if (((commutation_interval > reverse_speed_threshold) && (duty_cycle < 200)) || stepper_sine) {
                            forward = 1 - eepromBuffer.eeppack.dir_reversed;
                            zero_crosses = 0;
                            old_routine = 1;
                            maskPhaseInterrupts();
                            brushed_direction_set = 0;
                        } else {
                            newinput = 1000;
                        }
                    }
                    adjusted_input = map(newinput, 1000 + (servo_dead_band << 1), 2000, 47, 2047);
                }
                if (newinput < (1000 - (servo_dead_band << 1))) {
                    if (forward == (1 - eepromBuffer.eeppack.dir_reversed)) {
                        if (((commutation_interval > reverse_speed_threshold) && (duty_cycle < 200)) || stepper_sine) {
                            zero_crosses = 0;
                            old_routine = 1;
                            forward = eepromBuffer.eeppack.dir_reversed;
                            maskPhaseInterrupts();
                            brushed_direction_set = 0;
                        } else {
                            newinput = 1000;
                        }
                    }
                    adjusted_input = map(newinput, 0, 1000 - (servo_dead_band << 1), 2047, 47);
                }

                if (newinput >= (1000 - (servo_dead_band << 1)) && newinput <= (1000 + (servo_dead_band << 1))) {
                    adjusted_input = 0;
                    brushed_direction_set = 0;
                }
            }
        }
        if (dshot) {
                     if (eepromBuffer.eeppack.rc_car_reverse) {
                         if (newinput > 1047) {
                         if (forward == eepromBuffer.eeppack.dir_reversed) {
                         adjusted_input = 0;
                         prop_brake_active = 1;
                         if (return_to_center) {
                             forward = 1 - eepromBuffer.eeppack.dir_reversed;
                             prop_brake_active = 0;
                             return_to_center = 0;
                         }
                     }
                     if (prop_brake_active == 0) {
                         return_to_center = 0;
                         adjusted_input = ((newinput - 1048) * 2 + 47) - reversing_dead_band;
                     }
                     }
                     if (newinput <= 1047 && newinput > 47) {
                     if (forward == (1 - eepromBuffer.eeppack.dir_reversed)) {
                         adjusted_input = 0;
                         prop_brake_active = 1;
                         if (return_to_center) {
                             forward = eepromBuffer.eeppack.dir_reversed;
                             prop_brake_active = 0;
                             return_to_center = 0;
                         }
                     }
                     if (prop_brake_active == 0) {
                         return_to_center = 0;
                         adjusted_input = ((newinput - 48) * 2 + 47) - reversing_dead_band;
                     }
                     }
                     if (newinput < 48) {
                     adjusted_input = 0;
                     if (prop_brake_active) {
                         prop_brake_active = 0;
                         return_to_center = 1;
                     }
                 }
                         } else {
            if (newinput > 1047) {

                if (forward == eepromBuffer.eeppack.dir_reversed) {
                    if (((commutation_interval > reverse_speed_threshold) && (duty_cycle < 200)) || stepper_sine) {
                        forward = 1 - eepromBuffer.eeppack.dir_reversed;
                        zero_crosses = 0;
                        old_routine = 1;
                        maskPhaseInterrupts();
                        brushed_direction_set = 0;
                     } else {
                        newinput = 0;
                    }
                }
                adjusted_input = ((newinput - 1048) * 2 + 47) - reversing_dead_band;
            }
            if (newinput <= 1047 && newinput > 47) {
                if (forward == (1 - eepromBuffer.eeppack.dir_reversed)) {
                    if (((commutation_interval > reverse_speed_threshold) && (duty_cycle < 200)) || stepper_sine) {
                        zero_crosses = 0;
                        old_routine = 1;
                        forward = eepromBuffer.eeppack.dir_reversed;
                        maskPhaseInterrupts();
                        brushed_direction_set = 0;
                     } else {
                        newinput = 0;
                    }
                }
                adjusted_input = ((newinput - 48) * 2 + 47) - reversing_dead_band;
            }
            if (newinput < 48) {
                adjusted_input = 0;
                brushed_direction_set = 0;
                }
            }
        }
    } else {
        adjusted_input = newinput;
    }
#ifndef BRUSHED_MODE
    if ((bemf_timeout_happened > bemf_timeout) && eepromBuffer.eeppack.stuck_rotor_protection) {
        allOff();
        maskPhaseInterrupts();
        input = 0;
        bemf_timeout_happened = 102;
#ifdef USE_RGB_LED
        setIndividualRGBLed(1, 0, 0);
#endif
    } else {
#ifdef FIXED_DUTY_MODE
        input = FIXED_DUTY_MODE_POWER * 20 + 47;
#else
        if (eepromBuffer.eeppack.use_sine_start) {
            if (adjusted_input < 30) { // dead band ?
                input = 0;
            }
            if (adjusted_input > 30 && adjusted_input < (eepromBuffer.eeppack.sine_mode_changeover_thottle_level * 20)) {
                input = map(adjusted_input, 30,
                    (eepromBuffer.eeppack.sine_mode_changeover_thottle_level * 20), 47, 160);
            }
            if (adjusted_input >= (eepromBuffer.eeppack.sine_mode_changeover_thottle_level * 20)) {
                input = map(adjusted_input, (eepromBuffer.eeppack.sine_mode_changeover_thottle_level * 20),
                    2047, 160, 2047);
            }
        } else {
            if (use_speed_control_loop) {
                if (drive_by_rpm) {
                    target_e_com_time = 60000000 / map(adjusted_input, 47, 2047, MINIMUM_RPM_SPEED_CONTROL, MAXIMUM_RPM_SPEED_CONTROL) / (eepromBuffer.eeppack.motor_poles / 2);
                    if (adjusted_input < 47) { // dead band ?
                        input = 0;
                        speedPid.error = 0;
                        input_override = 0;
                    } else {
                        input = (uint16_t)(input_override / 10000); // speed control pid override
                        if (input > 2047) {
                            input = 2047;
                        }
                        if (input < 48) {
                            input = 48;
                        }
                    }
                } else {

                    input = (uint16_t)(input_override / 10000); // speed control pid override
                    if (input > 2047) {
                        input = 2047;
                    }
                    if (input < 48) {
                        input = 48;
                    }
                }
            } else {

                input = adjusted_input;
            }
        }
#endif
    }
#endif
#ifndef BRUSHED_MODE
if (!stepper_sine && armed) {
        if (input >= 47 + (80 * eepromBuffer.eeppack.use_sine_start)) {
            if (running == 0) {
                allOff();
                if (!old_routine) {
                    startMotor();
                }
                running = 1;
                last_duty_cycle = min_startup_duty;
            }

            if (eepromBuffer.eeppack.use_sine_start) {
                duty_cycle_setpoint = map(input, 137, 2047, minimum_duty_cycle+40, 2000);
            } else {
                duty_cycle_setpoint = map(input, 47, 2047, minimum_duty_cycle, 2000);
            }

            if (!eepromBuffer.eeppack.rc_car_reverse) {
                prop_brake_active = 0;
            }
        }

        if (input < 47 + (80 * eepromBuffer.eeppack.use_sine_start)) {
            if (play_tone_flag != 0) {
                switch (play_tone_flag) {
									
                case 1:
                    playDefaultTone();
                    break;
                case 2:
                    playChangedTone();
                    break;
                case 3:
                    playBeaconTune3();
                    break;
                case 4:
                    playInputTune2();
                    break;
                case 5:
                    playDefaultTone();
                    break;
                }
                play_tone_flag = 0;
            }

            if (!eepromBuffer.eeppack.comp_pwm) {
                duty_cycle_setpoint = 0;
                if (!running) {
                    old_routine = 1;
                    zero_crosses = 0;
                    if (eepromBuffer.eeppack.brake_on_stop) {
                        fullBrake();
                    } else {
                        if (!prop_brake_active) {
                            allOff();
                        }
                    }
                }
                if (eepromBuffer.eeppack.rc_car_reverse && prop_brake_active) {
#ifndef PWM_ENABLE_BRIDGE

                  if (dshot == 0) prop_brake_duty_cycle = (getAbsDif(1000, newinput) + 1000);
                    if (dshot)  {
                        if (newinput <= 1047 && newinput > 47) prop_brake_duty_cycle = ((newinput - 48) * 2 + 47) - reversing_dead_band;
                        if (newinput > 1047) prop_brake_duty_cycle = ((newinput - 1048) * 2 + 47) - reversing_dead_band;
                    }
                    if (prop_brake_duty_cycle >= (1999)) {

                        fullBrake();
                    } else {
                        proportionalBrake();
                    }
#endif
                }
            } else {
                if (!running) {

                    old_routine = 1;
                    zero_crosses = 0;
                    bad_count = 0;
                    if (eepromBuffer.eeppack.brake_on_stop > 0) {
                        if (!eepromBuffer.eeppack.use_sine_start) {
#ifndef PWM_ENABLE_BRIDGE
                          if(eepromBuffer.eeppack.brake_on_stop == 1){
                             prop_brake_duty_cycle =  eepromBuffer.eeppack.drag_brake_strength * 200;
                              if (prop_brake_duty_cycle >= (1999)) {
                                fullBrake();
                              } else {
                                proportionalBrake();
                                prop_brake_active = 1;
                              }
                           }
#else
                            // todo add proportional braking for pwm/enable style bridge.
#endif
                        }
                    } else {
                        allOff();
                    }
                    duty_cycle_setpoint = 0;
                }

                phase_A_position = ((step - 1) * 60) + enter_sine_angle;
                if (phase_A_position > 359) {
                    phase_A_position -= 360;
                }
                phase_B_position = phase_A_position + 119;
                if (phase_B_position > 359) {
                    phase_B_position -= 360;
                }
                phase_C_position = phase_A_position + 239;
                if (phase_C_position > 359) {
                    phase_C_position -= 360;
                }

                if (eepromBuffer.eeppack.use_sine_start == 1) {
                    stepper_sine = 1;
                }
                duty_cycle_setpoint = 0;
            }
        }
        if (!prop_brake_active) {
            if (input >= 47 && (zero_crosses < (uint32_t)(30 >> eepromBuffer.eeppack.stall_protection))) {
                if (duty_cycle_setpoint < min_startup_duty) {
                    duty_cycle_setpoint = min_startup_duty;
                }
                if (duty_cycle_setpoint > startup_max_duty_cycle) {
                    duty_cycle_setpoint = startup_max_duty_cycle;
                }
            }

            if (duty_cycle_setpoint > duty_cycle_maximum) {
                duty_cycle_setpoint = duty_cycle_maximum;
            }
            if (use_current_limit) {
                if (duty_cycle_setpoint > use_current_limit_adjust) {
                    duty_cycle_setpoint = use_current_limit_adjust;
                }
            }

            if (stall_protection_adjust > 0 && input > 47) {

                duty_cycle_setpoint = duty_cycle_setpoint + (uint16_t)(stall_protection_adjust/10000);
            }
        }
    }
#endif
}
#endif /* [compat] setInput 由本工程提供 */

#if DIRECT_APP_RELEASE_DEFAULTS && !ESC_BUS_OWN_MOTOR_SM
static void directAppReleaseArmTick(void)
{
    if (armed) {
        return;
    }
    if (!directAppMotorEnablePermitted() || !inputSet || adjusted_input != 0 ||
        zero_input_count == 0 || LOW_VOLTAGE_CUTOFF ||
        (eepromBuffer.eeppack.low_voltage_cut_off &&
         battery_voltage < cell_count * low_cell_volt_cutoff)) {
        armed_timeout_count = 0;
    } else if (armed_timeout_count < LOOP_FREQUENCY_HZ) {
        armed_timeout_count++;
    } else if (zero_input_count > 30 && directAppMotorEnablePermitted()) {
        armed = 1;
        if (eepromBuffer.eeppack.beep_volume != 0u) {
            escbusAppArmingToneStart();
        }
    }
}
#endif

void tenKhzRoutine()
{ // 20khz as of 2.00 to be renamed
    int i; /* C90 */

    /* [Direct App] H6：20 kHz 钩子，台架镜像里维持油门与 armed 状态。
     * 这是热路径，只做转发，不加任何判断。 */
    directAppHookMainLoopTick();
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
    /* 位置与 bench_run 的钩子完全一致（tick 最开头、AM32 本 tick 逻辑之前）。
     * 实测过放在函数中段：duty 能上台但电机不转，说明钉值的时机同样重要。 */
    escbusAppMotorTick();
#endif
#if ESC_BUS_ENABLED
    /* ESC Bus：从 UART1 取字节、解析 CTRL、驱动 newinput / 超时。
     * 放在这里而不是主 while(1)：1 kHz 的 CTRL 必须以 20 kHz 的节奏取样，
     * 主循环的周期不固定。每 tick 最多消费 8 字节，有上界。 */
    escbusAppTick();
#endif
    duty_cycle = duty_cycle_setpoint;
    tenkhzcounter++;
    ledcounter++;
    ramp_count++;
    one_khz_loop_counter++;
#if DIRECT_APP_RELEASE_DEFAULTS
#if !(ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS)
    directAppReleaseArmTick();
#endif
#else
    if (!armed) {
        if (cell_count == 0) {
            if (inputSet) {
                if (adjusted_input == 0) {
                    armed_timeout_count++;
                    if (armed_timeout_count > LOOP_FREQUENCY_HZ) { // one second
                        if (zero_input_count > 30) {
                            /* [Direct App] 安全闸门：任一阻断项仍打开、或
                             * DRV8320H 报 nFAULT 时，绝不置 armed。2.21 的
                             * 上游 main.c 没有这个检查（它假定平台层自行
                             * 处理），本工程的原始 main.c 有，这里必须保留。 */
                            if (!directAppMotorEnablePermitted()) {
                                armed = 0;
                                inputSet = 0;
                                armed_timeout_count = 0;
                            } else {
                            armed = 1;
                            }
#ifdef USE_LED_STRIP
                            //	send_LED_RGB(0,0,0);
                            delayMicros(1000);
                            send_LED_RGB(0, 255, 0);
#endif
#ifdef USE_RGB_LED
                            setIndividualRGBLed(0,1,0);
#endif
#if ESC_BUS_EXTERNAL_RX
                            if (armed) {
                                escbusAppArmingToneStart();
                            }
#else
                            if ((cell_count == 0) && eepromBuffer.eeppack.low_voltage_cut_off == 1) {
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
#endif /* ESC_BUS_EXTERNAL_RX */
                            if (!servoPwm && !dshot) {
                                eepromBuffer.eeppack.rc_car_reverse = 0;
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
#endif

#if ESC_BUS_EXTERNAL_RX
    /* Keep UART reception and foreground parsing running during arming sound.
     * Tone tick owns PWM only while armed at zero throttle. */
    if (escbusAppArmingToneTick()) {
        return;
    }
#endif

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
	//				send_LED_RGB(255, 0, 0);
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
            PROCESS_ADC_FLAG = 1; // set flag to do new adc read at lower priority
            one_khz_loop_counter = 0;
            if (use_current_limit && running) {
                use_current_limit_adjust -= (int16_t)(doPidCalculations(&currentPid, actual_current,
#if DIRECT_APP_RELEASE_DEFAULTS
                                                          (int)eepromBuffer.eeppack.limits.current * 100)
#else
                                                          eepromBuffer.eeppack.limits.current * 2 * 100)
#endif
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
                if (stall_protection_adjust > 150 * 10000) {
                    stall_protection_adjust = 150 * 10000;
                }
                if (stall_protection_adjust <= 0) {
                    stall_protection_adjust = 0;
                }
            }
            if (use_speed_control_loop && running) {
                input_override += doPidCalculations(&speedPid, e_com_time, target_e_com_time);
                if (input_override > 2047 * 10000) {
                    input_override = 2047 * 10000;
                }
                if (input_override < 0) {
                    input_override = 0;
                }
                if (zero_crosses < 100) {
                    speedPid.integral = 0;
                }
            }
        }
        if (ramp_count > ramp_divider) {
          ramp_count = 0;
#ifdef VOLTAGE_BASED_RAMP
            uint16_t voltage_based_max_change = map(battery_voltage, 800, 2200, 10, 1);
            if (average_interval > 200) {
                max_duty_cycle_change = voltage_based_max_change;
            } else {
                max_duty_cycle_change = voltage_based_max_change * 3;
            }
#else
            if (zero_crosses < 150 || last_duty_cycle < 150) {   
                max_duty_cycle_change = max_ramp_startup;
            } else {
                if (average_interval > 500) {
                    max_duty_cycle_change = max_ramp_low_rpm;
                } else {
                    max_duty_cycle_change = max_ramp_high_rpm;
                }
            }
          
#endif
#ifdef CUSTOM_RAMP
   //         max_duty_cycle_change = eepromBuffer[30];
#endif
            if ((duty_cycle - last_duty_cycle) > max_duty_cycle_change) {
                duty_cycle = last_duty_cycle + max_duty_cycle_change;

            }
            if ((last_duty_cycle - duty_cycle) > max_duty_cycle_change) {
                duty_cycle = last_duty_cycle - max_duty_cycle_change;
            }
            }else{
             duty_cycle = last_duty_cycle;
            }

        if ((armed && running) && input > 47) {
          if(zero_throttle_brake_active){
            zero_throttle_brake_active = 0;
            SET_TEMP_COMP_PWM(eepromBuffer.eeppack.comp_pwm);
          }else{
            adjusted_duty_cycle = ((duty_cycle * tim1_arr) / 2000) + 1;
        }
        } else {
          if(running && input < 47){ // brake on zero throttle behavior while motor is still rotating
            if(eepromBuffer.eeppack.name.v4.brake_on_zero_throttle == 1){   // coast on 0 throttle
              SET_TEMP_COMP_PWM(0);                            // tracks rpm until stopped 
              zero_throttle_brake_active = 1;
            }
              if(eepromBuffer.eeppack.name.v4.brake_on_zero_throttle == 2){   // motor brake on 0 throttle    
              SET_TEMP_COMP_PWM(1);                             // tracks rpm until stopped
              zero_throttle_brake_active = 1;
            }
              if((eepromBuffer.eeppack.name.v4.brake_on_zero_throttle > 2) && (eepromBuffer.eeppack.name.v4.brake_on_zero_throttle < 10)){   // brake on 0 throttle after 2 + x seconds
              if(zero_throttle_brake_active == 0){
                brake_countdown = eepromBuffer.eeppack.name.v4.brake_on_zero_throttle - 2;  // brake countdown decremented in 10khz routine
                tenkhzcounter = 10000; 
              }
              if((brake_countdown == 0) && (zero_throttle_brake_active == 1)){
                zero_crosses = 0;                          // after countdown forces the brake on stop behavior 
                running = 0;                               // stops tracking rpm
              }
              zero_throttle_brake_active = 1;
              }
              adjusted_duty_cycle = ((duty_cycle * tim1_arr) / 2000);
          } else{  // input less than 47 and not running, normal brake on stop behavior
            if (prop_brake_active) {
              adjusted_duty_cycle =  tim1_arr - ((prop_brake_duty_cycle * tim1_arr) / 2000);
            } else {
              if((eepromBuffer.eeppack.brake_on_stop == 2) && armed){  // require arming for active brake
                comStep(2);
                adjusted_duty_cycle = DEAD_TIME + ((eepromBuffer.eeppack.name.v4.active_brake_power * tim1_arr) / 2000)* 10;
            }else{
                adjusted_duty_cycle = ((duty_cycle * tim1_arr) / 2000);
            }
            }
          }
        }
        last_duty_cycle = duty_cycle;
        SET_AUTO_RELOAD_PWM(tim1_arr);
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

void processDshot()
{
    if (compute_dshot_flag == 1) {
        computeDshotDMA();
        compute_dshot_flag = 0;
    }
    if (compute_dshot_flag == 2) {
      if(e_com_time > 65535){    // beyond dshot range
        make_dshot_package(65535);
      }else{
        make_dshot_package(e_com_time);
      }
        compute_dshot_flag = 0;
        return;
    }
    setInput();
}

/* [bisect] advanceincrement：禁用 2.21 版本，改用原版 commutate.c */
#if 1 /* [bisect] advanceincrement 用 2.21 */
/* [Direct App] 2.21 上游这里写的是 `if (!forward)`，与它自己其余部分矛盾：
 *
 *   commutate()      forward = 1  ->  step++          （正转时 step 递增）
 *   tenKhzRoutine()  phase_A_position = (step-1)*60    （step 递增 -> 相位递增）
 *
 * 所以 forward=1 必须对应 phase_X_position++，也就是本工程原版
 * commutate.c 的写法。2.21 的 !forward 会让正弦启动的相位斜坡反向。
 *
 * 已核对两版的 pwmSin[] 表逐项相同（180,183,186,...），所以不是表方向的问题；
 * 这是 AM32 2.21 上游自身的 bug，不是本工程适配引入的
 * （firmware/AM32Core/upstream/Src/main.c 里同样是 !forward）。
 *
 * 改成 forward，与 commutate() 和相位初始化保持一致。 */
void advanceincrement()
{
    /* [Direct App] 上游写 `if (!forward)`，与它自己的 commutate()
     * （forward=1 -> step++）和 phase_A_position = (step-1)*60 矛盾，
     * 正弦启动的相位斜坡会反向。见 docs/AM32_221_PORTING_PITFALLS.md §7.5。 */
    if (forward) {
        phase_A_position++;
        if (phase_A_position > 359) {
            phase_A_position = 0;
        }
        phase_B_position++;
        if (phase_B_position > 359) {
            phase_B_position = 0;
        }
        phase_C_position++;
        if (phase_C_position > 359) {
            phase_C_position = 0;
        }
    } else {
        phase_A_position--;
        if (phase_A_position < 0) {
            phase_A_position = 359;
        }
        phase_B_position--;
        if (phase_B_position < 0) {
            phase_B_position = 359;
        }
        phase_C_position--;
        if (phase_C_position < 0) {
            phase_C_position = 359;
        }
    }
#ifdef GIMBAL_MODE
    setPWMCompare1(((2 * pwmSin[phase_A_position]) + gate_drive_offset) * TIMER1_MAX_ARR / 2000);
    setPWMCompare2(((2 * pwmSin[phase_B_position]) + gate_drive_offset) * TIMER1_MAX_ARR / 2000);
    setPWMCompare3(((2 * pwmSin[phase_C_position]) + gate_drive_offset) * TIMER1_MAX_ARR / 2000);
#else
    setPWMCompare1(
        (((2 * pwmSin[phase_A_position] / SINE_DIVIDER) + gate_drive_offset) * TIMER1_MAX_ARR / 2000) * eepromBuffer.eeppack.sine_mode_power / 10);
    setPWMCompare2(
        (((2 * pwmSin[phase_B_position] / SINE_DIVIDER) + gate_drive_offset) * TIMER1_MAX_ARR / 2000) * eepromBuffer.eeppack.sine_mode_power / 10);
    setPWMCompare3(
        (((2 * pwmSin[phase_C_position] / SINE_DIVIDER) + gate_drive_offset) * TIMER1_MAX_ARR / 2000) * eepromBuffer.eeppack.sine_mode_power / 10);
#endif
}
#endif /* [bisect] advanceincrement 用原版 commutate.c */

/* [bisect] zcfoundroutine：禁用 2.21 版本，改用原版 commutate.c */
#if 1 /* [bisect] zcfoundroutine 用 2.21 */
void zcfoundroutine()
{ // only used in polling mode, blocking routine.
    thiszctime = INTERVAL_TIMER_COUNT();
    SET_INTERVAL_TIMER_COUNT(0);
    commutation_interval = (thiszctime + (3 * commutation_interval)) / 4;
    advance = (temp_advance * commutation_interval) >> 6; //   7.5 degree increments
    waitTime = commutation_interval / 2 - advance;
    while ((INTERVAL_TIMER_COUNT()) < (waitTime)) {
        if (zero_crosses < 5) {
            break;
        }
    }
#ifdef MCU_GDE23
    TIMER_CAR(COM_TIMER) = waitTime;
#endif
#ifdef STMICRO
    COM_TIMER->ARR = waitTime;
#endif
#ifdef MCU_AT32
		COM_TIMER->pr = waitTime;
#endif
#ifdef NXP
//	COM_TIMER->MSR[0] = waitTime;
	COM_TIMER->MR[0] = waitTime;
#endif

    commutate();
    bemfcounter = 0;
    bad_count = 0;

    zero_crosses++;
#ifdef NO_POLLING_START     // changes to interrupt mode after 2 zero crosses, does not re-enter
       if (zero_crosses > 2) {
            old_routine = 0;
            enableCompInterrupts(); // enable interrupt
        }
#else
    if (eepromBuffer.eeppack.stall_protection || eepromBuffer.eeppack.rc_car_reverse) {
        if (zero_crosses >= 20 && commutation_interval <= 2000) {
            old_routine = 0;
            enableCompInterrupts(); // enable interrupt
        }
    } else {
       if (commutation_interval < polling_mode_changeover) {
            old_routine = 0;
            enableCompInterrupts(); // enable interrupt
        }
    }
 #endif
}
#endif /* [bisect] zcfoundroutine 用原版 commutate.c */
#ifdef BRUSHED_MODE
void runBrushedLoop()
{

    uint16_t brushed_duty_cycle = 0;

    if (brushed_direction_set == 0 && adjusted_input > 48) {
        if (forward) {
            allOff();
            delayMicros(10);
            twoChannelForward();
        } else {
            allOff();
            delayMicros(10);
            twoChannelReverse();
        }
        brushed_direction_set = 1;
    }

    brushed_duty_cycle = map(adjusted_input, 48, 2047, 0,
        (TIMER1_MAX_ARR - (TIMER1_MAX_ARR / 20)));

    if (degrees_celsius > eepromBuffer.eeppack.limits.temperature) {
        duty_cycle_maximum = map(degrees_celsius, eepromBuffer.eeppack.limits.temperature,
            eepromBuffer.eeppack.limits.temperature + 20, TIMER1_MAX_ARR / 2, 1);
    } else {
        duty_cycle_maximum = TIMER1_MAX_ARR - 50;
    }
    if (brushed_duty_cycle > duty_cycle_maximum) {
        brushed_duty_cycle = duty_cycle_maximum;
    }

    if (use_current_limit) {
        use_current_limit_adjust -= (int16_t)(doPidCalculations(&currentPid, actual_current,
                                                  eepromBuffer.eeppack.limits.current * 2 * 100)
            / 10000);
        if (use_current_limit_adjust < minimum_duty_cycle) {
            use_current_limit_adjust = minimum_duty_cycle;
        }

        if (brushed_duty_cycle > use_current_limit_adjust) {
            brushed_duty_cycle = use_current_limit_adjust;
        }
    }
    if ((brushed_duty_cycle > 0) && armed) {
        SET_DUTY_CYCLE_ALL(brushed_duty_cycle);
        //	  	TIM1->CCR1 = brushed_duty_cycle;
        //		TIM1->CCR2 = brushed_duty_cycle;
        //		TIM1->CCR3 = brushed_duty_cycle;

    } else {
        SET_DUTY_CYCLE_ALL(0);
        //		TIM1->CCR1 = 0;
        //// 		TIM1->CCR2 = 0; 		TIM1->CCR3 = 0;
        brushed_direction_set = 0;
    }
}
#endif


/*
  check device info from the bootloader, confirming pin code and eeprom location
 */
/* 直启镜像不调用此函数，见 main() 里的说明。保留实现以便对照上游。 */
/* [Direct App] checkDeviceInfo() 整段删除。
 *
 * 它读 0xFF1000 处的 bootloader 设备信息和 RSTFLAG 握手，而本镜像的 reset
 * vector 就是 0xFF0000，没有 bootloader。保留实现只会让 AC-03 的静态检查
 * 需要在「函数存在但没调用」上做妥协，不如直接删掉——上游原版在
 * firmware/AM32Core/upstream/Src/main.c 里完好保存，需要对照时去那里看。 */

int main(void)
{
    int i; /* C90: 块首声明 */

#ifdef NXP
    initCorePeripherals();
    checkDeviceInfo();
    loadEEpromSettings();
    enableCorePeripherals();
    initAfterJump();
#else
    /* [Direct App] H1：先建立「不驱动桥」的 GPIO 状态，再让任何外设配置碰
     * 栅极驱动引脚。initAfterReset() 是直启镜像的复位入口（无 bootloader）。 */
    initAfterReset();
    directAppHookPreInit();

    initAfterJump();          /* 2.21 契约符号，本平台是空实现 */
    /* [Direct App] checkDeviceInfo() 不调用：它读 0xFF1000 的 bootloader 设备
     * 信息和 RSTFLAG 握手，直启镜像（reset vector = 0xFF0000）没有这些。
     * AC-03 检查的就是这一点。 */
    initCorePeripherals();
    enableCorePeripherals();
#if DIRECT_APP_RELEASE_DEFAULTS
    directAppLoadReleaseSettings();
    cell_count = eepromBuffer.buffer[RELEASE_CELLS_OFFSET];
#else
    loadEEpromSettings();
#endif
#endif

#if DIRECT_APP_BENCH_RUN
    /* 台架模式：空白芯片否则会被下面的 blank-EEPROM 规则判为 disarmed，
     * 启动音永远到不了。先备一份最小设置再重新加载。 */
    directAppBenchEnsureSettings();
    loadEEpromSettings();
#endif

    /* [Direct App] H2：强制 disarmed，然后判定电机路径是否放行。
     * 任一阻断项仍打开时返回 0，进入安全空闲循环（不返回）。 */
    if (!directAppHookPostSettings()) {
        directAppHookSafeIdle();
    }

    /* [Direct App] H3：放行之后才使能过零比较器。B1 未关闭时钩子为空。 */
    directAppHookEnableZeroCross();

    /* Legacy images retain their original timer startup order. Release starts
     * TMR4 after the driver gate and bus initialization below. TMR0 is armed
     * on demand by the commutation path, not during release startup. */
#if !DIRECT_APP_RELEASE_DEFAULTS
    ET0 = 1;
    IE2 |= 0x40;
#endif

    if (VERSION_MAJOR != eepromBuffer.eeppack.version.major || VERSION_MINOR != eepromBuffer.eeppack.version.minor || EEPROM_VERSION > eepromBuffer.eeppack.eeprom_version) {
        /* [Direct App] 只改 RAM，不写 flash：IAP 时序/区域未台架确认（B2），
         * 自动保存可能损坏应用区。2.21 上游这里调 saveEEpromSettings()。
         * input_type = 255 让过期扇区保持 disarmed。 */
        eepromBuffer.eeppack.version.major = VERSION_MAJOR;
        eepromBuffer.eeppack.version.minor = VERSION_MINOR;
        eepromBuffer.eeppack.input_type = 255; /* invalid => disarmed */
    }
    
    if (eepromBuffer.eeppack.dir_reversed == 1) {
        forward = 0;
    } else {
        forward = 1;
    }
    tim1_arr = TIMER1_MAX_ARR;
    if (!eepromBuffer.eeppack.comp_pwm) {
        eepromBuffer.eeppack.use_sine_start = 0; // sine start requires complementary pwm.
    }

    if (eepromBuffer.eeppack.rc_car_reverse) { // overrides a whole lot of things!
        throttle_max_at_low_rpm = 1000;
        eepromBuffer.eeppack.bi_direction = 1;
        eepromBuffer.eeppack.use_sine_start = 0;
        low_rpm_throttle_limit = 1;
        eepromBuffer.eeppack.variable_pwm = 0;
        eepromBuffer.eeppack.name.v4.brake_on_zero_throttle = 0;
        eepromBuffer.eeppack.comp_pwm = 0;
        SET_TEMP_COMP_PWM(0);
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
    /* [Direct App] H4 → H5，顺序不可颠倒：DRV8320H 必须先醒，栅极引脚才能
     * 到达 MOSFET。H4 受安全闸门限速（闸门开着时它什么都不做，改为重申安全
     * 状态）；H5 把栅极引脚交还 PWMA，默认镜像留着 ENO=0/MOE=0 计数器停止。 */
    directAppHookEnableDriver();
    directAppHookReleasePwm();
#endif
#ifdef USE_LED_STRIP
    send_LED_RGB(125, 0, 0);
#endif
#ifdef USE_RGB_LED
     setIndividualRGBLed(1,0,0);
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
    eepromBuffer.eeppack.use_sine_start = 0;
    target_e_com_time = 60000000 / FIXED_SPEED_MODE_RPM / (eepromBuffer.eeppack.motor_poles / 2);
    input = 48;
#endif

#else
#ifdef BRUSHED_MODE
    // bi_direction = 1;
    commutation_interval = 5000;
    eepromBuffer.eeppack.use_sine_start = 0;
    maskPhaseInterrupts();
    playBrushedStartupTune();
#else
 #ifdef MCU_AT415
    play_tone_flag = 5;
 #elif DIRECT_APP_RELEASE_DEFAULTS
    if (eepromBuffer.eeppack.beep_volume != 0u) {
        playStartupTune();
    }
 #else
    playStartupTune();
 #endif
#endif
    zero_input_count = 0;
#if DIRECT_APP_RELEASE_DEFAULTS
    IWDG_Init();
#else
    MX_IWDG_Init();
#endif
    RELOAD_WATCHDOG_COUNTER();
#ifdef GIMBAL_MODE
    eepromBuffer.eeppack.bi_direction = 1;
    eepromBuffer.eeppack.use_sine_start = 1;
#endif

#ifdef USE_ADC_INPUT
    armed_count_threshold = 5000;
    inputSet = 1;

#else
    // checkForHighSignal();     // will reboot if signal line is high for 10ms
    receiveDshotDma();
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

#if ESC_BUS_ENABLED
    /* 设置已加载、UART1 已初始化，接收状态机从此刻开始工作。
     * 必须在启动音结束之后：启动音会重写 PWM 预分频与比较寄存器，
     * 早于它开始收帧没有意义（这个窗口里飞控的 CTRL 会被丢弃）。 */
    escbusAppInit();
#if DIRECT_APP_RELEASE_DEFAULTS
    /* A denied driver enable clears ET4 along with ET0. Only restore TMR4:
     * ADC scheduling, link timeout and UART TX DMA completion still run while
     * motor arming and TMR0 remain blocked.
     *
     * 2026-12-07 实测：这里补 ET0=1（与台架镜像的 legacy 初始化一致）后，
     * 电机行为完全没变（duty 300、old_routine 恒 1、不转），所以撤回。
     * 结论：TMR0 未被使能不是本次卡点，别再重复这条试错。
     *
     * TMR0 (ET0) is the commutation interval timer, and it was being left
     * disabled in release builds: the legacy startup block above is compiled
     * out under DIRECT_APP_RELEASE_DEFAULTS, and the 1 kHz blind ET0=1 that
     * escbus_app.c used to do was removed by d1b2836 (it caused phantom
     * commutations). With TMR0 dead and old_routine==1, startMotor() is never
     * called either, so the only remaining commutation source was the
     * "INTERVAL_TIMER > 45000" BEMF-timeout kick: one step every ~45 ms. The
     * motor therefore never turned, at any duty. Bench images set ET0=1 in
     * their legacy init block, which is why ss15hold spins and a release
     * image does not. This enables it exactly once, at init, in the same
     * order the bench image does, so TMR0 only fires after the commutation
     * path reloads it via SET_AND_ENABLE_COM_INT(). */
    ET4 = 1;
#endif
#endif

#if DIRECT_APP_BENCH_RUN
    /* [Direct App] 只在启动音结束后 arm：启动音会重写 PWM 预分频与比较寄存器。
     * 缺这句的现象同样是「有蜂鸣、不转」——bench_ready=0 时
     * directAppBenchTick() 第一行就返回。 */
    directAppBenchInit();
#endif

    while (1) {
#if ESC_BUS_EXTERNAL_RX
        escbusAppProcess();
#endif
e_com_time = ((commutation_intervals[0] + commutation_intervals[1] + commutation_intervals[2] + commutation_intervals[3] + commutation_intervals[4] + commutation_intervals[5]) + 4) >> 1; // COMMUTATION INTERVAL IS 0.5US INCREMENTS 

#if defined(FIXED_DUTY_MODE) || defined(FIXED_SPEED_MODE)
        setInput();
#endif

#ifdef NEED_INPUT_READY
 #ifdef MCU_F031
    if (input_ready) {
    setInput(); 
    input_ready = 0;
    }
#else
    if (input_ready) {
     processDshot();
     input_ready = 0;
     }
#endif
#endif
if(zero_crosses < 5){
    if(eepromBuffer.eeppack.bi_direction){
     min_bemf_counts_up = TARGET_MIN_BEMF_COUNTS + 1;
     min_bemf_counts_down = TARGET_MIN_BEMF_COUNTS + 1;
   }else{
     min_bemf_counts_up = TARGET_MIN_BEMF_COUNTS * 2;
     min_bemf_counts_down = TARGET_MIN_BEMF_COUNTS * 2;
   }
}else{
	  min_bemf_counts_up = TARGET_MIN_BEMF_COUNTS;
	  min_bemf_counts_down = TARGET_MIN_BEMF_COUNTS;
}

       RELOAD_WATCHDOG_COUNTER();

        if (eepromBuffer.eeppack.variable_pwm == 1) {      // uses range defined by pwm frequency setting
            tim1_arr = map(commutation_interval, 96, 200, TIMER1_MAX_ARR / 2,
                TIMER1_MAX_ARR);
        }
        if (eepromBuffer.eeppack.variable_pwm == 2) {      // uses automatic range   
          if(average_interval < 250 && average_interval > 100){
            tim1_arr = average_interval * (CPU_FREQUENCY_MHZ/9);
          }
          if(average_interval < 100 && average_interval > 0){
            tim1_arr = 100 * (CPU_FREQUENCY_MHZ/9);
         }
          if((average_interval >= 250) || (average_interval == 0)){
              tim1_arr = 250 * (CPU_FREQUENCY_MHZ/9);
          } 
        }
#if !ESC_BUS_ENABLED
        if (signaltimeout > (LOOP_FREQUENCY_HZ >> 1)) { // half second timeout when armed;
            if (armed) {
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
            }
            if (signaltimeout > LOOP_FREQUENCY_HZ << 1) { // 2 second when not armed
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
            }
        }
#endif /* !ESC_BUS_ENABLED: the bus owns timeout and recovery */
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
            consumed_current += (actual_current << 16) / 360;
            tenkhzcounter = 0;
            if(brake_countdown > 0){
              brake_countdown--;
            }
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
                if ((!eepromBuffer.eeppack.bi_direction && (input > 47)) || commutation_interval > 1000) {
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
#ifdef NXP
	if (dshot_telemetry && (commutation_interval > DSHOT_PRIORITY_THRESHOLD)) {
		NVIC_SetPriority(IC_DMA_IRQ_NAME, 0);
		NVIC_SetPriority(COM_TIMER_IRQ, 1);
		NVIC_SetPriority(COMP0_IRQ, 1);
		NVIC_SetPriority(COMP1_IRQ, 1);
	} else {
		NVIC_SetPriority(IC_DMA_IRQ_NAME, 1);
		NVIC_SetPriority(COM_TIMER_IRQ, 0);
		NVIC_SetPriority(COMP0_IRQ, 0);
		NVIC_SetPriority(COMP1_IRQ, 0);
	}
#else
        /* [compat] NVIC_SetPriority 与 IC_DMA_IRQ_NAME / COM_TIMER_IRQ /
           COMPARATOR_IRQ 是 STM32 的 Cortex-M NVIC 概念。AI8051U 用
           PINIPH/PINIPL 与 IP 寄存器设置优先级，且中断向量在
           Mcu/8051u/Src/stc8051u_it.c 里静态绑定，没有运行时改优先级的
           等价操作。这里保留结构但让它在 STC 目标上不编译。 */
#if !defined(STC) && !defined(MCU_8051U)
        if (dshot_telemetry && (commutation_interval > DSHOT_PRIORITY_THRESHOLD)) {
             NVIC_SetPriority(IC_DMA_IRQ_NAME, 0);
             NVIC_SetPriority(COM_TIMER_IRQ, 1);
             NVIC_SetPriority(COMPARATOR_IRQ, 1);
         } else {
             NVIC_SetPriority(IC_DMA_IRQ_NAME, 1);
             NVIC_SetPriority(COM_TIMER_IRQ, 0);
             NVIC_SetPriority(COMPARATOR_IRQ, 0);
         }
#endif
#endif
#endif
        /* [compat] 遥测发送在 AI8051U 上未启用（ADC/UART DMA 路径被故意关闭，
           buffer 落在 0x010000+ 超出 16 位 DMA 地址寄存器）。本工程的
           kiss_telemetry.h 声明 send_telem_DMA(void)，上游调用带参数，签名不同。
           这些代码块在 STC 目标上不编译。 */
#if !defined(STC) && !defined(MCU_8051U)
        if (send_telemetry) {
#ifdef USE_SERIAL_TELEMETRY
            makeTelemPackage((int8_t)degrees_celsius, battery_voltage, actual_current,
                (uint16_t)(consumed_current >> 16), e_rpm);
            send_telem_DMA(10);
            send_telemetry = 0;
#endif
        } else if(send_esc_info_flag ) {
           makeInfoPacket();
           send_telem_DMA(49);
           send_esc_info_flag = 0;
        }
#endif
        if (PROCESS_ADC_FLAG == 1) { // for adc and telemetry set adc counter at 1khz loop rate
          ADC_DMA_Callback(); // common to all, Call ADC_DMA callback to get raw data
#ifdef NO_CURRENT_SENSE
          ADC_raw_current = 0;
#endif
#ifdef NO_VOLTAGE_SENSE
          ADC_raw_volts = 0;
#endif          
#if defined(STMICRO)
            LL_ADC_REG_StartConversion(ADC1);
#ifdef USE_ADC_1_2
          LL_ADC_REG_StartConversion(ADC2);
#endif
        #ifdef HAVE_CONVERT_TEMPERATURE
            converted_degrees = convertTemperature(ADC_raw_ntc);
        #else
            converted_degrees = __LL_ADC_CALC_TEMPERATURE(3300, ADC_raw_temp, LL_ADC_RESOLUTION_12B);
        #endif
#endif
#ifdef MCU_GDE23
            // converted_degrees = (1.43 - ADC_raw_temp * 3.3 / 4096) * 1000 / 4.3 + 25;
            converted_degrees = ((int32_t)(357.5581395348837f * (1 << 16)) - ADC_raw_temp * (int32_t)(0.18736373546511628f * (1 << 16))) >> 16;
            adc_software_trigger_enable(ADC_REGULAR_CHANNEL);
#endif
#ifdef ARTERY            
            adc_ordinary_software_trigger_enable(ADC1, TRUE);
    #ifdef USE_NTC
            converted_degrees = getNTCDegrees(ADC_raw_ntc);
    #else     
            converted_degrees = getConvertedDegrees(ADC_raw_temp);
    #endif
#endif
#ifdef NXP
            //Convert temperature data to actual temperature in degrees Celsius
            converted_degrees = computeTemperature(ADC_raw_temp[0], ADC_raw_temp[1]);
            //Start ADC conversion
            startADCConversion();
#endif
#ifdef WCH
            startADCConversion( );
            converted_degrees = getConvertedDegrees(ADC_raw_temp);
#endif
	        degrees_celsius = converted_degrees;
#ifdef NXP
            //MCXA has 16-bit ADC data
            battery_voltage = ((7 * (int32_t)battery_voltage) + (((int32_t)ADC_raw_volts * AVCC_MV / 65535 * VOLTAGE_DIVIDER) / 100)) / 8;
            smoothed_raw_current = getSmoothedCurrent();
            //Actual current is in 10mA, so 1 = 10mA
            actual_current = (((smoothed_raw_current * 3300 / 65535) - CURRENT_OFFSET) * 100) / (MILLIVOLT_PER_AMP);
#else
            /* C251 has a 16-bit int: 2592 raw * 5080 mV is 13 million and wraps,
             * which reported 0.05 V for a 25.8 V pack. Widen before multiplying. */
            battery_voltage = ((7 * (int32_t)battery_voltage) + (((int32_t)ADC_raw_volts * AVCC_MV / 4095 * VOLTAGE_DIVIDER) / 100)) >> 3;
            smoothed_raw_current = getSmoothedCurrent();
#if DIRECT_APP_RELEASE_DEFAULTS
            actual_current = ((((int32_t)smoothed_raw_current * AVCC_MV / 41) -
                               ((int32_t)release_current_offset_mv * 100))) /
                             (release_mv_per_amp ? (int32_t)release_mv_per_amp : (int32_t)MILLIVOLT_PER_AMP);
#else
            actual_current = ((((int32_t)smoothed_raw_current * AVCC_MV / 41) -
                               (CURRENT_OFFSET * 100))) / (MILLIVOLT_PER_AMP);
#endif
#endif
            if (actual_current < 0) {
                actual_current = 0;
            }
            if (eepromBuffer.eeppack.low_voltage_cut_off == 1) {  
                if (battery_voltage < (cell_count * low_cell_volt_cutoff)
#if DIRECT_APP_RELEASE_DEFAULTS
                    && (armed || LOW_VOLTAGE_CUTOFF)
#endif
                    ) {
                  low_voltage_count++;
                } else {
                  if(!LOW_VOLTAGE_CUTOFF){  // if set low cutoff has happened, require power cycle to reset
                    low_voltage_count = 0;
                  }
                }
            }
            if (eepromBuffer.eeppack.low_voltage_cut_off == 2 ){   // absolute cut off
              if (battery_voltage <  (eepromBuffer.eeppack.name.v4.absolute_voltage_cutoff * 50)) {
                low_voltage_count++;    
                } else {
                  if(!LOW_VOLTAGE_CUTOFF){
                    low_voltage_count = 0;
                  }
                }
            }
            if (low_voltage_count > (10000 - (stepper_sine * 9900))) {      // 10 second wait before cut-off for low voltage
#if DIRECT_APP_RELEASE_DEFAULTS
              if (!LOW_VOLTAGE_CUTOFF) {
                  LOW_VOLTAGE_CUTOFF = 1;
                  escbusAppInhibitOutput();
              }
#else
              LOW_VOLTAGE_CUTOFF = 1;
              input = 0;
              allOff();
              maskPhaseInterrupts();
              running = 0;
              zero_input_count = 0;
              armed = 0;
#endif
             }
           
            PROCESS_ADC_FLAG = 0;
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
        input_ready = 1;       
#endif
        stuckcounter = 0;
        if (stepper_sine == 0) {

            e_rpm = running * (600000 / e_com_time); // in tens of rpm
            k_erpm = e_rpm / 10; // ecom time is time for one electrical revolution in microseconds

            if (low_rpm_throttle_limit) { // some hardware doesn't need this, its on
                                          // by default to keep hardware / motors
                                          // protected but can slow down the response
                                          // in the very low end a little.
                duty_cycle_maximum = map(k_erpm, low_rpm_level, high_rpm_level, throttle_max_at_low_rpm,
                    throttle_max_at_high_rpm); // for more performance lower the
                                               // high_rpm_level, set to a
                                               // consvervative number in source.
            }else{
							duty_cycle_maximum = 2000;
						}

            if (degrees_celsius > eepromBuffer.eeppack.limits.temperature) {
              duty_cycle_maximum = map(degrees_celsius, eepromBuffer.eeppack.limits.temperature - 10, eepromBuffer.eeppack.limits.temperature + 10,
                throttle_max_at_high_rpm / 2, 1);
            }
            if (zero_crosses < 100 && commutation_interval > 500) {
              filter_level = 12;
            } else {
              filter_level = map(average_interval, 100, 500, 3, 12);
            }
            if (commutation_interval < 50) {
              filter_level = 2;
            }

            if (eepromBuffer.eeppack.auto_advance) {
              auto_advance_level = map(duty_cycle, 100, 2000, 13, 23);
            }

            /**************** old routine*********************/
#ifdef CUSTOM_RAMP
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
#endif
            if (INTERVAL_TIMER_COUNT() > 45000) {
              zero_throttle_brake_active = 0;   // reset zero throttle brake on back emf timeout (rotation stop)
              if(running){
                bemf_timeout_happened++;
                
                SET_TEMP_COMP_PWM(eepromBuffer.eeppack.comp_pwm);
                maskPhaseInterrupts();
                old_routine = 1;
                if (input < 48) {
                    running = 0;
                    commutation_interval = 5000;
                }
                zero_crosses = 0;
                zcfoundroutine();
              }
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
                PROCESS_ADC_FLAG = 1;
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
                    e_com_time = step_delay * 360; 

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
                running = 0;
                do_once_sinemode = 1;
                if (eepromBuffer.eeppack.brake_on_stop == 1) {
#ifndef PWM_ENABLE_BRIDGE
                    prop_brake_duty_cycle =  eepromBuffer.eeppack.drag_brake_strength * 200;
                    adjusted_duty_cycle =  tim1_arr - ((prop_brake_duty_cycle * tim1_arr) / 2000);
                    if(adjusted_duty_cycle < 100){
                      fullBrake();
                    }else{
                      proportionalBrake();
                      SET_DUTY_CYCLE_ALL(adjusted_duty_cycle);
                      prop_brake_active = 1;
                    } 
#else
                    // todo add braking for PWM /enable style bridges.
#endif
                } else if (eepromBuffer.eeppack.brake_on_stop == 2){
                  comStep(2);
                  SET_DUTY_CYCLE_ALL(DEAD_TIME + ((eepromBuffer.eeppack.name.v4.active_brake_power * tim1_arr) / 2000)* 10);
                }else{
                   SET_DUTY_CYCLE_ALL(0);
                   allOff();
                }
                e_rpm = 0;
            }

#endif // gimbal mode
        } // stepper/sine mode end

#ifdef BRUSHED_MODE
        runBrushedLoop();
#endif
#if DRONECAN_SUPPORT
	DroneCAN_update();
#endif
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
        /* 放在 1 kHz 块之后：AM32 的失步分支会把 last_duty_cycle 打回
         * min_startup_duty，本模块的占空比要在它之后重新落定，否则下一 tick
         * 的斜坡会从 200 起算，duty 永远上不去。 */
        escbusAppMotorPostTick();
#endif
    }
}

#ifdef USE_FULL_ASSERT
/**
 * @brief  Reports the name of the source file and the source line number
 *         where the assert_param error has occurred.
 * @param  file: pointer to the source file name
 * @param  line: assert_param error line source number
 * @retval None
 */
void assert_failed(uint8_t* file, uint32_t line)
{
    /* USER CODE BEGIN 6 */
    /* User can add his own implementation to report the file name and line
       number, tex: printf("Wrong parameters value: file %s on line %d\r\n", file,
       line) */
    /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */

/* [compat] 这些变量原本定义在本文件，改为 2.21 main.c 后仍需保留定义；
   类型与 Inc/*.h 的 extern 声明一致。 */
uint8_t cell_count = 0;
bool crawler_mode = 0;
uint32_t e_com_time;          /* Inc/main.h: uint32_t */
float stall_protection_adjust = 0;
uint8_t use_speed_control_loop = 0;  /* Inc/main.h: uint8_t */

/* --------------------------------------------------------------------------
 * [compat] 2.21 main.c 引用、但本平台没有对应实现的符号
 *
 * 这些不是「假装能用」的桩：每一个都注明为什么在这里是空的，以及它在
 * STM32 上做什么。如果将来有人发现某个功能需要真正实现，从这里的注释
 * 就能看出该往哪写。
 * -------------------------------------------------------------------------- */

/* 2.21 在 main.c 里定义 changeCompInput()，本工程原来在 commutate.c 里。
   接入 2.21 的 main.c 后两边都没有了，这里补回本工程的原实现。 */
/* [bisect] changeCompInput：禁用 2.21 版本，改用原版 commutate.c */
#if 1 /* [bisect] changeCompInput 用 2.21 */
void changeCompInput(void)
{
	if (rising) {
		ENABLE_FALL_INTERRUPT();
	} else {
		ENABLE_RISE_INTERRUPT();
	}
}
#endif /* [bisect] changeCompInput 用原版 commutate.c */

/* DShot 相关：本工程未启用 DShot 输入（B3 阻断项），
 * docs/DIRECTAPP_PORT_LESSONS.md 记录了原因。留空实现让链接通过，
 * 真正的 DShot 支持属于未验证功能，不得声称可用。 */
int computeDshotDMA(void) { return 0; }
int receiveDshotDma(void) { return 0; }
/* make_dshot_package(uint16_t) 被调用时带参数 */
int make_dshot_package(uint16_t value) { (void)value; return 0; }

/* STM32 HAL 的独立看门狗初始化。AI8051U 用 WDT_CONTR 寄存器，
 * 由 RELOAD_WATCHDOG_COUNTER() 维护，不需要单独的 Init。 */
int MX_IWDG_Init(void) { return 0; }
