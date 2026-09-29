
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
/*
 * main.c
 *
 * AM32 2.21 固件主逻辑 —— AI8051U (STC8051U-32Bit Series) 移植
 *
 * 上游蓝本：docs/ref/AM32/Src/main.c @ v2.21
 * 移植蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Src/main.c (AM32 2.18 C251 移植)
 *
 * 关键移植点：
 *  - 平台头文件换成 AI8051U 的 Mcu/8051u 层（adc.h / input.h / commutate.h）
 *  - 节流值唯一来源为控制串口（P1.6 RX / P1.7 TX），由 esc_control.c 注入 newinput；
 *    AM32 原生 DShot / PPM / PWM 输入通道因网表无对应引脚全部作废
 *  - 删掉 NVIC_SetPriority 中断优先级调度（AI8051U 用 C251 的 using 关键字静态分级）
 *  - C251 不支持 __attribute__((section)) / __attribute__((aligned)) / _Static_assert
 */
#include "main.h"
#include "mcu.h"
#include "adc.h"
#include "input.h"
#include "common.h"
#include "commutate.h"
#include "eeprom.h"
#include "functions.h"
#include "peripherals.h"
#include "phaseouts.h"
#include "kiss_telemetry.h"
#include "signal.h"
#include "sounds.h"
#include "stc8051u_it.h"
#include "targets.h"
#if ESC_DEBUG_CONSOLE
#include "speed_debug.h"
#endif
#include "esc_control.h"
#include "boot_led.h"
#include "esc_protocol.h"
#include <string.h>
#include "version.h"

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
// C251 是 C90，不能用指定初始化器，按 fastPID 字段顺序逐个赋值
fastPID speedPid = { 0, 10, 0, 100, 0, 0, 0, 0, 10000, 50000 };

fastPID currentPid = { 0, 400, 0, 1000, 0, 0, 0, 0, 20000, 100000 };

fastPID stallPid = { 0, 1, 0, 50, 0, 0, 0, 0, 10000, 50000 };

EEprom_t eepromBuffer;
volatile uint32_t polling_mode_changeover;
volatile uint8_t ramp_divider;
volatile uint8_t max_ramp_startup = RAMP_SPEED_STARTUP;
volatile uint8_t max_ramp_low_rpm = RAMP_SPEED_LOW_RPM;
volatile uint8_t max_ramp_high_rpm = RAMP_SPEED_HIGH_RPM;
char send_esc_info_flag;
uint32_t eeprom_address = EEPROM_START_ADD; 
uint16_t prop_brake_duty_cycle = 0;
uint16_t ledcounter = 0;
uint16_t ramp_count;
uint32_t process_time = 0;
uint32_t start_process = 0;
uint16_t one_khz_loop_counter = 0;
uint16_t target_e_com_time_high;
uint16_t target_e_com_time_low;
uint8_t crsf_input_channel = 1;
uint8_t crsf_output_PWM_channel = 2;
uint8_t telemetry_interval_ms = 30;
uint8_t temp_advance;
uint16_t motor_kv = 2000;
uint8_t dead_time_override = DEAD_TIME;
uint16_t stall_protect_target_interval = TARGET_STALL_PROTECTION_INTERVAL;
uint16_t enter_sine_angle = 180;
char do_once_sinemode = 0;
uint8_t auto_advance_level;
volatile uint8_t zero_throttle_brake_active;
volatile uint8_t temp_comp_pwm;
uint8_t brake_countdown;

//============================= Servo Settings ==============================
uint16_t servo_low_threshold = 1100; // anything below this point considered 0
uint16_t servo_high_threshold = 1900; // anything above this point considered 2000 (max)
uint16_t servo_neutral = 1500;
uint8_t servo_dead_band = 100;

//========================= Battery Cuttoff Settings ========================
char LOW_VOLTAGE_CUTOFF = 0; // Turn Low Voltage CUTOFF on or off
uint16_t low_cell_volt_cutoff = 330; // 3.3volts per cell

//=========================== END EEPROM Defaults ===========================

/* C251 无 GCC 段属性语法，固件名直接放 CODE 段即可，Esc Configurator
   只需要能在镜像里搜到该字符串。 */
const char filename[30] = FILE_NAME;

// move these to targets folder or peripherals for each mcu
uint16_t ADC_CCR = 30;
uint16_t current_angle = 90;
uint16_t desired_angle = 90;
char return_to_center = 0;
uint16_t target_e_com_time = 0;
int16_t Speed_pid_output;
char use_speed_control_loop = 0;
int32_t input_override = 0;
int16_t use_current_limit_adjust = 2000;
char use_current_limit = 0;
int32_t stall_protection_adjust = 0;
uint32_t MCU_Id = 0;
uint32_t REV_Id = 0;

uint16_t armed_timeout_count;
uint16_t reverse_speed_threshold = 1500;
#if DRONECAN_SUPPORT
uint32_t desync_happened = 0;
#else
uint8_t desync_happened = 0;
#endif
char maximum_throttle_change_ramp = 1;

char crawler_mode = 0; // no longer used //
uint16_t velocity_count = 0;
uint16_t velocity_count_threshold = 75;

char low_rpm_throttle_limit = 1;

uint16_t low_voltage_count = 0;
uint16_t telem_ms_count;

uint16_t VOLTAGE_DIVIDER = TARGET_VOLTAGE_DIVIDER; // 100k upper and 10k lower resistor in divider
uint16_t
    battery_voltage; // scale in volts * 10.  1260 is a battery voltage of 12.60
char cell_count = 0;
char brushed_direction_set = 0;

uint16_t tenkhzcounter = 0;

/* 擦除态参数页自愈是否执行过。调试台心跳帧的 flags bit6 报这个位，
   主机据此一眼看出「参数页是自己长出来的，还是本来就有内容」。
   0 = 上电时参数页已有有效内容（用户烧过合并镜像或用过配置工具）。
   1 = 上电时整页 0xFF，loadEEpromSettings() 写了出厂默认值。 */
uint8_t eeprom_seeded = 0;

int32_t consumed_current = 0;
int32_t smoothed_raw_current = 0;
int16_t actual_current = 0;

char lowkv = 0;

uint16_t min_startup_duty = 120;
uint16_t sin_mode_min_s_d = 120;
char bemf_timeout = 10;

char startup_boost = 50;
char reversing_dead_band = 1;

uint16_t low_pin_count = 0;

uint8_t max_duty_cycle_change = 2;
char fast_accel = 1;
char fast_deccel = 0;
uint16_t last_duty_cycle = 0;
uint16_t duty_cycle_setpoint = 0;
char play_tone_flag = 0;

typedef enum { GPIO_PIN_RESET = 0U,
    GPIO_PIN_SET } GPIO_PinState;

uint16_t startup_max_duty_cycle = 200;
uint16_t minimum_duty_cycle = DEAD_TIME;
uint16_t stall_protect_minimum_duty = DEAD_TIME;
char desync_check = 0;
char low_kv_filter_level = 20;

uint16_t tim1_arr = TIM1_AUTORELOAD; // current auto reset value
uint16_t TIMER1_MAX_ARR = TIM1_AUTORELOAD; // maximum auto reset register value
uint16_t duty_cycle_maximum = 2000; // restricted by temperature or low rpm throttle protect
uint16_t low_rpm_level = 20; // thousand erpm used to set range for throttle resrictions
uint16_t high_rpm_level = 70; //
uint16_t throttle_max_at_low_rpm = 400;
uint16_t throttle_max_at_high_rpm = 2000;

uint16_t commutation_intervals[6] = { 0 };
volatile uint32_t average_interval = 0;
uint32_t last_average_interval;
int e_com_time;

uint16_t ADC_smoothed_input = 0;
volatile int16_t degrees_celsius;
/*
  AI8051U 上没有可用作温度采样的通道（网表无 NTC，targets.h 也不定义
  USE_NTC），2.21 的 PROCESS_ADC_FLAG 块里也没有 STC 分支去写它。
  不初始化的话它会保持随机值：偏大则一上电就按「过温」把占空比压到
  TIMER1_MAX_ARR/2，偏小则过热保护永远不生效。这里固定成一个安全的
  常温初值，并在下方的 ADC 块里补上明确的注释。
*/
int16_t converted_degrees = 25;
uint8_t temperature_offset;
#ifdef NXP	// raw temperature uses two 16-bit values
uint16_t ADC_raw_temp[2] = {0};
#else
uint16_t ADC_raw_temp;
#endif
uint16_t ADC_raw_volts;
uint16_t ADC_raw_current;
uint16_t ADC_raw_input;
uint16_t ADC_raw_ntc;
uint8_t PROCESS_ADC_FLAG = 0;
volatile char send_telemetry = 0;
char telemetry_done = 0;
char prop_brake_active = 0;

char old_routine = 1;
uint16_t adjusted_input = 0;

#define TEMP30_CAL_VALUE ((uint16_t*)((uint32_t)0x1FFFF7B8))
#define TEMP110_CAL_VALUE ((uint16_t*)((uint32_t)0x1FFFF7C2))

uint16_t smoothedcurrent = 0;
const uint8_t numReadings = 50; // the readings from the analog input
uint8_t readIndex = 0; // the index of the current reading
uint32_t total = 0;
uint16_t readings[50];

uint8_t bemf_timeout_happened = 0;
/* 上游 1 基的 5 = B-C，0 基对应 comStepTable[4] = BC */
uint8_t changeover_step = 4;
uint8_t filter_level = 5;
uint8_t running = 0;
uint16_t advance = 0;
uint8_t advancedivisor = 6;
volatile char rising = 1;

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

// int sin_divider = 2;
int16_t phase_A_position;
int16_t phase_B_position;
int16_t phase_C_position;
uint16_t step_delay = 100;
char stepper_sine = 0;
char forward = 1;
uint16_t gate_drive_offset = DEAD_TIME;

uint8_t stuckcounter = 0;
uint16_t k_erpm;
uint16_t e_rpm; // electrical revolution /100 so,  123 is 12300 erpm

uint16_t adjusted_duty_cycle;

uint8_t bad_count = 0;
uint8_t bad_count_threshold = CPU_FREQUENCY_MHZ / 24;
uint8_t dshotcommand;
uint16_t armed_count_threshold = 1000;

volatile char armed = 0;
uint16_t zero_input_count = 0;

uint16_t input = 0;
volatile uint16_t newinput = 0;
volatile char inputSet = 0;
char dshot = 0;
volatile char servoPwm = 0;
volatile uint32_t zero_crosses;

volatile uint8_t zcfound = 0;

volatile uint8_t bemfcounter;
uint8_t min_bemf_counts_up = TARGET_MIN_BEMF_COUNTS;
uint8_t min_bemf_counts_down = TARGET_MIN_BEMF_COUNTS;

volatile uint16_t lastzctime;
volatile uint16_t thiszctime;

volatile uint16_t duty_cycle = 0;
/* 0 基：与 Mcu/8051u/Src/commutate.c 的 comStepTable[0..5] 对齐，
   对应上游 comStep(1..6) 的 port_step = up_step - 1 */
char step = 0;
volatile uint32_t commutation_interval = 12500;
volatile uint16_t waitTime = 0;
uint16_t signaltimeout = 0;

#if defined(NEED_INPUT_READY) || defined(NXP)
volatile char input_ready = 0;
#endif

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

/*
  检测参数页是否处于擦除态（整页 0xFF）。

  纯 APP 架构下没有 bootloader，STC-ISP 只烧 app hex，0xFFF800 这页就是
  擦除态。判据取「整页全 0xFF」而不是只看 eeprom_version：版本字段在旧版
  固件里可能被写成 0x30 之类的字符（见下面 brake_on_zero_throttle 的注释），
  只看版本会漏判；而整页全 0xFF 是擦除态的充要特征。

  ⚠ 必须逐字节比满 192 字节，**不能抽样**。抽样（比如只比头尾各若干字节）
  会把「中段有有效参数、其余仍是擦除态」这种页误判成擦除态，于是
  eeprom_seed_factory_defaults() 把用户参数整页覆盖掉。Esc Configurator
  之类按需写部分字段的工具就会造出这种页。192 次比较在 40MHz 上不到
  10µs，而误覆盖参数是不可逆的，代价不对等。

  ⚠ 若日后要改判据，务必同时更新 tools/make-app-image.py 的
  firmware_page_is_erased()，两边必须一致。
*/
static bool eeprom_page_is_erased(void)
{
    uint8_t i;
    /*
      局部变量不能用 bool：app/Inc/nstdbool.h 里是 `typedef bit bool`，
      而 C251 报 error C63: 'bit' illegal in reentrant function。
      返回类型用 bool 没问题，只有局部存储受限，所以这里用 uint8_t。
    */
    uint8_t erased = 1;

    for (i = 0; i < sizeof(eepromBuffer.buffer); i++) {
        if (eepromBuffer.buffer[i] != 0xFF) {
            erased = 0;
        }
    }
    return erased;
}

/*
  擦除态参数页的自愈：填入出厂默认值并存回。

  只写「会被 loadEEpromSettings() 的范围改写覆盖」或「会导致除零」的字段，
  其余保持 0xFF 继续走固件既有分支 —— 免得同一套默认值在两处各写一遍。
  依据见 app/Inc/targets.h 的「出厂参数」注释。

  ⚠ 看门狗：save_flash_nolib() 要先擦 512 字节整页，耗时几毫秒，而
  IWDG_Init 的超时只有约 9.8ms（WDT_CONTR 预分频 5）。擦到一半被复位会
  留下全 0xFF 的参数页，下次启动又进这里，形成死循环。所以这里照
  speed_debug.c 的 cmd_addr() 同样做法：临时关看门狗，写完恢复并清计数。
*/
static void eeprom_seed_factory_defaults(void)
{
    uint8_t saved_wdt;

    eepromBuffer.eeppack.eeprom_version = FACTORY_EEPROM_VERSION;
    eepromBuffer.eeppack.version.major = VERSION_MAJOR;
    eepromBuffer.eeppack.version.minor = VERSION_MINOR;
    eepromBuffer.eeppack.input_type = FACTORY_INPUT_TYPE;
    eepromBuffer.eeppack.motor_poles = FACTORY_MOTOR_POLES;
    eepromBuffer.eeppack.motor_kv = FACTORY_MOTOR_KV;
    eepromBuffer.eeppack.pwm_frequency = FACTORY_PWM_FREQUENCY;
    eepromBuffer.eeppack.limits.temperature = FACTORY_LIMITS_TEMPERATURE;

    saved_wdt = WDT_CONTR;
    EN_WDT = 0;
    save_flash_nolib(eepromBuffer.buffer, sizeof(eepromBuffer.buffer), eeprom_address);
    WDT_CONTR = saved_wdt;
    RELOAD_WATCHDOG_COUNTER();
}

void loadEEpromSettings()
{
    uint8_t rpm_level_div = 0;
    read_flash_bin(eepromBuffer.buffer, eeprom_address, sizeof(eepromBuffer.buffer));
    if (eeprom_page_is_erased()) {
        eeprom_seed_factory_defaults();
        eeprom_seeded = 1;
    }
    if(eepromBuffer.eeppack.eeprom_version < 3){ // eeprom versions less than 3 had a firmware name string in these bytes 
      eepromBuffer.eeppack.max_ramp = 160;    // 0.1% per ms to 25% per ms 
      eepromBuffer.eeppack.minimum_duty_cycle = 1; // 0.2% to 51 percent
      eepromBuffer.eeppack.disable_stick_calibration = 0; // 
      eepromBuffer.eeppack.absolute_voltage_cutoff = 10;  // voltage level 1 to 100 in 0.5v increments
      eepromBuffer.eeppack.current_P = 100; // 0-255
      eepromBuffer.eeppack.current_I = 0; // 0-255
      eepromBuffer.eeppack.current_D = 100; // 0-255
      eepromBuffer.eeppack.active_brake_power = 0; // 1-5 percent duty cycle
      eepromBuffer.eeppack.brake_on_zero_throttle = 0;
      eepromBuffer.eeppack.reserved_eeprom_3[0] = 0; //14-16  for crsf input
      eepromBuffer.eeppack.reserved_eeprom_3[1] = 0;
      eepromBuffer.eeppack.reserved_eeprom_3[2] = 0;
    }
    if(eepromBuffer.eeppack.brake_on_zero_throttle > 9){ // byte 13 held a firmware name character (0x30 or similar) before eeprom version 4
      eepromBuffer.eeppack.brake_on_zero_throttle = 0;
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
      TIMER1_MAX_ARR =   (uint16_t)(TIM1_AUTORELOAD * 400UL / divider);
      SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
    } else {
      tim1_arr = TIM1_AUTORELOAD;
      SET_AUTO_RELOAD_PWM(tim1_arr);
    }
    if(eepromBuffer.eeppack.minimum_duty_cycle < 51 && eepromBuffer.eeppack.minimum_duty_cycle > 0){
    minimum_duty_cycle = eepromBuffer.eeppack.minimum_duty_cycle * 10;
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
    {
    	uint8_t submodule;
    	for (submodule = 0; submodule <= 2; submodule++) {
    		FLEXPWM0->SM[submodule].DTCNT0 = PWM_DTCNT0_DTCNT0(dead_time_override);	//PWMA deadtime
    		FLEXPWM0->SM[submodule].DTCNT1 = PWM_DTCNT1_DTCNT1(dead_time_override);	//PWMB deadtime
    	}
    }
#endif
#ifdef WCH
            TIM1->BDTR |= dead_time_override;
#endif
#ifdef STC
            /* AI8051U 的 PWMA_DTR 是纯死区数值寄存器（不像 ARM 的 BDTR
               低 8 位是值、其余位是标志），用 |= 会把位模式叠成别的数值 */
            PWMA_DTR = dead_time_override;
#endif
        }
        if (eepromBuffer.eeppack.limits.temperature < 70 || eepromBuffer.eeppack.limits.temperature > 140) {
            eepromBuffer.eeppack.limits.temperature = 255;
        }

        if (eepromBuffer.eeppack.limits.current > 0 && eepromBuffer.eeppack.limits.current <= 100) {
            use_current_limit = 1;
        }
        
        currentPid.Kp = eepromBuffer.eeppack.current_P*2;
        currentPid.Ki = eepromBuffer.eeppack.current_I;
        currentPid.Kd = eepromBuffer.eeppack.current_D*2;
        
        if (eepromBuffer.eeppack.sine_mode_power == 0 || eepromBuffer.eeppack.sine_mode_power > 10) {
            eepromBuffer.eeppack.sine_mode_power = 5;
        }

        // unsinged int cant be less than 0
        if (eepromBuffer.eeppack.input_type < 10) {
            switch (eepromBuffer.eeppack.input_type) {
            case AUTO_IN:
                dshot = 0;
                servoPwm = 0;
                break;
            case DSHOT_IN:
                dshot = 1;
                break;
            case SERVO_IN:
                servoPwm = 1;
                break;
            case SERIAL_IN:
                break;
            case EDTARM_IN:
                dshot = 1;
                break;
            };
        } else {
            dshot = 0;
            servoPwm = 0;
        }
        
        if(eepromBuffer.eeppack.max_ramp < 10){
          ramp_divider = 9;
          max_ramp_startup = eepromBuffer.eeppack.max_ramp;
          max_ramp_low_rpm = eepromBuffer.eeppack.max_ramp;
          max_ramp_high_rpm = eepromBuffer.eeppack.max_ramp;
        }else{
          ramp_divider = 0;
          if((eepromBuffer.eeppack.max_ramp / 10) < max_ramp_startup){
            max_ramp_startup = eepromBuffer.eeppack.max_ramp / 10;
          }
          if((eepromBuffer.eeppack.max_ramp / 10) < max_ramp_low_rpm){
            max_ramp_low_rpm = eepromBuffer.eeppack.max_ramp / 10;
          }
          if((eepromBuffer.eeppack.max_ramp / 10) < max_ramp_high_rpm){
            max_ramp_high_rpm = eepromBuffer.eeppack.max_ramp / 10;
          }
        }
        
        if (motor_kv < 300) {
            low_rpm_throttle_limit = 0;
        }
        // guard divisions for an erased eeprom (motor_poles 0 or 0xff):
        // hardware division by zero is UB in C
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
      polling_mode_changeover = POLLING_MODE_THRESHOLD / 2;
    }else{
      polling_mode_changeover = POLLING_MODE_THRESHOLD;
    }
    temp_comp_pwm = eepromBuffer.eeppack.comp_pwm;
}

void saveEEpromSettings()
{
    save_flash_nolib(eepromBuffer.buffer, sizeof(eepromBuffer.buffer), eeprom_address);
}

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


/* getBemfState() —— AI8051U 实现在 Mcu/8051u/Src/commutate.c */

/* commutate() —— AI8051U 实现在 Mcu/8051u/Src/commutate.c */
/*
 * @brief 	Called by the COM_TIMER interrupt handler after the set wait time
 * 			This computes how much to advance in a commutation step.
 * 			This disables the COM_TIMER interrupt.
 * 			Then it enables the comparator to generate its interrupt.
 */

/* PeriodElapsedCallback() —— AI8051U 实现在 Mcu/8051u/Src/commutate.c */
/*
 * @brief 	Called by the comparator interrupt handler.
 * 			Disables the comparator interrupt.
 * 			Enables the COM_TIMER and sets it to generate an interrupt after the wait time.
 */

/* interruptRoutine() —— AI8051U 实现在 Mcu/8051u/Src/commutate.c */
void startMotor()
{
    if (running == 0) {
        commutate();
        commutation_interval = 10000;
        SET_INTERVAL_TIMER_COUNT(5000);
        running = 1;
    }
    enableCompInterrupts();
}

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

                phase_A_position = (step * 60) + enter_sine_angle;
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

void tenKhzRoutine()
{ // 20khz as of 2.00 to be renamed
	uint8_t i;

	/*
	  串口广播协议的时间基与栅极安全门控。esc_control_tick() 内部按
	  LOOP_FREQUENCY_HZ/1000 分频出毫秒计数，并在故障时拉低 DRIVER_ENABLE。
	  漏掉这个调用点 → milliseconds 恒为 0 → ESC_CMD_ARM 永不满足（电机不转）
	  且租约永不超时（拔线后保持节流继续转）。
	*/
	esc_control_tick();

    duty_cycle = duty_cycle_setpoint;
    tenkhzcounter++;
    ledcounter++;
    ramp_count++;
    one_khz_loop_counter++;
    if (!armed) {
        if (cell_count == 0) {
            if (inputSet) {
                if (adjusted_input == 0) {
                    armed_timeout_count++;
                    if (armed_timeout_count > LOOP_FREQUENCY_HZ) { // one second
                        if (zero_input_count > 30) {
                            armed = 1;
#ifdef USE_LED_STRIP
                            //	send_LED_RGB(0,0,0);
                            delayMicros(1000);
                            send_LED_RGB(0, 255, 0);
#endif
#ifdef USE_RGB_LED
                            setIndividualRGBLed(0,1,0);
#endif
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
                if (stall_protection_adjust > 150UL * 10000UL) {
                    stall_protection_adjust = 150UL * 10000UL;
                }
                if (stall_protection_adjust <= 0) {
                    stall_protection_adjust = 0;
                }
            }
            if (use_speed_control_loop && running) {
                input_override += doPidCalculations(&speedPid, e_com_time, target_e_com_time);
                if (input_override > 2047UL * 10000UL) {
                    input_override = 2047UL * 10000UL;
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
            temp_comp_pwm = eepromBuffer.eeppack.comp_pwm;
          }else{
            adjusted_duty_cycle = ((int32_t)(duty_cycle * tim1_arr) / 2000) + 1;
        }
        } else {
          if(running && input < 47){ // brake on zero throttle behavior while motor is still rotating
            if(eepromBuffer.eeppack.brake_on_zero_throttle == 1){   // coast on 0 throttle
              temp_comp_pwm = 0;                            // tracks rpm until stopped 
              zero_throttle_brake_active = 1;
            }
              if(eepromBuffer.eeppack.brake_on_zero_throttle == 2){   // motor brake on 0 throttle    
              temp_comp_pwm = 1;                             // tracks rpm until stopped
              zero_throttle_brake_active = 1;
            }
              if((eepromBuffer.eeppack.brake_on_zero_throttle > 2) && (eepromBuffer.eeppack.brake_on_zero_throttle < 10)){   // brake on 0 throttle after 2 + x seconds
              if(zero_throttle_brake_active == 0){
                brake_countdown = eepromBuffer.eeppack.brake_on_zero_throttle - 2;  // brake countdown decremented in 10khz routine
                tenkhzcounter = 10000; 
              }
              if((brake_countdown == 0) && (zero_throttle_brake_active == 1)){
                zero_crosses = 0;                          // after countdown forces the brake on stop behavior 
                running = 0;                               // stops tracking rpm
              }
              zero_throttle_brake_active = 1;
              }
              adjusted_duty_cycle = ((int32_t)(duty_cycle * tim1_arr) / 2000);
          } else{  // input less than 47 and not running, normal brake on stop behavior
            if (prop_brake_active) {
              adjusted_duty_cycle =  tim1_arr - ((int32_t)(prop_brake_duty_cycle * tim1_arr) / 2000);
            } else {
              if((eepromBuffer.eeppack.brake_on_stop == 2) && armed){  // require arming for active brake
                comStep(2);
                adjusted_duty_cycle = DEAD_TIME + ((int32_t)(eepromBuffer.eeppack.active_brake_power * tim1_arr) / 2000)* 10;
            }else{
                adjusted_duty_cycle = ((int32_t)(duty_cycle * tim1_arr) / 2000);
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

void advanceincrement()
{
    if (!forward) {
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


/* zcfoundroutine() —— AI8051U 实现在 Mcu/8051u/Src/commutate.c */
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
                                                  CURRENT_LIMIT * 100)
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


int main(void)
{

#ifdef NXP
    initCorePeripherals();
    loadEEpromSettings();
    enableCorePeripherals();
    initAfterJump();
#else
#if ESC_LIVENESS
    /* 活性探针。不返回。

       ⚠⚠ 这三行是厂商例程的第一行，缺了它这个探针就测不出任何东西。
         EAXFR=1 是「允许访问扩展特殊寄存器 XFR」的开关，而 gpio_mode_set()
         写的 P3M0 / P3M1 / P3SR 全部位于 0x7EFE..（XFR 空间）。
         EAXFR=0 时这些写被硬件直接丢弃，**函数返回成功但引脚纹丝不动** ——
         不报错、不告警、示波器上什么都没有。
         厂商例程（手册 2.x「让 LED 灯闪烁」）第一件事就是 EAXFR = 1，
         所以它能驱动任何引脚；我们的 initAfterJump() 里也有 P_SW2 = 0x80
         （EAXFR 就是 P_SW2^7），但那条路排在 initAfterJump() 里，
         而这个探针必须排在 initAfterJump() 之前才能隔离启动链。
         两个要求第一次撞在一起，只能在这里显式开一次。

       这也解释了为什么之前 P3.0/P3.1/P4.1 全都恒定而厂商例程正常：
         不是固件没跑，是跑了但引脚配置全部没写进去。
    */
    EAXFR = 1;
    CKCON = 0x00;
    WTST = 0;
#if ESC_VENDORMAIN
    /* 二分档：工程是本工程的（同样的 C251 选项、同样的链接模板、同样的一堆
       源文件和 EDATA），但 main() 换成厂商例程那份最小实现。
       跑起来了  ->  问题在本工程 main() 的函数体（huge function / XDATA /
                    32 位构造）；
       还是不动  ->  问题在工程级的东西（启动码的段清零、.lnp 里的残留目标
                    文件、EDATA 布局），与 main() 无关。 */
    {
        unsigned long edata i;
        P0M0 = 0x00; P0M1 = 0x00;
        P1M0 = 0x00; P1M1 = 0x00;
        P2M0 = 0x00; P2M1 = 0x00;
        P3M0 = 0x00; P3M1 = 0x00;
        P4M0 = 0x00; P4M1 = 0x00;
        P5M0 = 0x00; P5M1 = 0x00;
        P6M0 = 0x00; P6M1 = 0x00;
        P7M0 = 0x00; P7M1 = 0x00;
        P3M0 |= 0x03;
        P4M0 |= 0x02;
        while (1) {
            P31 = ~P31;
            P30 = ~P30;
            P41 = ~P41;
            _nop_(); _nop_();
            i = 4999998UL;
            while (i) i--;
        }
    }
#else
    liveness_probe();
#endif
#endif
    initAfterJump();
#if ESC_BOOT_LED
    boot_led_init();
    boot_led_flash(1);       /* S1: 已进 main()，马上就能看见 LED 动 */
#endif
    initCorePeripherals();
#if ESC_BOOT_LED
    /* 必须再抢一次。initCorePeripherals() 里的 CMP_Init() 会写
       CMPEN=CMPOE=1 和 CMPO_S=1，把引脚从 GPIO 手里收回去给比较器 ——
       上面那次 boot_led_init() 的 CMPOE=0 / CMPO_S=0 被整个冲掉了。
       这是个顺序陷阱：抢引脚的动作一定要放在「最后碰这个引脚的那段代码」之后。
       只抢一次的话 LED 永远不闪，而代码看起来完全正确。 */
    boot_led_init();
    boot_led_flash(2);       /* S2: 外设 + 时钟就绪 */
#endif
#if ESC_DEBUG_CONSOLE
    speed_debug_stage(2);
#endif
    loadEEpromSettings();
#if ESC_BOOT_LED
    boot_led_flash(3);       /* S3: 参数页自愈完成 */
#endif
#if ESC_DEBUG_CONSOLE
    speed_debug_stage(3);
#endif
#endif

    if (VERSION_MAJOR != eepromBuffer.eeppack.version.major || VERSION_MINOR != eepromBuffer.eeppack.version.minor || EEPROM_VERSION > eepromBuffer.eeppack.eeprom_version) {
        eepromBuffer.eeppack.version.major = VERSION_MAJOR;
        eepromBuffer.eeppack.version.minor = VERSION_MINOR;
        eepromBuffer.eeppack.eeprom_version = EEPROM_VERSION;
        saveEEpromSettings();
    }
#if ESC_BOOT_LED
    boot_led_flash(4);       /* S4: 版本已回写 EEPROM */
#endif
#if ESC_DEBUG_CONSOLE
    speed_debug_stage(4);
#endif
    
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
        eepromBuffer.eeppack.brake_on_zero_throttle = 0;
        eepromBuffer.eeppack.comp_pwm = 0;
        temp_comp_pwm = 0;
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
#ifdef USE_LED_STRIP
    send_LED_RGB(125, 0, 0);
#endif
#ifdef USE_RGB_LED
     setIndividualRGBLed(1,0,0);
#endif

#ifdef USE_CRSF_INPUT
    inputSet = 1;
    playStartupTune();
    IWDG_Init();
    RELOAD_WATCHDOG_COUNTER();
#else
#if defined(FIXED_DUTY_MODE) || defined(FIXED_SPEED_MODE)
    IWDG_Init();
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
 #else
    playStartupTune();
	#endif
#endif
    zero_input_count = 0;
    IWDG_Init();
    RELOAD_WATCHDOG_COUNTER();
#ifdef GIMBAL_MODE
    eepromBuffer.eeppack.bi_direction = 1;
    eepromBuffer.eeppack.use_sine_start = 1;
#endif

#if ESC_DEBUG_CONSOLE
    speed_debug_init();
#endif

    /* 节流值唯一来源为控制串口：初始化广播协议解析器并置 inputSet，
       之后每轮主循环由 esc_control_poll() 解析帧并写入 newinput。 */
    esc_control_init();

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
    /* 网表无信号输入引脚，无需配置输入上下拉 */

#ifdef USE_STARTUP_BOOST
  min_startup_duty = min_startup_duty + 200 + ((eepromBuffer.eeppack.pwm_frequency * 100)/24);
  minimum_duty_cycle = minimum_duty_cycle + 50 + ((eepromBuffer.eeppack.pwm_frequency * 50 )/24);
  startup_max_duty_cycle = startup_max_duty_cycle + 400;
#endif

    while (1) {
        {
            /* 阶段指示只跑一次，之后交给主循环里的心跳。
               LED 和串口信标用同一个 flag 保持：两者要么都开要么都关，
               分开控制没意义 —— 目的是同一个：定位卡在哪一步。 */
            static uint8_t dbg_stage5_sent = 1;
            if (dbg_stage5_sent) {
                dbg_stage5_sent = 0;
#if ESC_BOOT_LED
                boot_led_flash(5);   /* S5: 进入主循环 */
#endif
#if ESC_DEBUG_CONSOLE
                speed_debug_stage(5);
#endif
            }
        }
#if ESC_BOOT_LED
        /* 存活心跳：1Hz 慢闪。走到这里说明 S1-S5 全过了、主循环在转。
           「停在哪一次闪」= 死在那一关；「1Hz 慢闪」= 完全活着。
           亮 250ms 只阻塞 250ms/秒，带电机时会吃掉换相裕量，
           所以正式跑之前必须在 Define 里把 ESC_BOOT_LED 关掉。 */
        {
            static uint16_t led_ticks;
            led_ticks++;
            if (led_ticks >= (LOOP_FREQUENCY_HZ / 2)) {
                led_ticks = 0;
                boot_led_heartbeat();
            }
        }
#endif
e_com_time = ((commutation_intervals[0] + commutation_intervals[1] + commutation_intervals[2] + commutation_intervals[3] + commutation_intervals[4] + commutation_intervals[5]) + 4) >> 1; // COMMUTATION INTERVAL IS 0.5US INCREMENTS 

#if defined(FIXED_DUTY_MODE) || defined(FIXED_SPEED_MODE)
        setInput();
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
#if ESC_DEBUG_CONSOLE
        speed_debug_poll();
#endif

        /* 串口广播节流：解析控制帧 → newinput / armed / 功率级使能 */
        esc_control_poll();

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
        if (signaltimeout > (LOOP_FREQUENCY_HZ >> 1)) { // half second timeout when armed;
            if (armed) {
                allOff();
                armed = 0;
                input = 0;
                inputSet = 0;
                zero_input_count = 0;
                SET_DUTY_CYCLE_ALL(0);
                resetInputCaptureTimer();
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
                NVIC_SystemReset();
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
        /* AI8051U 的中断优先级由 C251 的 using 关键字在编译期静态分级，
           没有 NVIC_SetPriority 运行时接口，此处不做事先调度。
           分级：比较器 using(2) > 换相定时器 T0 using(1) > 其余默认。 */
#endif
        /* 目标无独立遥测通道：控制串口被 esc_control.c 的广播协议独占，
           AM32 的 KISS 串口遥测与 ESC 信息包在本移植上不启用。 */
        send_telemetry = 0;
        send_esc_info_flag = 0;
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
            converted_degrees = __LL_ADC_CALC_TEMPERATURE(3300, ADC_raw_temp, LL_ADC_RESOLUTION_12B);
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
            /* 本目标无温度采样源，converted_degrees 保持上面设的常温初值：
               过温保护实际不生效（见 common.h 的说明），要真做保护得先加 NTC 通道。*/
            degrees_celsius = converted_degrees;
#ifdef NXP
            //MCXA has 16-bit ADC data
            battery_voltage = ((7 * battery_voltage) + ((ADC_raw_volts * 3300 / 65535 * VOLTAGE_DIVIDER) / 100)) / 8;
            smoothed_raw_current = getSmoothedCurrent();
            //Actual current is in 10mA, so 1 = 10mA
            actual_current = (((smoothed_raw_current * 3300 / 65535) - CURRENT_OFFSET) * 100) / (MILLIVOLT_PER_AMP);
#else
            battery_voltage = (uint16_t)(((7UL * battery_voltage) + ((ADC_raw_volts * 3300UL / 4095UL * VOLTAGE_DIVIDER) / 100)) >> 3);
            smoothed_raw_current = getSmoothedCurrent();
            actual_current = ((smoothed_raw_current * 3300 / 41) - (CURRENT_OFFSET * 100)) / (MILLIVOLT_PER_AMP);
#endif
            if (actual_current < 0) {
                actual_current = 0;
            }
            if (eepromBuffer.eeppack.low_voltage_cut_off == 1) {  
                if (battery_voltage < (cell_count * low_cell_volt_cutoff)) {
                  low_voltage_count++;
                } else {
                  if(!LOW_VOLTAGE_CUTOFF){  // if set low cutoff has happened, require power cycle to reset
                    low_voltage_count = 0;
                  }
                }
            }
            if (eepromBuffer.eeppack.low_voltage_cut_off == 2 ){   // absolute cut off
              if (battery_voltage <  (eepromBuffer.eeppack.absolute_voltage_cutoff * 50)) {
                low_voltage_count++;    
                } else {
                  if(!LOW_VOLTAGE_CUTOFF){
                    low_voltage_count = 0;
                  }
                }
            }
            if (low_voltage_count > (10000 - (stepper_sine * 9900))) {      // 10 second wait before cut-off for low voltage
              LOW_VOLTAGE_CUTOFF = 1;
              input = 0;
              allOff();
              maskPhaseInterrupts();
              running = 0;
              zero_input_count = 0;
              armed = 0;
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
                
                temp_comp_pwm = eepromBuffer.eeppack.comp_pwm;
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
                    adjusted_duty_cycle =  tim1_arr - ((int32_t)(prop_brake_duty_cycle * tim1_arr) / 2000);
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
                  SET_DUTY_CYCLE_ALL(DEAD_TIME + ((int32_t)(eepromBuffer.eeppack.active_brake_power * tim1_arr) / 2000)* 10);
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
