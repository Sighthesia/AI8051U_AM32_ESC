/*
 * main.c —— AM32 2.21 移植到 AI8051U-34K64（双路 BLDC 电调）
 *
 * 上游蓝本：docs/ref/AM32/Src/main.c（2.21，2424 行）
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Src/main.c
 * 实现设计：.specs/2026-09-30-am32-ai8051u-design.md
 * 归属：代理 B（AM32 源移植层）。
 *
 * ==================================================================== *
 * 移植纪律（设计书 §5.1 / 契约 C-01）
 * ==================================================================== *
 *
 * 电机控制函数体**逐字保留**：
 *   doPidCalculations  getSmoothedCurrent  getBemfState  commutate
 *   PeriodElapsedCallback  interruptRoutine  startMotor  setInput
 *   tenKhzRoutine  processDshot  advanceincrement  zcfoundroutine
 *   functions.c 的 map / getAbsDif
 * 允许的改动只有三类，每一处在原地都有一行注释说明：
 *   (A) 寄存器名 / HAL 调用名（TIM1->CCR1 → SET_DUTY_CYCLE_ALL 等）
 *   (B) 类型宽度（C251 的 int = 16 位，上游的 int 是 32 位）
 *   (C) 延时实现
 * 改 PID 增益、改换相时序、改状态机判据、改符号方向 —— 一律没有。
 *
 * ==================================================================== *
 * 删除的内容（设计书 §5.3）
 * ==================================================================== *
 *   · DroneCAN 全部（#if DRONECAN_SUPPORT / Src/DroneCAN/）
 *   · checkDeviceInfo() / devinfo 页 / 复位进 bootloader（契约 C-02）
 *   · main() 里的「版本回写 + saveEEpromSettings()」刷机流程
 *   · WS2812 / RGB LED / 刷子无刷切换 / 越野模式（crawler_mode）
 *   · BRUSHED_MODE（runBrushedLoop）与 GIMBAL_MODE
 *   · CRSF 输入
 *   · dshot.c 的全部实质内容（网表无 DShot 输入脚，见 dshot.h）
 *
 * ==================================================================== *
 * 按硬件改造的 7 处（设计书 §5.2，每处原地有注释）
 * ==================================================================== *
 */
#include "main.h"        /* app/Mcu/8051u/Inc/main.h */
#include "targets.h"
#include "adc.h"
#include "commutate.h"
#include "input.h"
#include "peripherals.h"
#include "phaseouts.h"
#include "uart.h"
#include "nstdint.h"

/* 上游用 `#if defined(NEED_INPUT_READY) || defined(NXP)` 门控 input_ready，
 * 那是「DShot 中断准备好了就调 processDshot()」的机制。
 * 本板节流来自串口解析器，同样需要「解析器说一声 → 主循环去跑 setInput()」，
 * 所以这里无条件打开。必须在 include common.h 之前，否则那边的守卫看不到。 */
#define NEED_INPUT_READY 1

/* 节流来源 = 控制串口。走上游自带的 USE_ADC_INPUT 路线（设计书 §5.2.6）：
 * main() 置 inputSet = 1，main() 主循环调 escSerialPoll()，
 * 解析器写 newinput 并置 input_ready，再由 processDshot() → setInput() 消费。
 * ⚠ targets.h 不是本层的文件，所以 USE_ADC_INPUT 在这里定义而不是 targets.h。 */
#define USE_ADC_INPUT 1

#include "dshot.h"
#include "eeprom.h"
#include "functions.h"
#include "kiss_telemetry.h"
#include "signal.h"
#include "sounds.h"
#include "version.h"
#include "common.h"   /* 必须最后：里面有对 TIMER1_MAX_ARR / VOLTAGE_DIVIDER 的 #undef */
#include "runtime_config.h"
#include "motor_test.h"
#include "uart_bringup.h"
#if ESC_DEBUG_UART_ENABLE
#include "debug_uart.h"
#endif

void zcfoundroutine(void);

/* app/Src/esc_serial.c 提供的 KISS FC→ESC 帧解析器（设计书 §5b） */
extern void escSerialPoll(void);
extern void escSerialBootReport(void);

/* ------------------------------------------------------------------ *
 * 启动轨迹（ESC_BOOT_TRACE）—— **2026-10-04：改成记进 RAM，不再发串口**
 *
 * 用途不变：实测「只输出一次启动信息、LED 常亮、没有每秒信标」说明主循环
 * 根本没在转，即固件卡在启动序列某处。轨迹字符一次定位到步骤：
 * 停在 5 → escSerialBootReport()；停在 7 → playStartupTune()。
 *
 * ⚠ 以前是每步吐一个单字符**直接上总线**。CN3 上两颗 MCU 的 TX 经 BAT54
 *   二极管或，两颗同时吐就叠加成乱码，主机连「卡在哪一步」都读不出来。
 *   现在记进 RAM，主机用 `@1 status` 的 `trace=` 字段或 `@1 report` 来问。
 *
 * ⚠⚠ 为什么这个数组也**不是普通全局变量**：与上面的 esc_reset_diag_t
 *   同理 —— C251 的 START251.A51 在每次启动时把 EDATA/XDATA/HDATA 全清一遍，
 *   而软复位之后**上一次**的轨迹正是我们要看的东西。所以同样用绝对地址。
 *   ⚠ 两条记录区刻意分开（0x7000 / 0x7040），互不覆盖。
 *
 * `esc_boot_trace_len` 用递增计数而不是「找末尾的 '\0'」：上电时这块 RAM
 * 是随机的，靠 '\0' 判断会读到垃圾长度。
 * ------------------------------------------------------------------ */
#define ESC_BOOT_TRACE_ADDR   0x7040UL
#define ESC_BOOT_TRACE_MAGIC  0x5AU
#define ESC_BOOT_TRACE_MAX    8U      /* '2'..'8' 七个步，留一位余量 */

/* ⚠ 宏名刻意**不叫** ESC_BOOT_TRACE —— targets.h 里那个名字已经是「开关」
 *   （0/1），重定义会报 `warning C317: attempt to redefine macro`。 */
#define ESC_BOOT_TRACE_BUF    ((char xdata *)ESC_BOOT_TRACE_ADDR)
#define ESC_BOOT_TRACE_MAGIC_P  ((uint8_t xdata *)ESC_BOOT_TRACE_ADDR)
#define ESC_BOOT_TRACE_LEN    (*((uint8_t xdata *)(ESC_BOOT_TRACE_ADDR + 32U)))

/* ⚠⚠ C251 **不允许对指针 cast 的结果直接取下标**：
 *   `((char xdata *)0x7040)[i] = c;` 报 `error C71: subscript requires
 *   array or non-void pointer type`。必须先落进一个**指针变量**再用下标。
 *   （试过 `char xdata p[]` 之类的写法，C251 同样不接受。）
 *   这是本文件里所有对绝对地址区下标访问都必须遵守的写法。 */
void escBootTraceMark(uint8_t step)
{
    char xdata *trace = ESC_BOOT_TRACE_BUF;

    if (ESC_BOOT_TRACE_LEN == 0U || ESC_BOOT_TRACE_LEN > ESC_BOOT_TRACE_MAX) {
        /* 长度非法 = 上电时的随机数（本次上电还没记过任何一步），
         * 或者已经记满。两种情况都从 0 重新开始。 */
        ESC_BOOT_TRACE_LEN = 0U;
        *ESC_BOOT_TRACE_MAGIC_P = ESC_BOOT_TRACE_MAGIC;
    }
    if (ESC_BOOT_TRACE_LEN < ESC_BOOT_TRACE_MAX) {
        trace[ESC_BOOT_TRACE_LEN] = (char)step;
        ESC_BOOT_TRACE_LEN++;
        trace[ESC_BOOT_TRACE_LEN] = '\0';
    }
}

/* 主机侧读用。返回长度（0 = 本次上电还没记过任何一步，或 magic 不对）。 */
uint8_t escBootTraceLength(void)
{
    if (*ESC_BOOT_TRACE_MAGIC_P != ESC_BOOT_TRACE_MAGIC) {
        return 0U;
    }
    if (ESC_BOOT_TRACE_LEN > ESC_BOOT_TRACE_MAX) {
        return 0U;
    }
    return ESC_BOOT_TRACE_LEN;
}

/* 取第 i 个轨迹字符。i >= 长度时返回 '.'（于是 `trace=` 长度固定、
 * 一眼看出停在哪）。绝不返回 '\0'，否则状态行会被截断。 */
char escBootTraceChar(uint8_t i)
{
    char xdata *trace = ESC_BOOT_TRACE_BUF;

    if (i >= escBootTraceLength()) {
        return '.';
    }
    return trace[i];
}

/* 上游 C++ 风格的 _Static_assert（C251 是 C90，没有这个关键字）。
 * 目的：FIRMWARE_NAME 最长 12 个字符 + '\0'。 */
typedef char firmware_name_fits[(sizeof(FIRMWARE_NAME) <= 13) ? 1 : -1];

/*===========================================================================
 *=============================== Defaults =================================
 *===========================================================================*/

uint8_t drive_by_rpm = 0;
uint32_t MAXIMUM_RPM_SPEED_CONTROL = 10000;
uint32_t MINIMUM_RPM_SPEED_CONTROL = 1000;

/* assign speed control PID values values are x10000
 * ⚠ C251 不支持 C99 的指定初始化（.Kp = 10）。这里按 fastPID 的成员顺序
 *   位置初始化，顺序取自 docs/ref/AM32/Inc/common.h:69-80：
 *   error, Kp, Ki, Kd, integral, derivative, last_error, pid_output,
 *   integral_limit, output_limit
 *   数值与上游逐个相同，只是把「名字 = 值」换成「第几个 = 值」。 */
fastPID speedPid = {        /* commutation speed loop time */
    0,      /* error             */
    10,     /* Kp               */
    0,      /* Ki               */
    100,    /* Kd               */
    0,      /* integral         */
    0,      /* derivative       */
    0,      /* last_error       */
    0,      /* pid_output       */
    10000,  /* integral_limit   */
    50000   /* output_limit     */
};

fastPID currentPid = {      /* 1khz loop time */
    0,      /* error             */
    400,    /* Kp               */
    0,      /* Ki               */
    1000,   /* Kd               */
    0,      /* integral         */
    0,      /* derivative       */
    0,      /* last_error       */
    0,      /* pid_output       */
    20000,  /* integral_limit   */
    100000  /* output_limit     */
};

fastPID stallPid = {        /* 1khz loop time */
    0,      /* error             */
    1,      /* Kp               */
    0,      /* Ki               */
    50,     /* Kd               */
    0,      /* integral         */
    0,      /* derivative       */
    0,      /* last_error       */
    0,      /* pid_output       */
    10000,  /* integral_limit   */
    50000   /* output_limit     */
};

/* eepromBuffer 放 xdata：C251 MemoryModel 3 下，192 字节的无修饰对象
 * 会被放到 edata/hdata 区（IRAM 扩展只有 2KB 起），而 XRAM 有 32KB。
 * app/Mcu/8051u/Src/eeprom.c 的 default_settings 也放 xdata，两边一致。 */
EEprom_t xdata eepromBuffer;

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
volatile uint8_t compute_dshot_flag = 0;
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

/*============================= Servo Settings ==============================
 * ⚠ 上游这三个是 uint16_t（µs 标度），本工程**保持不变**。
 *   上游 eepromBuffer.eeppack.servo.{low,high}_threshold 才是 uint8_t
 *   （0..255 存储标度），换算在 loadEEpromSettings() 里。
 *   节流走串口后 setInput() 的 bi_direction 分支只看 servo_dead_band，
 *   low/high_threshold 不参与判定，保留是为了接口完整。            */
uint16_t servo_low_threshold = 1100;  /* anything below this point considered 0 */
uint16_t servo_high_threshold = 1900; /* anything above this point considered 2000 */
uint16_t servo_neutral = 1500;
uint8_t servo_dead_band = 100;

/*========================= Battery Cuttoff Settings ======================*/
char LOW_VOLTAGE_CUTOFF = 0;         /* Turn Low Voltage CUTOFF on or off */
uint16_t low_cell_volt_cutoff = 330; /* 3.3volts per cell */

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
uint8_t desync_happened = 0;    /* 上游 DroneCAN 版是 uint32_t，本板无 CAN */
char maximum_throttle_change_ramp = 1;

/* ⚠ crawler_mode（越野模式）整个删除：设计书 §5.3。它只在 main() 的
 *   「adjusted_input < 400 时清 bemf_timeout_happened」这一处被读，
 *   上游那处等价于下面保留的 `adjusted_input < 150` 分支之外的额外放宽，
 *   本板固定 crawler_mode = 0，即恒走 else 分支 —— 与上游默认配置逐位相同。 */

char low_rpm_throttle_limit = 1;

uint16_t low_voltage_count = 0;
uint16_t telem_ms_count;

/* ==================================================================== *
 * ⚠⚠⚠ 母线分压标度 —— 与 app/Inc/targets.h 的 VOLTAGE_DIVIDER 差 10 倍
 * ==================================================================== *
 *
 * 上游的换算式（docs/ref/AM32/Src/main.c:2173，NXP 分支同理）：
 *     battery_voltage = ((7 * battery_voltage)
 *                        + ((ADC_raw_volts * VREF / 4095 * VOLTAGE_DIVIDER) / 100)) >> 3;
 * 这是一个定点 IIR，稳态时 battery_voltage =
 *     (ADC 引脚 mV) × VOLTAGE_DIVIDER / 100
 * 而注释写「scale in volts * 10，1260 就是 12.60V」→ 单位是 0.01V。
 * 所以必须有：
 *     X = pin_mV × VOLTAGE_DIVIDER / 100 = Vbat_mV / 100
 *     ⟹ VOLTAGE_DIVIDER = 分压比 × 10
 *
 * 对照上游反推验证：上游 100k/10k 分压（比 11），
 * docs/ref/AM32/Inc/targets.h 里正是 VOLTAGE_DIVIDER = 110 = 11 × 10 ✓
 *
 * 本板：R5 = 33k 上 / R6 = 4.7k 下 → 比 = 37.7/4.7 = 8.021
 *     → VOLTAGE_DIVIDER 应为 **80**
 * 而 app/Inc/targets.h（第 91 行，代理 A 的文件，本层不能改）写的是 802，
 * 恰好大 10 倍。后果实测：
 *     6S 25.2V 读成 battery_voltage = 25196（而不是 2520）
 *     → cell_count = 25196/370 = 68
 *     → 解锁时 tenKhzRoutine 里那串 playInputTune() 要响 68 次
 *       （每次 3×100ms 且 __disable_irq，**20 秒以上换相主循环全停**）
 *     → 逐节低压判定 68 × 300 = 20400 < 25196 恒不成立
 *       → **低压保护被静默关掉**
 * 设计书 §1.2 的自检「6S 25.2V -> 2520 -> /370 = 6」也只有在 80 时才成立，
 * 说明 802 是笔误（比值 8.021 抄成了 802，而正确的换算是 ×10）。
 * targets.h 不属于本层，这里就地修正并在交付报告里作为硬件层 bug 上报。
 *
 * 恒等式复核（VREF = ADC_MILLIVOLT_REF = 5000mV，12 位）：
 *     6S 25.2V → ADC 引脚 25200/8.021 = 3141mV → 2573 counts
 *     → X = 2573 × 5000/4095 × 80/100 = 2513 ≈ 2520 ✓
 *     → cell_count = 2513/370 = 6 ✓
 *     → 逐节低压门限 6 × (50+250) = 1800 = 18.0V = 6 × 3.00V ✓
 * ==================================================================== */
uint16_t VOLTAGE_DIVIDER = 80;
uint16_t battery_voltage;      /* scale in volts * 10 */
char cell_count = 0;
char brushed_direction_set = 0;

uint16_t tenkhzcounter = 0;
int32_t consumed_current = 0;
int32_t smoothed_raw_current = 0;
int16_t actual_current = 0;

char lowkv = 0;

uint16_t min_startup_duty = 120;
uint16_t sin_mode_min_s_d = 120;
uint8_t bemf_timeout = 10;    /* 上游是 char；硬件层 commutate.h 声明的是 uint8_t */

char startup_boost = 50;
char reversing_dead_band = 1;

uint16_t low_pin_count = 0;

uint8_t max_duty_cycle_change = 2;
char fast_accel = 1;
char fast_deccel = 0;
uint16_t last_duty_cycle = 0;
uint16_t duty_cycle_setpoint = 0;
char play_tone_flag = 0;

uint16_t startup_max_duty_cycle = 200;
uint16_t minimum_duty_cycle = DEAD_TIME;
uint16_t stall_protect_minimum_duty = DEAD_TIME;
char desync_check = 0;
char low_kv_filter_level = 20;

uint16_t tim1_arr = TIM1_AUTORELOAD;   /* current auto reset value */
uint16_t TIMER1_MAX_ARR = TIM1_AUTORELOAD; /* maximum auto reset register value */
uint16_t duty_cycle_maximum = 2000;
uint16_t low_rpm_level = 20;
uint16_t high_rpm_level = 70;
uint16_t throttle_max_at_low_rpm = 400;
uint16_t throttle_max_at_high_rpm = 2000;

/* ⚠ 跨执行上下文：commutate()（TMR0 中断 / main 的正弦启动）写，
 *   main() 读六个之和算 e_com_time。定义与 app/Mcu/8051u/Inc/commutate.h
 *   的 extern 必须逐字一致。 */
volatile uint16_t commutation_intervals[6] = { 0, 0, 0, 0, 0, 0 };
volatile uint32_t average_interval = 0;
uint32_t last_average_interval;

/* int32_t 而非上游的 int：装的是 6 个 uint16_t 换相间隔之和的一半
 * （见 main() 里 e_com_time 的赋值）。上游的 int 在 ARM 上是 32 位，
 * C251 的 int 只有 16 位 —— 照抄会在 6×2000µs 时就溢出。 */
int32_t e_com_time;

uint16_t ADC_smoothed_input = 0;
volatile int16_t degrees_celsius;
int16_t converted_degrees;
uint8_t temperature_offset;
uint16_t ADC_raw_temp;
uint16_t ADC_raw_input = 0;   /* 本板无模拟油门输入，恒 0（仅占位以照抄上游） */
uint16_t ADC_raw_ntc = 0;
/* ⚠⚠ 跨执行上下文：TMR4 的 20kHz 循环（tenKhzRoutine 的 1kHz 分支）置 1，
 *   main() 的 `if (PROCESS_ADC_FLAG == 1)` 读并清 0，主() 的正弦启动也置 1。
 *   这是本工程里最典型的一条「中断请求 / 主循环执行」握手 —— 缺了
 *   volatile，C251 可以把 main() 里的判据留在寄存器里跨过整个循环体，
 *   采样请求要么丢一次、要么反复执行。 */
volatile uint8_t PROCESS_ADC_FLAG = 0;
volatile char send_telemetry = 0;
char telemetry_done = 0;
char prop_brake_active = 0;

volatile char dshot_telemetry = 0;

uint8_t last_dshot_command = 0;
/* ⚠ 跨执行上下文：main() 与 TMR0 中断的 commutate()（polling 模式切换）
 *   写，TMR0 的 PeriodElapsedCallback() 与 TMR4 的 20kHz 循环读。 */
volatile char old_routine = 1;
uint16_t adjusted_input = 0;

uint16_t smoothedcurrent = 0;
const uint8_t numReadings = 50;
uint8_t readIndex = 0;      /* the index of the current reading */
uint32_t total = 0;
/* readings[] 放 xdata：50×2 = 100 字节，放 IRAM 里会挤掉中断/寄存器组 */
uint16_t xdata readings[50];

uint8_t bemf_timeout_happened = 0;
uint8_t changeover_step = 5;
uint8_t filter_level = 5;
/* ⚠ 跨执行上下文：main() 写（startMotor / setInput / 正弦启动 / 各种停机
 *   分支），TMR4 的 20kHz 循环读（`old_routine && running`、限流、失速
 *   保护、转速环、零油门刹车）。见 app/Inc/common.h 的说明。 */
volatile uint8_t running = 0;
uint16_t advance = 0;
uint8_t advancedivisor = 6;
volatile char rising = 1;   /* 硬件层 commutate.c 的 changeCompInput() 读它 */

////Space Vector PWM ////////////////（上游已整段注释掉，不移植）

////Sine Wave PWM ///////////////////
/* pwmSin[] 放 code（程序存储区）而不是 xdata：
 *   360 × int16_t = 720 字节。它只被 advanceincrement() 用（正弦步进模式，
 *   default_settings[19] use_sine_start = 0 时根本不会进），
 *   放 code 既省 xdata 又免掉启动时 720 字节的拷贝。
 *   C251 支持对 code 数组直接下标取值（自动生成 MOVC）。*/
int16_t code pwmSin[360] = {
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

int16_t phase_A_position;
int16_t phase_B_position;
int16_t phase_C_position;
uint16_t step_delay = 100;
uint8_t stepper_sine = 0;   /* 上游是 char；硬件层 commutate.h 声明 uint8_t */
char forward = 1;
uint16_t gate_drive_offset = DEAD_TIME;

uint8_t stuckcounter = 0;
uint16_t k_erpm;
uint16_t e_rpm;  /* electrical revolution /100, 123 是 12300 erpm */

uint16_t adjusted_duty_cycle;

uint8_t bad_count = 0;
/* 上游是 CPU_FREQUENCY_MHZ / 24，但那个公式的标定下限是 48MHz ——
 * 上游所有 target 的 CPU 频率最低就是 48（targets.h:5341/5645），
 * 对应 bad_count_threshold = 2。本板 40MHz 直接套公式会截断成 **1**，
 * 也就是「零容忍」：interruptRoutine() 里只要有一次极性不符的采样就
 * 把 bemfcounter 清零，表现为换相点随机抖动、甚至锁不进闭环。
 *
 * 这是本工程唯一一处把上游按频率缩放的常数**钳到上游最低档**的改动：
 * 公式不变，只加下限 2，语义与 48MHz 档完全一致。属于硬件适配
 * （主频低于任何上游 target），不属于控制律改动。
 *
 * 反证：Icey7122 参考工程在 48MHz IRC 上是 48/24 = 2，能跑。 */
#define BAD_COUNT_THRESHOLD_MIN  2
#if (CPU_FREQUENCY_MHZ / 24) < BAD_COUNT_THRESHOLD_MIN
#define BAD_COUNT_THRESHOLD      BAD_COUNT_THRESHOLD_MIN
#else
#define BAD_COUNT_THRESHOLD      (CPU_FREQUENCY_MHZ / 24)
#endif
uint8_t bad_count_threshold = BAD_COUNT_THRESHOLD;
uint8_t dshotcommand;
uint16_t armed_count_threshold = 1000;

volatile char armed = 0;
uint16_t zero_input_count = 0;

/* ⚠ 跨执行上下文：main() 的 setInput() 写（串口解析器经 processDshot
 *   注入），TMR4 的 20kHz 循环读（`input > 47` 门控、零油门刹车、
 *   低压保护复位油门）。见 app/Inc/common.h 的说明。 */
volatile uint16_t input = 0;
volatile uint16_t newinput = 0;
volatile char inputSet = 0;
/* 上游在 common.h 里用 `#if defined(NEED_INPUT_READY) || defined(NXP)` 门控，
 * 定义留在各个 Mcu/* 的 IO.c 里。本工程 main.c 顶部无条件打开了
 * NEED_INPUT_READY（节流走串口解析器），所以定义放在这里。 */
volatile char input_ready = 0;
char dshot = 0;
volatile char servoPwm = 0;
volatile uint32_t zero_crosses;

volatile char zcfound = 0;

/* ⚠⚠ volatile 现在是必需的，原先「不进任何中断」的判断已被执行上下文
 *   审计推翻 —— 写者有两个，都在中断里：
 *     · TMR4（20kHz）→ tenKhzRoutine() → getBemfState() 累加/清零；
 *     · TMR0（换相定时）→ PeriodElapsedCallback() → commutate() 清零；
 *   读者是同一个 TMR4 循环里的 `bemfcounter > min_bemf_counts_up/down`
 *   判据。两个不同优先级层次的 ISR 共享它，不带 volatile 时清零可能被
 *   寄存器缓存跨过，BEMF 计数就会多算一步 → 过零点提前或滞后。
 *   定义与 commutate.h 的 extern 一并由 tools/verify-isr-shared-state.py
 *   锁住。 */
volatile uint8_t bemfcounter;
uint8_t min_bemf_counts_up = TARGET_MIN_BEMF_COUNTS;
uint8_t min_bemf_counts_down = TARGET_MIN_BEMF_COUNTS;

/* ⚠ 跨 ISR：CMP 中断的 interruptRoutine() 写，TMR0 中断的
 *   PeriodElapsedCallback() 读（算平均换相间隔）。见 commutate.h。 */
volatile uint16_t lastzctime;
volatile uint16_t thiszctime;

volatile uint16_t duty_cycle = 0;
/* ⚠ 跨执行上下文：TMR0 中断的 commutate() 推进 step（1..6 回绕），main()
 *   的正弦启动（`step = changeover_step`）与 advanceincrement() 读写它，
 *   且 commutate() 还要用它索引 commutation_intervals[]。 */
volatile char step = 1;
/* ⚠ 上游是 volatile uint32_t，本板是 volatile uint16_t。宽度以硬件层
 *   app/Mcu/8051u/Inc/commutate.h 的契约为准（换相间隔最大 65ms < 65535µs，
 *   16 位装得下），volatile 则与上游一致 —— 本变量确实跨执行上下文：
 *   TMR0 中断的 PeriodElapsedCallback() 写它，TMR4 的 20kHz 循环在失速
 *   保护里读它，main() 也读。三处声明由 tools/verify-isr-shared-state.py
 *   一起锁住（含 app/Inc/dshot.h 的 extern 视图）。 */
volatile uint16_t commutation_interval = 12500;
/* ⚠ 反向跨 ISR：TMR0 中断的 PeriodElapsedCallback() 写，CMP 中断的
 *   interruptRoutine() 读它并装进换相定时器 —— 换相时刻直接由此决定，
 *   陈旧读会直接偏移换相点。 */
volatile uint16_t waitTime = 0;
/* ⚠ TMR4 的 20kHz 循环累加，main() 的 escSerialPoll() 清零。见 common.h。 */
volatile uint16_t signaltimeout = 0;
uint8_t ubAnalogWatchdogStatus = 0;

char EDT_ARM_ENABLE = 0;
char EDT_ARMED = 0;

/* ⚠⚠ ADC_raw_volts / ADC_raw_current 在**硬件层** adc.c 里也定义了
 *   （extern ADC_raw_volts; extern ADC_raw_current; 在 adc.h 里）。
 *   本文件只能声明不能定义，否则重复符号。硬件层的定义在上方 include
 *   的 adc.h 里有 extern 声明，本文件的重复定义已删除。
 *   参见 app/Mcu/8051u/Src/adc.c:14-15 —— 那是真正的存储，ADC 中断填。 */

/*===========================================================================
 *============================= PID ========================================
 *===========================================================================*/

/* doPidCalculations —— 上游 docs/ref/AM32/Src/main.c:579-603
 *
 * ⚠ 形参从 `int` 改成 `int32_t`（**类型宽度适配，不改逻辑**）：
 *   上游的 int 在 ARM 上是 32 位，Kp 最高 510（current_P 255×2）、
 *   error 最高 5000 量级（actual_current 单位 0.1A），Kp×error 能到
 *   2.5e6 —— C251 的 16 位 int 会彻底溢出成垃圾。
 *   函数体逐字不变。
 *
 * ⚠ 算式里 `error * Kp` 走无符号运算（int32_t × uint32_t → unsigned long），
 *   这与 ARM 上 (int32_t)*(uint32_t) 的结果**逐位相同**（C 的 usual
 *   arithmetic conversions 在两边一样），所以限幅/积分行为不变。 */
int32_t doPidCalculations(struct fastPID *pidnow, int32_t actual, int32_t target)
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

/*===========================================================================
 *=========================== loadEEpromSettings ============================
 *===========================================================================*/

void loadEEpromSettings()
{
    int divider;

    read_flash_bin(eepromBuffer.buffer, eeprom_address, sizeof(eepromBuffer.buffer));

    if (eepromBuffer.eeppack.eeprom_version < 3) {
        eepromBuffer.eeppack.max_ramp = 160;
        eepromBuffer.eeppack.minimum_duty_cycle = 1;
        eepromBuffer.eeppack.disable_stick_calibration = 0;
        eepromBuffer.eeppack.absolute_voltage_cutoff = 10;
        eepromBuffer.eeppack.current_P = 100;
        eepromBuffer.eeppack.current_I = 0;
        eepromBuffer.eeppack.current_D = 100;
        eepromBuffer.eeppack.active_brake_power = 0;
        eepromBuffer.eeppack.brake_on_zero_throttle = 0;
        eepromBuffer.eeppack.reserved_eeprom_3[0] = 0;
        eepromBuffer.eeppack.reserved_eeprom_3[1] = 0;
        eepromBuffer.eeppack.reserved_eeprom_3[2] = 0;
    }
    if (eepromBuffer.eeppack.brake_on_zero_throttle > 9) {
        eepromBuffer.eeppack.brake_on_zero_throttle = 0;
    }
    /* eepromBuffer.eeppack.advance_level 可以是 0-3（旧配置工具）或 10-42（1.90+） */
    if (eepromBuffer.eeppack.advance_level > 42 ||
        (eepromBuffer.eeppack.advance_level < 10 && eepromBuffer.eeppack.advance_level > 3)) {
        temp_advance = 16;
    }
    if (eepromBuffer.eeppack.advance_level < 4) {  /* 旧格式换算到 0-32 */
        temp_advance = (uint8_t)(eepromBuffer.eeppack.advance_level << 3);
        eepromBuffer.eeppack.advance_level = (uint8_t)(temp_advance + 10);
    }
    if (eepromBuffer.eeppack.advance_level < 43 && eepromBuffer.eeppack.advance_level > 9) {
        temp_advance = (uint8_t)(eepromBuffer.eeppack.advance_level - 10);
    }

    if (eepromBuffer.eeppack.pwm_frequency < 145 && eepromBuffer.eeppack.pwm_frequency > 7) {
        divider = (int)eepromBuffer.eeppack.pwm_frequency * 100 / 6;
        /* ⚠⚠ C209 现场之一：TIM1_AUTORELOAD = 1665（本板 40MHz/24kHz），
         *   1665 × 400 = 666,000，在 C251 的 16 位 int 里会回绕成
         *   666000 - 10×65536 = 10640，再 /400 = 26 —— PWM 周期会被
         *   改成 1665/26 ≈ 64 个计数，频率完全错。显式升到 32 位。
         *   上游在 ARM 上 int 是 32 位，所以「正确」的值就是这里的 32 位结果。*/
        TIMER1_MAX_ARR = (uint16_t)(((uint32_t)TIM1_AUTORELOAD * 400UL) / (uint32_t)divider);
        SET_AUTO_RELOAD_PWM(TIMER1_MAX_ARR);
    } else {
        tim1_arr = TIM1_AUTORELOAD;
        SET_AUTO_RELOAD_PWM(tim1_arr);
    }
    if (eepromBuffer.eeppack.minimum_duty_cycle < 51 && eepromBuffer.eeppack.minimum_duty_cycle > 0) {
        minimum_duty_cycle = (uint16_t)(eepromBuffer.eeppack.minimum_duty_cycle * 10);
    } else {
        minimum_duty_cycle = 0;
    }
    if (eepromBuffer.eeppack.startup_power < 151 && eepromBuffer.eeppack.startup_power > 49) {
        min_startup_duty = (uint16_t)(minimum_duty_cycle + eepromBuffer.eeppack.startup_power);
    } else {
        min_startup_duty = minimum_duty_cycle;
    }
    startup_max_duty_cycle = (uint16_t)(minimum_duty_cycle + 400);

    motor_kv = (uint16_t)(eepromBuffer.eeppack.motor_kv * 40 + 20);

    setVolume(2);
    if (eepromBuffer.eeppack.eeprom_version > 0) {
#ifdef CUSTOM_RAMP
#else
        if (eepromBuffer.eeppack.beep_volume > 11) {
            setVolume(5);
        } else {
            setVolume(eepromBuffer.eeppack.beep_volume);
        }
#endif
        servo_low_threshold = (uint16_t)(eepromBuffer.eeppack.servo.low_threshold * 2 + 750);
        servo_high_threshold = (uint16_t)(eepromBuffer.eeppack.servo.high_threshold * 2 + 1750);
        servo_neutral = (uint16_t)(eepromBuffer.eeppack.servo.neutral + 1374);
        servo_dead_band = eepromBuffer.eeppack.servo.dead_band;

        low_cell_volt_cutoff = (uint16_t)(eepromBuffer.eeppack.low_cell_volt_cutoff + 250);

        /* 本板无霍尔（网表没有霍尔输入脚） */
        eepromBuffer.eeppack.use_hall_sensors = 0;

        if (eepromBuffer.eeppack.sine_mode_changeover_thottle_level < 5 ||
            eepromBuffer.eeppack.sine_mode_changeover_thottle_level > 25) {
            eepromBuffer.eeppack.sine_mode_changeover_thottle_level = 5;
        }
        if (eepromBuffer.eeppack.drag_brake_strength == 0 ||
            eepromBuffer.eeppack.drag_brake_strength > 10) {
            eepromBuffer.eeppack.drag_brake_strength = 10;
        }
        if (eepromBuffer.eeppack.driving_brake_strength == 0 ||
            eepromBuffer.eeppack.driving_brake_strength > 9) {
            eepromBuffer.eeppack.driving_brake_strength = 10;
        }

        if (eepromBuffer.eeppack.driving_brake_strength < 10) {
            dead_time_override = (uint8_t)(DEAD_TIME + (150 - (eepromBuffer.eeppack.driving_brake_strength * 10)));
            if (dead_time_override > 200) {
                dead_time_override = 200;
            }
            min_startup_duty = (uint16_t)(min_startup_duty + dead_time_override);
            minimum_duty_cycle = (uint16_t)(minimum_duty_cycle + dead_time_override);
            throttle_max_at_low_rpm = (uint16_t)(throttle_max_at_low_rpm + dead_time_override);
            startup_max_duty_cycle = (uint16_t)(startup_max_duty_cycle + dead_time_override);

            /* ==== 设计书 §5.2.2：本板新增的 STC 分支 ====
             * 上游在 STM32 / GigaDevice / NXP / WCH 上都是
             *     TIM1->BDTR |= dead_time_override;
             * BDTR 的 DTG 虽然叫「8 位死区寄存器」，但它是一个**数值字段**
             * 不是位掩码，`|=` 只是上游的写法。本板对应的是 PWMA->DTR
             * （手册 §27.9.35：DTG[7:5]=000 → 死区 = DTG[7:0] × tCK_PSC）。
             * DRV8320 走 6-PWM 模式时 MCU **必须**插死区，否则上下管直通
             * 会瞬间炸管，所以这一段不能像 `#ifdef WCH` 那样留空。
             * 这里用赋值而不是 |=：DTG 数值字段按位或会得到无意义的值
             * （35|135 = 0xA7 = 4.2µs，而 135 本身就是想要的 3.4µs）。
             * 注意 default_settings[42] driving_brake_strength = 0 会被
             * 上面改写成 10，于是本段默认不执行，对出厂参数零影响。 */
            PWMA_ADDRESS->DTR = dead_time_override;
        }

        if (eepromBuffer.eeppack.limits.temperature < 70 ||
            eepromBuffer.eeppack.limits.temperature > 140) {
            eepromBuffer.eeppack.limits.temperature = 255;
        }

        if (eepromBuffer.eeppack.limits.current > 0 && eepromBuffer.eeppack.limits.current <= 100) {
            use_current_limit = 1;
        }

        currentPid.Kp = (uint32_t)eepromBuffer.eeppack.current_P * 2UL;
        currentPid.Ki = (uint32_t)eepromBuffer.eeppack.current_I;
        currentPid.Kd = (uint32_t)eepromBuffer.eeppack.current_D * 2UL;

        if (eepromBuffer.eeppack.sine_mode_power == 0 ||
            eepromBuffer.eeppack.sine_mode_power > 10) {
            eepromBuffer.eeppack.sine_mode_power = 5;
        }

        /* unsigned int can't be less than 0 */
        if (eepromBuffer.eeppack.input_type < 10) {
            switch (eepromBuffer.eeppack.input_type) {
            case AUTO_IN:
                dshot = 0;
                servoPwm = 0;
                EDT_ARMED = 1;
                break;
            case DSHOT_IN:
                dshot = 1;
                servoPwm = 0;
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
            default:
                break;
            }
        } else {
            dshot = 0;
            servoPwm = 0;
            EDT_ARMED = 1;
        }

        if (eepromBuffer.eeppack.max_ramp < 10) {
            ramp_divider = 9;
            max_ramp_startup = eepromBuffer.eeppack.max_ramp;
            max_ramp_low_rpm = eepromBuffer.eeppack.max_ramp;
            max_ramp_high_rpm = eepromBuffer.eeppack.max_ramp;
        } else {
            ramp_divider = 0;
            if ((eepromBuffer.eeppack.max_ramp / 10) < max_ramp_startup) {
                max_ramp_startup = (uint8_t)(eepromBuffer.eeppack.max_ramp / 10);
            }
            if ((eepromBuffer.eeppack.max_ramp / 10) < max_ramp_low_rpm) {
                max_ramp_low_rpm = (uint8_t)(eepromBuffer.eeppack.max_ramp / 10);
            }
            if ((eepromBuffer.eeppack.max_ramp / 10) < max_ramp_high_rpm) {
                max_ramp_high_rpm = (uint8_t)(eepromBuffer.eeppack.max_ramp / 10);
            }
        }

        if (motor_kv < 300) {
            low_rpm_throttle_limit = 0;
        }
        /* guard divisions for an erased eeprom (motor_poles 0 or 0xff) */
        {
            uint8_t rpm_level_div = 0;

            if (eepromBuffer.eeppack.motor_poles != 0) {
                rpm_level_div = (uint8_t)(32 / eepromBuffer.eeppack.motor_poles);
            }
            if (rpm_level_div != 0) {
                low_rpm_level = (uint16_t)(motor_kv / 100 / rpm_level_div);
                high_rpm_level = (uint16_t)(motor_kv / 12 / rpm_level_div);
            } else {
                low_rpm_level = 0;
                high_rpm_level = 0;
            }
        }
    }
    reverse_speed_threshold = (uint16_t)map(motor_kv, 300, 3000, 1000, 500);

    /* bi_direction 的取值**在参数表里**（app/Mcu/8051u/Src/eeprom.c 的
     * default_settings[18]），这里是上游原样，不再硬赋值。
     *
     * 为什么必须是 1：esc_serial.c 输出 newinput ∈ [1000, 2000]（µs 标度，
     * throttle 0..255 缩放而来），而 setInput() 只有在 bi_direction 为真时
     * 才把这个量纲 map 到 47..2047（上游 docs/ref/AM32/Src/main.c:1030-1062）。
     * 若为 0，走最后那句 `adjusted_input = newinput;` —— throttle=0 时
     * newinput=1000 会被当成约 48% 占空比的油门，**上电即飞**。
     * 双向油门通路本身就是 1000=中位停机、2000=满油，与 throttle 0..255
     * 正好对应 [停机, 满油]。
     *
     * ⚠ 之前是在这里 `bi_direction = 1` 硬赋值（因为参数表当时填 0），
     *   行为对但真相被分成了两处。审计指出这还掩盖了一个连带影响：
     *   下面那句 polling_mode_changeover、以及启动期的 min_bemf_counts
     *   都由它派生 —— 后者是**无感闭环的轮询↔中断切换门限**（契约红线
     *   里的「状态机判据」）。值本身没被动过（上游的代码逐字保留），
     *   但它归参数表管更清楚，改参数时也不会漏看连带影响。
     *   出厂值已改为 1，理由与连带影响都记在 eeprom.c 那一行。 */

    if (eepromBuffer.eeppack.bi_direction) {
        polling_mode_changeover = POLLING_MODE_THRESHOLD / 2;
    } else {
        polling_mode_changeover = POLLING_MODE_THRESHOLD;
    }
    temp_comp_pwm = eepromBuffer.eeppack.comp_pwm;

    /* 换相拓扑判据不需要额外耦合：
     * 上面这一行就是上游 docs/ref/AM32/Src/main.c:812 的原样，
     * 而 phaseouts.c 直接读 temp_comp_pwm（与上游 Mcu/<各 target>/Src/phaseouts.c 同名），
     * 和上游 Mcu/v203/a153 的接法完全一致。
     *
     * ⚠ 中间曾经插过一个自创变量 HAL_COMP_PWM 做「硬件层 / 参数层解耦」，
     *   结果把运行期量换成了开机一次性常量：零油门时
     *   brake_on_zero_throttle 靠 temp_comp_pwm 在滑行（0）与刹车（1）之间切
     *   （main.c:1465/1469），而 phaseouts.c 读的是那个再也不变的常量，
     *   于是**零油门的滑行/刹车区分静默失效**。出厂
     *   brake_on_zero_throttle=0 所以看不出来，一启用就错。已删除。 */
}

/* 保存是空函数（契约 C-02：参数是编译期常量，不做多次烧录）。
 * 保留函数是因为 dshot.h 声明了它、上游 signal.c 也调它；
 * 刷机模式下的调用已按设计书 §5.3 删除。 */
void saveEEpromSettings(void)
{
    save_flash_nolib(eepromBuffer.buffer, sizeof(eepromBuffer.buffer), eeprom_address);
}

/*===========================================================================
 *=========================== BEMF / 换相核心 =============================
 * 函数体逐字保留（设计书 §5.1），只做类型宽度与 HAL 名适配。
 *===========================================================================*/

/* getSmoothedCurrent —— 上游 docs/ref/AM32/Src/main.c:820-831 */
uint16_t getSmoothedCurrent(void)
{
    total = total - readings[readIndex];
    readings[readIndex] = ADC_raw_current;
    total = total + readings[readIndex];
    readIndex = (uint8_t)(readIndex + 1);
    if (readIndex >= numReadings) {
        readIndex = 0;
    }
    smoothedcurrent = (uint16_t)(total / numReadings);
    return smoothedcurrent;
}

/* getBemfState —— 上游 docs/ref/AM32/Src/main.c:833-869
 * 删掉 #if defined(MCU_F031)||defined(MCU_G031) 的 EXTI 读端口分支（本板
 * 走比较器），保留 `#else` 的那一行。 */
void getBemfState(void)
{
    uint8_t current_state = 0;

    /*Get current comparator output level*/
    current_state = (uint8_t)(!getCompOutputLevel()); /* polarity reversed */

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

/* commutate —— 上游 docs/ref/AM32/Src/main.c:871-911
 * 删掉 #ifdef USE_PULSE_OUT 的 RPM 脉冲脚输出（本板没有这个脚）。 */
void commutate(void)
{
    if (forward == 1) {
        step++;
        if (step > 6) {
            step = 1;
            desync_check = 1;
        }
        rising = (char)(step % 2);
    } else {
        step--;
        if (step < 1) {
            step = 6;
            desync_check = 1;
        }
        rising = (char)!(step % 2);
    }
#ifdef INVERTED_EXTI
    rising = !rising;
#endif
    __disable_irq(); /* don't let dshot interrupt */
    if (!prop_brake_active) {
        comStep(step);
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
    commutation_intervals[step - 1] = commutation_interval; /* just used to calulate average */
}

/*
 * @brief Called by the COM_TIMER interrupt handler after the set wait time
 *        This computes how much to advance in a commutation step.
 *        This disables the COM_TIMER interrupt.
 *        Then it enables the comparator to generate its interrupt.
 */
void PeriodElapsedCallback(void)
{
    DISABLE_COM_TIMER_INT(); /* disable interrupt */
    commutate();
    /* ⚠ C209 现场之二：三个 uint16_t 在 C251 的 16 位 int 里相加会回绕。
     *   commutation_interval(可达 9000) + (lastzctime+thiszctime)>>1(可达 32767)
     *   = 41767 > 32767。显式升到 32 位，值与上游（ARM int 32 位）逐位相同。*/
    commutation_interval = (uint16_t)(((uint32_t)commutation_interval +
                                       (((uint32_t)lastzctime + (uint32_t)thiszctime) >> 1)) >> 1);
    if (!eepromBuffer.eeppack.auto_advance) {
        /* ⚠ 同上：ci * temp_advance，4000×12 = 48000 溢出 16 位 */
        advance = (uint16_t)(((uint32_t)commutation_interval * (uint32_t)temp_advance) >> 6);
    } else {
        advance = (uint16_t)(((uint32_t)commutation_interval * (uint32_t)auto_advance_level) >> 6);
    }
    /* ⚠ 显式用 int32_t 做减法：advance > ci/2 时结果是负数，存进 uint16_t
     *   变成巨大的正数 —— 上游在 ARM 上就是**这个**行为（int 32 位负数
     *   截断成 uint16_t），本工程用 int32_t 复现同一结果而不是修它。
     *   eeprom.c 的 advance_level=12 保证 temp_advance=2、advance=ci/4，
     *   waitTime 恒为正。 */
    waitTime = (uint16_t)((int32_t)(commutation_interval >> 1) - (int32_t)advance);
    if (!old_routine) {
        enableCompInterrupts();
    }
    if (zero_crosses < 10000) {
        zero_crosses++;
    }
}

/*
 * @brief Called by the comparator interrupt handler.
 *         Disables the comparator interrupt.
 *         Enables the COM_TIMER and sets it to generate an interrupt after the wait time.
 */
void interruptRoutine(void)
{
    uint8_t i;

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
    SET_AND_ENABLE_COM_INT((uint16_t)(waitTime + 1)); /* enable COM_TIMER interrupt */
    __enable_irq();
}

void startMotor(void)
{
    if (running == 0) {
        commutate();
        commutation_interval = 10000;
        SET_INTERVAL_TIMER_COUNT(5000);
        running = 1;
    }
    enableCompInterrupts();
}

/*===========================================================================
 *============================= setInput =============================
 * 上游 docs/ref/AM32/Src/main.c:986-1351
 * - 删掉 #ifndef BRUSHED_MODE 的 4 处外壳（本板无刷无刷切换）
 * - 删掉 USE_RGB_LED
 * - 其余（含双向死区、方向翻转、比例制动、正弦起步门槛）逐字保留
 *===========================================================================*/

void setInput(void)
{
    if (motorTestIsActive()) {
        newinput = motorTestRequestedInput();
    }
    if (eepromBuffer.eeppack.bi_direction) {
        if (dshot == 0) {
            if (eepromBuffer.eeppack.rc_car_reverse) {
                if (newinput > (1000 + (servo_dead_band << 1))) {
                    if (forward == eepromBuffer.eeppack.dir_reversed) {
                        adjusted_input = 0;
                        prop_brake_active = 1;
                        if (return_to_center) {
                            forward = (char)(1 - eepromBuffer.eeppack.dir_reversed);
                            prop_brake_active = 0;
                            return_to_center = 0;
                        }
                    }
                    if (prop_brake_active == 0) {
                        return_to_center = 0;
                        adjusted_input = (uint16_t)map(newinput,
                                                      (1000 + (servo_dead_band << 1)), 2000, 47, 2047);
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
                        adjusted_input = (uint16_t)map(newinput, 0,
                                                      (1000 - (servo_dead_band << 1)), 2047, 47);
                    }
                }
                if (newinput >= (1000 - (servo_dead_band << 1)) &&
                    newinput <= (1000 + (servo_dead_band << 1))) {
                    adjusted_input = 0;
                    if (prop_brake_active) {
                        prop_brake_active = 0;
                        return_to_center = 1;
                    }
                }
            } else {
                if (newinput > (1000 + (servo_dead_band << 1))) {
                    if (forward == eepromBuffer.eeppack.dir_reversed) {
                        if (((commutation_interval > reverse_speed_threshold) && (duty_cycle < 200)) ||
                            stepper_sine) {
                            forward = (char)(1 - eepromBuffer.eeppack.dir_reversed);
                            zero_crosses = 0;
                            old_routine = 1;
                            maskPhaseInterrupts();
                            brushed_direction_set = 0;
                        } else {
                            newinput = 1000;
                        }
                    }
                    adjusted_input = (uint16_t)map(newinput, (1000 + (servo_dead_band << 1)),
                                                  2000, 47, 2047);
                }
                if (newinput < (1000 - (servo_dead_band << 1))) {
                    if (forward == (1 - eepromBuffer.eeppack.dir_reversed)) {
                        if (((commutation_interval > reverse_speed_threshold) && (duty_cycle < 200)) ||
                            stepper_sine) {
                            zero_crosses = 0;
                            old_routine = 1;
                            forward = eepromBuffer.eeppack.dir_reversed;
                            maskPhaseInterrupts();
                            brushed_direction_set = 0;
                        } else {
                            newinput = 1000;
                        }
                    }
                    adjusted_input = (uint16_t)map(newinput, 0,
                                                  (1000 - (servo_dead_band << 1)), 2047, 47);
                }
                if (newinput >= (1000 - (servo_dead_band << 1)) &&
                    newinput <= (1000 + (servo_dead_band << 1))) {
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
                            forward = (char)(1 - eepromBuffer.eeppack.dir_reversed);
                            prop_brake_active = 0;
                            return_to_center = 0;
                        }
                    }
                    if (prop_brake_active == 0) {
                        return_to_center = 0;
                        adjusted_input = (uint16_t)(((newinput - 1048) * 2 + 47) - reversing_dead_band);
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
                        adjusted_input = (uint16_t)(((newinput - 48) * 2 + 47) - reversing_dead_band);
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
                        if (((commutation_interval > reverse_speed_threshold) && (duty_cycle < 200)) ||
                            stepper_sine) {
                            forward = (char)(1 - eepromBuffer.eeppack.dir_reversed);
                            zero_crosses = 0;
                            old_routine = 1;
                            maskPhaseInterrupts();
                            brushed_direction_set = 0;
                        } else {
                            newinput = 0;
                        }
                    }
                    adjusted_input = (uint16_t)(((newinput - 1048) * 2 + 47) - reversing_dead_band);
                }
                if (newinput <= 1047 && newinput > 47) {
                    if (forward == (1 - eepromBuffer.eeppack.dir_reversed)) {
                        if (((commutation_interval > reverse_speed_threshold) && (duty_cycle < 200)) ||
                            stepper_sine) {
                            zero_crosses = 0;
                            old_routine = 1;
                            forward = eepromBuffer.eeppack.dir_reversed;
                            maskPhaseInterrupts();
                            brushed_direction_set = 0;
                        } else {
                            newinput = 0;
                        }
                    }
                    adjusted_input = (uint16_t)(((newinput - 48) * 2 + 47) - reversing_dead_band);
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

    if ((bemf_timeout_happened > bemf_timeout) && eepromBuffer.eeppack.stuck_rotor_protection) {
        allOff();
        maskPhaseInterrupts();
        input = 0;
        bemf_timeout_happened = 102;
    } else {
#ifdef FIXED_DUTY_MODE
        input = (uint16_t)(FIXED_DUTY_MODE_POWER * 20 + 47);
#else
        if (eepromBuffer.eeppack.use_sine_start) {
            if (adjusted_input < 30) { /* dead band ? */
                input = 0;
            }
            if (adjusted_input > 30 &&
                adjusted_input < (eepromBuffer.eeppack.sine_mode_changeover_thottle_level * 20)) {
                input = (uint16_t)map(adjusted_input, 30,
                                      (eepromBuffer.eeppack.sine_mode_changeover_thottle_level * 20),
                                      47, 160);
            }
            if (adjusted_input >= (eepromBuffer.eeppack.sine_mode_changeover_thottle_level * 20)) {
                input = (uint16_t)map(adjusted_input,
                                      (eepromBuffer.eeppack.sine_mode_changeover_thottle_level * 20),
                                      2047, 160, 2047);
            }
        } else {
            if (use_speed_control_loop) {
                if (drive_by_rpm) {
                    target_e_com_time = (uint16_t)(60000000UL /
                                                  (uint32_t)map(adjusted_input, 47, 2047,
                                                               MINIMUM_RPM_SPEED_CONTROL,
                                                               MAXIMUM_RPM_SPEED_CONTROL) /
                                                  (eepromBuffer.eeppack.motor_poles / 2));
                    if (adjusted_input < 47) { /* dead band ? */
                        input = 0;
                        speedPid.error = 0;
                        input_override = 0;
                    } else {
                        input = (uint16_t)(input_override / 10000); /* speed control pid override */
                        if (input > 2047) {
                            input = 2047;
                        }
                        if (input < 48) {
                            input = 48;
                        }
                    }
                } else {

                    input = (uint16_t)(input_override / 10000); /* speed control pid override */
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

    if (!stepper_sine && armed) {
        if (input >= (uint16_t)(47 + (80 * eepromBuffer.eeppack.use_sine_start))) {
            if (running == 0) {
                allOff();
                if (!old_routine) {
                    startMotor();
                }
                running = 1;
                last_duty_cycle = min_startup_duty;
            }

            if (eepromBuffer.eeppack.use_sine_start) {
                duty_cycle_setpoint = (uint16_t)map(input, 137, 2047, (minimum_duty_cycle + 40), 2000);
            } else {
                duty_cycle_setpoint = (uint16_t)map(input, 47, 2047, minimum_duty_cycle, 2000);
            }

            if (!eepromBuffer.eeppack.rc_car_reverse) {
                prop_brake_active = 0;
            }
        }

        if (input < (uint16_t)(47 + (80 * eepromBuffer.eeppack.use_sine_start))) {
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
                default:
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
                    if (dshot == 0) {
                        prop_brake_duty_cycle = (uint16_t)(getAbsDif(1000, newinput) + 1000);
                    }
                    if (dshot) {
                        if (newinput <= 1047 && newinput > 47) {
                            prop_brake_duty_cycle =
                                (uint16_t)(((newinput - 48) * 2 + 47) - reversing_dead_band);
                        }
                        if (newinput > 1047) {
                            prop_brake_duty_cycle =
                                (uint16_t)(((newinput - 1048) * 2 + 47) - reversing_dead_band);
                        }
                    }
                    if (prop_brake_duty_cycle >= 1999) {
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
                            if (eepromBuffer.eeppack.brake_on_stop == 1) {
                                prop_brake_duty_cycle =
                                    (uint16_t)(eepromBuffer.eeppack.drag_brake_strength * 200);
                                if (prop_brake_duty_cycle >= 1999) {
                                    fullBrake();
                                } else {
                                    proportionalBrake();
                                    prop_brake_active = 1;
                                }
                            }
#endif
                        }
                    } else {
                        allOff();
                    }
                    duty_cycle_setpoint = 0;
                }

                phase_A_position = (int16_t)(((step - 1) * 60) + enter_sine_angle);
                if (phase_A_position > 359) {
                    phase_A_position -= 360;
                }
                phase_B_position = (int16_t)(phase_A_position + 119);
                if (phase_B_position > 359) {
                    phase_B_position -= 360;
                }
                phase_C_position = (int16_t)(phase_A_position + 239);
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
            if (input >= 47 &&
                (zero_crosses < (uint32_t)(30 >> eepromBuffer.eeppack.stall_protection))) {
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
                /* ⚠ 显式用 int32_t 比较：上游在 ARM 上 uint16_t 与 int16_t
                 *   都提升成**有符号** int(32) 再比。本板 C251 会把 uint16_t
                 *   提升成无符号 int(16) 再比（报 C173 signed/unsigned
                 *   type mismatch）—— use_current_limit_adjust 若为负，结论会相反。
                 *   use_current_limit_adjust 被钳在 [minimum_duty_cycle, 2000]
                 *   恒非负，但写成有符号比较才与上游逐位一致。 */
                if ((int32_t)duty_cycle_setpoint > (int32_t)use_current_limit_adjust) {
                    duty_cycle_setpoint = (uint16_t)use_current_limit_adjust;
                }
            }

            if (stall_protection_adjust > 0 && input > 47) {

                duty_cycle_setpoint =
                    (uint16_t)(duty_cycle_setpoint + (uint16_t)(stall_protection_adjust / 10000));
            }
        }
    }
}

/* ------------------------------------------------------------------ *
 * 复位诊断（ESC_RESET_DIAG_ENABLE）—— **2026-10-04：改成存进 RAM，不再发串口**
 *
 * 用途：台架实测每 ≈533ms 就重启一次，但信号超时路径按代码算出来是
 * 4.5s（600ms startup tune + 1s 解锁门槛 + 6×400ms input tune + 0.5s 超时），
 * 两者差 8 倍 —— 靠算时序无法判定复位源。这个函数在每次触发复位前把
 * 关键状态**记进 RAM**，主机复位后发 `status` / `report` 来问。
 *
 * ⚠⚠ 2026-10-04 **不再主动发串口**：CN3 上两颗 MCU 的 RX 并联、TX 经 BAT54
 *   二极管或，两颗都发就叠加成乱码。应答式固件的原则是「没收到请求就不发
 *   一个字节」。以前这里是「先发出去再复位」，两头都不可靠：
 *     · 两颗同时发 → 主机读到的是交叠波形；
 *     · 复位赶不上 → 这一行一个字节都没上线（2026-10-03 踩过，见
 *       board_protection.c 的 escSoftwareReset()）。
 *   存 RAM 让它变得**完整**：报的是上一次复位的真实状态，而不是「输出赶
 *   不赶得及」。
 *
 * ⚠⚠⚠ **为什么这个结构体不能是普通全局变量**（这是本条最容易被推翻的假设）：
 *
 *   任务书的前提是「STC 软复位（SWRST）不清内部 RAM，所以复位前写进去就能
 *   在复位后读回来」。**硬件那半句是对的**（只有上电复位才清 RAM），但
 *   **Keil C251 的启动代码会把它全清一遍**。厂商启动文件
 *   `C251/LIB/START251.A51` 的 `STARTUP1:`（第 187-220 行）在**任何**入口
 *   —— 上电复位、软复位、看门狗复位都一样 —— 无条件执行：
 *
 *       IF EDATALEN <> 0
 *           MOV WR8,#EDATALEN - 1 / CLR A
 *       EDATALOOP: MOV @WR8,R11          ; 清 EDATA[0 .. EDATALEN-1]
 *       IF XDATALEN <> 0
 *           MOV DPTR,#WORD0 XDATASTART
 *       XDATALOOP: MOVX @DPTR,A          ; 清 XDATA[XDATASTART .. +XDATALEN)
 *       IF HDATALEN <> 0
 *       HDATALOOP: MOV @DR12,R11         ; 清 HDATA[HDATASTART .. +HDATALEN)
 *
 *   所以**任何由链接器分配的对象**（`static` / 全局 / xdata / edata）在
 *   `main()` 第一条语句之前就已经是 0 了 —— 无论那之前是软复位还是上电。
 *   这就是为什么本结构体要用**绝对地址 + 指针 cast**：
 *
 *       #define ESC_RESET_DIAG  ((esc_reset_diag_t xdata *)0x7000UL)
 *
 *   0x7000 这个位置**不在** START251 的清理范围内，也不与链接器分配的任何
 *   段重叠。当前 XDATA 只用了 0x415 字节（见 app/Listings/*.map 的
 *   `010415H  FEFFFFH  FDFBEBH  **GAP**`），0x7000 远在其上。
 *   ⚠ 核对方法：`grep 'XDATA' app/Listings/AM32_AI8051U.map`，确认 USED 仍然
 *     远小于 0x7000。若将来 XDATA 用量涨到 0x7000，必须改地址并重新核对。
 *
 *   ⚠ C251 **不支持** `__at`（试过 `diag_t xdata __at(0x7000)`，报
 *     `error C77: invalid or conflicting memory space` + `C25 syntax error`；
 *     也试过 `at 0x7000` 和 `#pragma absolute_addressing`，同样不通）。
 *     指针 cast 是这里唯一可行的写法，实测 0 error 0 warning。
 *
 * `magic` 字段是**必需**的：断电上电时这块 RAM 的内容是随机的，靠 `valid`
 * 一个字节无法区分「上次复位留的记录」和「上电时的随机数」。magic 让两者
 * 无歧义，而且顺带就是「软复位到底保不保留 RAM」的实测判据。
 *
 * 判读（`@1 status` 的 `rst=` 字段）：
 *   rst=1 armed-timeout → 走了「已解锁 + 0.5s 无信号」分支
 *   rst=1 idle-timeout  → 走了「未解锁 + 2s 无信号」分支
 *   rst=0               → 本次上电还没有触发过软复位（或 RAM 没跨复位保留）
 * ------------------------------------------------------------------ */
/* 上电后用来核对「0x7000 有没有被链接器占掉」，见上面的核对方法。
 * ⚠ 这不是编译期检查 —— C251 的 L251 段名是链接期才知道的，映射不到
 *   #error 上。改地址时必须自己看一眼 .map。 */
#define ESC_RESET_DIAG_ADDR   0x7000UL
#define ESC_RESET_DIAG_MAGIC  0xA5U

/* ⚠ 类型与 getter **无条件编译**，只有 escResetDiagDump() 的**记录动作**
 *   受 ESC_RESET_DIAG_ENABLE 门控。理由：debug_uart.c 的 `status` 命令
 *   无条件调用 escResetDiagGet() 并按 `rst=0` 打印；开关关掉时 getter
 *   自然永远返回「没有记录」，不需要调用方写 #if。 */
typedef struct {
    uint8_t  magic;           /* = ESC_RESET_DIAG_MAGIC 才认下面那些字段 */
    uint8_t  valid;           /* 1 = 记着一次真实的软复位 */
    char     reason[20];
    /* ⚠ 这是**快照字段**，不是全局 signaltimeout 的别名：写入的是同名字段，
     *   而源变量是 volatile 的全局量（20kHz 循环累加）。字段本身不需要
     *   volatile —— 它只在 main() 上下文被读写一次。 */
    uint16_t signaltimeout;
    uint8_t  armed;
    uint8_t  cell_count;
    uint16_t battery_voltage;
    uint16_t tenkhzcounter;
} esc_reset_diag_t;

#define ESC_RESET_DIAG    ((esc_reset_diag_t xdata *)ESC_RESET_DIAG_ADDR)

const esc_reset_diag_t *escResetDiagGet(void)
{
    /* magic 不对 = 这块 RAM 里是上电时的随机数（或被链接器占了），
     * 一律按「没有记录」处理，绝不把随机字节当 reason 打到总线上。 */
    if (ESC_RESET_DIAG->magic != ESC_RESET_DIAG_MAGIC) {
        return (const esc_reset_diag_t *)0;
    }
    if (ESC_RESET_DIAG->valid == 0U) {
        return (const esc_reset_diag_t *)0;
    }
    return ESC_RESET_DIAG;
}

#if ESC_RESET_DIAG_ENABLE
static void escResetDiagDump(const char *reason)
{
    uint8_t i;

    ESC_RESET_DIAG->magic = ESC_RESET_DIAG_MAGIC;
    ESC_RESET_DIAG->signaltimeout = signaltimeout;
    ESC_RESET_DIAG->armed = (uint8_t)armed;
    ESC_RESET_DIAG->cell_count = (uint8_t)cell_count;
    ESC_RESET_DIAG->battery_voltage = battery_voltage;
    ESC_RESET_DIAG->tenkhzcounter = tenkhzcounter;

    /* ⚠ 手工拷贝并**强制补 '\0'**：reason 传进来的是字符串字面量，
     *   长度必须夹在 19 字节内。下面那次显式赋值保证数组里一定有一个
     *   '\0'，哪怕 reason 正好 19 字节且无结尾。 */
    for (i = 0; i < 19U; i++) {
        ESC_RESET_DIAG->reason[i] = (char)reason[i];
        if (reason[i] == '\0') {
            break;
        }
    }
    ESC_RESET_DIAG->reason[19] = '\0';
    ESC_RESET_DIAG->valid = 1U;
}
#else
/* ⚠ 关闭分支写成 `do { } while (0)` 而不是 `((void)(reason))`。
 *
 *   C251 对 `((void)(<字面量>))` 报 warning C138，production 档有两个调用点
 *   （armed-timeout / idle-timeout），正好两条。理由与 targets.h 里
 *   ESC_BOOT_STEP 的关闭分支完全相同，那里记录了为什么 `((void)0)` 与
 *   逗号表达式两条路都不通。
 *
 *   代价：`reason` 不再被求值也不再做类型检查。两个调用点传的都是本文件里
 *   的字符串字面量，没有副作用会丢。
 *   ⚠ 若将来加一个传变量或传副作用表达式的调用点，这里会静默接受。 */
#define escResetDiagDump(reason)    do { } while (0)
#endif

/*===========================================================================
 *=========================== tenKhzRoutine =============================
 * 上游 docs/ref/AM32/Src/main.c:1353-1572（注释写的是 20kHz）
 * - 删掉 USE_LED_STRIP / USE_RGB_LED
 * - duty_cycle × tim1_arr 的 5 处乘法显式升到 32 位（C209 现场之三，
 *   这是**最严重**的一处：2000 × 1665 = 3,330,000）
 *===========================================================================*/

void tenKhzRoutine(void)
{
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
                    if (armed_timeout_count > LOOP_FREQUENCY_HZ) { /* one second */
                        if (zero_input_count > 30) {
                            armed = 1;
                            if ((cell_count == 0) && eepromBuffer.eeppack.low_voltage_cut_off == 1) {
                                cell_count = (char)(battery_voltage / 370);
                                {
                                    int i;
                                    for (i = 0; i < cell_count; i++) {
                                        playInputTune();
                                        delayMillis(100);
                                        RELOAD_WATCHDOG_COUNTER();
                                    }
                                }
                            } else {
                                playInputTune();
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
        if (telem_ms_count > ((uint32_t)(telemetry_interval_ms - 1 + eepromBuffer.eeppack.telemetry_on_interval) * 20)) {
            /* telemetry_on_interval = 1 is a boolean, but it can also be 2 or
             * more to indicate an identifier. By making the interval just
             * slightly different with an unique identifier, we can guarantee
             * that many ESCs can communicate on just one signal. */
            send_telemetry = 1;
            telem_ms_count = 0;
        }
    }

    if (!stepper_sine) {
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

        if (one_khz_loop_counter > PID_LOOP_DIVIDER) { /* 1khz PID loop */
            PROCESS_ADC_FLAG = 1; /* set flag to do new adc read at lower priority */
            one_khz_loop_counter = 0;
            if (use_current_limit && running) {
                /* ⚠ 上游写 `eepromBuffer.limits.current * 2 * 100`（无符号 int
                 *   提升）；在 C251 的 16 位 int 里 limits.current > 163 就回绕。
                 *   显式升到 32 位 = 上游在 ARM 上的结果。⚠ 量纲是上游自己的
                 *   （setpoint 用 ×2×100，measurement 用 ×100），**不许顺手修正**。*/
                use_current_limit_adjust = (int16_t)(use_current_limit_adjust -
                                                     (int16_t)(doPidCalculations(
                                                         &currentPid, actual_current,
                                                         (int32_t)eepromBuffer.eeppack.limits.current * 2 * 100) / 10000));
                if (use_current_limit_adjust < (int16_t)minimum_duty_cycle) {
                    use_current_limit_adjust = (int16_t)minimum_duty_cycle;
                }
                if (use_current_limit_adjust > 2000) {
                    use_current_limit_adjust = 2000;
                }
            }
            if (eepromBuffer.eeppack.stall_protection && running) {
                /* this boosts throttle as the rpm gets lower, for crawlers
                 * and rc cars only, do not use for multirotors. */
                stall_protection_adjust += doPidCalculations(&stallPid, commutation_interval,
                                                             stall_protect_target_interval);
                if (stall_protection_adjust > 150L * 10000L) {
                    stall_protection_adjust = 150L * 10000L;
                }
                if (stall_protection_adjust <= 0) {
                    stall_protection_adjust = 0;
                }
            }
            if (use_speed_control_loop && running) {
                input_override += doPidCalculations(&speedPid, e_com_time, target_e_com_time);
                if (input_override > 2047L * 10000L) {
                    input_override = 2047L * 10000L;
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
            {
                uint16_t voltage_based_max_change = (uint16_t)map(battery_voltage, 800, 2200, 10, 1);

                if (average_interval > 200) {
                    max_duty_cycle_change = voltage_based_max_change;
                } else {
                    max_duty_cycle_change = (uint8_t)(voltage_based_max_change * 3);
                }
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
            if ((duty_cycle - last_duty_cycle) > max_duty_cycle_change) {
                duty_cycle = (uint16_t)(last_duty_cycle + max_duty_cycle_change);

            }
            if ((last_duty_cycle - duty_cycle) > max_duty_cycle_change) {
                duty_cycle = (uint16_t)(last_duty_cycle - max_duty_cycle_change);
            }
        } else {
            duty_cycle = last_duty_cycle;
        }

        if ((armed && running) && input > 47) {
            if (zero_throttle_brake_active) {
                zero_throttle_brake_active = 0;
                temp_comp_pwm = eepromBuffer.eeppack.comp_pwm;
            } else {
                adjusted_duty_cycle = (uint16_t)((((uint32_t)duty_cycle * (uint32_t)tim1_arr) / 2000UL) + 1UL);
            }
        } else {
            if (running && input < 47) { /* brake on zero throttle behavior while motor is still rotating */
                if (eepromBuffer.eeppack.brake_on_zero_throttle == 1) {   /* coast on 0 throttle */
                    temp_comp_pwm = 0;                                   /* tracks rpm until stopped */
                    zero_throttle_brake_active = 1;
                }
                if (eepromBuffer.eeppack.brake_on_zero_throttle == 2) {   /* motor brake on 0 throttle */
                    temp_comp_pwm = 1;                                   /* tracks rpm until stopped */
                    zero_throttle_brake_active = 1;
                }
                if ((eepromBuffer.eeppack.brake_on_zero_throttle > 2) &&
                    (eepromBuffer.eeppack.brake_on_zero_throttle < 10)) {
                    /* brake on 0 throttle after 2 + x seconds */
                    if (zero_throttle_brake_active == 0) {
                        brake_countdown = (uint8_t)(eepromBuffer.eeppack.brake_on_zero_throttle - 2);
                        tenkhzcounter = 10000;
                    }
                    if ((brake_countdown == 0) && (zero_throttle_brake_active == 1)) {
                        zero_crosses = 0;   /* after countdown forces the brake on stop behavior */
                        running = 0;        /* stops tracking rpm */
                    }
                    zero_throttle_brake_active = 1;
                }
                adjusted_duty_cycle = (uint16_t)(((uint32_t)duty_cycle * (uint32_t)tim1_arr) / 2000UL);
            } else {  /* input less than 47 and not running, normal brake on stop behavior */
                if (prop_brake_active) {
                    adjusted_duty_cycle =
                        (uint16_t)((uint32_t)tim1_arr -
                                    (((uint32_t)prop_brake_duty_cycle * (uint32_t)tim1_arr) / 2000UL));
                } else {
                    if ((eepromBuffer.eeppack.brake_on_stop == 2) && armed) { /* require arming for active brake */
                        comStep(2);
                        adjusted_duty_cycle = (uint16_t)(DEAD_TIME +
                                                          ((((uint32_t)eepromBuffer.eeppack.active_brake_power *
                                                             (uint32_t)tim1_arr) / 2000UL) * 10UL));
                    } else {
                        adjusted_duty_cycle = (uint16_t)(((uint32_t)duty_cycle * (uint32_t)tim1_arr) / 2000UL);
                    }
                }
            }
        }
        last_duty_cycle = duty_cycle;
        SET_AUTO_RELOAD_PWM(tim1_arr);
        SET_DUTY_CYCLE_ALL(adjusted_duty_cycle);
    }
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
    /* 上游 docs/ref/AM32/Src/main.c:1570 的生效分支（FIXED_DUTY_MODE /
     * FIXED_SPEED_MODE 都没定义，走的就是这个 #else）。
     *
     * ⚠⚠ 这一行**曾经被误删**，后果是信号丢失看门狗永久失效：
     *   上面那个 #if 块不参与编译，于是整个工程没有任何可达的
     *   `signaltimeout++`。而 signaltimeout 只会被清零
     *   （esc_serial.c 收到合法帧时、sounds.c 每次播音时），
     *   永远到不了 main() 里的两个判据：
     *     main.c:1802  > LOOP_FREQUENCY_HZ>>1  (0.5s, 已解锁)
     *     main.c:1813  > LOOP_FREQUENCY_HZ<<1  (2s,  未解锁)
     *   ⇒ 拔掉飞控 = 电调带着最后一帧的 newinput **一直转**，
     *     不卸载、不复位、不播报。对六旋翼就是飞离。
     *   顺带说明：本工程 main() 里那两处判据原封不动地留着（上游的），
     *   注释也把「不能无条件清 signaltimeout」写得很清楚 ——
     *   唯独自增被删了，于是注释里自己写的失效场景变成 100% 必然。 */
    signaltimeout++;
#endif
}

/* processDshot —— 上游 docs/ref/AM32/Src/main.c:1574-1590，逐字保留。
 * 最后一行 setInput() 是本板节流的注入点（newinput → adjusted_input →
 * input → duty_cycle_setpoint），一行都不能动。 */
void processDshot(void)
{
    if (compute_dshot_flag == 1) {
        computeDshotDMA();
        compute_dshot_flag = 0;
    }
    if (compute_dshot_flag == 2) {
        if (e_com_time > 65535) { /* beyond dshot range */
            make_dshot_package(65535);
        } else {
            make_dshot_package((uint16_t)e_com_time);
        }
        compute_dshot_flag = 0;
        return;
    }
    setInput();
}

/*===========================================================================
 *=========================== 正弦 / 轮询 =============================
 * 上游 docs/ref/AM32/Src/main.c:1592-1684
 *===========================================================================*/

/* advanceincrement —— 上游 docs/ref/AM32/Src/main.c:1592-1633
 * 删掉 #ifdef GIMBAL_MODE 分支。
 * ⚠⚠ C209 现场之四：`(2 * pwmSin[..] + gate_drive_offset) * TIMER1_MAX_ARR`
 *   = 395 × 1665 = 657,675，在 16 位里回绕成 2923（÷2000 得 1 而不是 328），
 *   正弦步进会完全错。显式升到 32 位。 */
void advanceincrement(void)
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
    /* ⚠⚠ C209 现场之四：`(2 * pwmSin[..] + gate_drive_offset) * TIMER1_MAX_ARR`
     *   = 395 × 1665 = 657,675，在 16 位里回绕成 2923（÷2000 得 1 而不是 328），
     *   正弦步进会完全错。显式升到 32 位。
     *   括号分组与上游逐字对应：`((X + off) * ARR / 2000) * power / 10`
     *   （乘除同级、从左到右）。C251 对原来那一行超长的嵌套 cast 解析不了，
     *   所以拆成中间变量 —— 算式本身没变。 */
    {
        uint32_t v;
        uint32_t power = (uint32_t)eepromBuffer.eeppack.sine_mode_power;

        v = ((((uint32_t)(2 * pwmSin[phase_A_position] / SINE_DIVIDER)) +
               (uint32_t)gate_drive_offset) * (uint32_t)TIMER1_MAX_ARR) / 2000UL;
        setPWMCompare1((uint16_t)((v * power) / 10UL));

        v = ((((uint32_t)(2 * pwmSin[phase_B_position] / SINE_DIVIDER)) +
               (uint32_t)gate_drive_offset) * (uint32_t)TIMER1_MAX_ARR) / 2000UL;
        setPWMCompare2((uint16_t)((v * power) / 10UL));

        v = ((((uint32_t)(2 * pwmSin[phase_C_position] / SINE_DIVIDER)) +
               (uint32_t)gate_drive_offset) * (uint32_t)TIMER1_MAX_ARR) / 2000UL;
        setPWMCompare3((uint16_t)((v * power) / 10UL));
    }
}

/* zcfoundroutine —— 上游 docs/ref/AM32/Src/main.c:1635-1684
 *
 * 这里有一处**新增**（不是替换，之前的注释说反了，已更正）：
 * 上游此处有 4 个厂商分支写 COM_TIMER 的预装值
 *   #ifdef MCU_GDE23  TIMER_CAR(COM_TIMER) = waitTime;
 *   #ifdef STMICRO    COM_TIMER->ARR     = waitTime;
 *   #ifdef MCU_AT32   COM_TIMER->pr      = waitTime;
 *   #ifdef NXP        COM_TIMER->MR[0]   = waitTime;
 * 本工程对应的 target 只定义 WCH，这 4 个**全不生效，上游此处编译出来
 * 是空的**。我们补了一次 TMR0 预装 `COM_TIMER_COUNT(waitTime)`
 * 以对齐 STM32/NXP 的行为。
 *
 * 实测为**惰性**，无行为影响：轮询路径下 ET0 恒为 0
 *（startMotor() 只调 enableCompInterrupts()，不碰换相定时器中断；
 *  PeriodElapsedCallback 里的 DISABLE_COM_TIMER_INT 在轮询期不执行），
 * TMR0 在跑但中断是关的；而切到中断模式时 interruptRoutine() 的
 * SET_AND_ENABLE_COM_INT(waitTime+1) 会立刻覆盖这个预装值。
 *
 * 删掉 #ifdef NO_POLLING_START 分支。 */
void zcfoundroutine(void)
{ /* only used in polling mode, blocking routine. */
    thiszctime = INTERVAL_TIMER_COUNT();
    SET_INTERVAL_TIMER_COUNT(0);
    /* ⚠ C209 现场之五：thiszctime + 3 * commutation_interval，
     *   3×9000 = 27000 已接近 32767，+thiszctime 必然回绕。升到 32 位。 */
    commutation_interval = (uint16_t)(((uint32_t)thiszctime +
                                       ((3UL * (uint32_t)commutation_interval))) / 4UL);
    advance = (uint16_t)(((uint32_t)temp_advance * (uint32_t)commutation_interval) >> 6);
    waitTime = (uint16_t)((int32_t)(commutation_interval / 2) - (int32_t)advance);
    /* 显式升到 32 位比较：INTERVAL_TIMER_COUNT() 是 uint16_t。
     * ⚠ 前一版注释说「不加这个 cast 结果会不同」——**那是错的**：C 的整型
     *   提升规则下，uint16_t 在 int 表示不下时提升为 unsigned int，
     *   所以 `(uint16_t)a < (uint16_t)b` 本身就按无符号比较，和显式
     *   `(uint32_t)` 一样。cast 保留（意图更明确、不依赖读者记得这条
     *   规则），但它**不是**正确性所必需。 */
    while ((uint32_t)INTERVAL_TIMER_COUNT() < (uint32_t)waitTime) {
        if (zero_crosses < 5) {
            break;
        }
    }
    COM_TIMER_COUNT(waitTime);

    commutate();
    bemfcounter = 0;
    bad_count = 0;

    zero_crosses++;
    if (eepromBuffer.eeppack.stall_protection || eepromBuffer.eeppack.rc_car_reverse) {
        if (zero_crosses >= 20 && commutation_interval <= 2000) {
            old_routine = 0;
            enableCompInterrupts();
        }
    } else {
        if (commutation_interval < polling_mode_changeover) {
            old_routine = 0;
            enableCompInterrupts();
        }
    }
}

/*===========================================================================
 *================================ main =================================
 * 上游 docs/ref/AM32/Src/main.c:1795-2406
 * 删除：checkDeviceInfo()、版本回写 + saveEEpromSettings()、
 *       USE_LED_STRIP / USE_RGB_LED / USE_CRSF_INPUT / BRUSHED_MODE /
 *       GIMBAL_MODE / USE_CUSTOM_LED / runBrushedLoop() / DroneCAN /
 *       NVIC_SetPriority 块（见下面 §5.2.7 的替换）
 *===========================================================================*/

int main(void)
{
    /* ⚠ 必须声明在所有语句之前：C251 是严格 C89，函数体内一旦出现语句，
     *   后面再写声明会报 error C25（并连带报出一串假的 C53 重定义）。
     *   启动轨迹的「主循环已转一圈」标记 —— 只在第一圈置位，
     *   曾经误放在循环体里每圈发，实测直接刷出满屏 '888888…'。 */
    static uint8_t boot_step8_done = 0U;

#if ESC_BRINGUP_LED
    /* initAfterJump() normally 才会把 EAXFR(P_SW2.7) 置 1；但第一个
     * 信标必须早于 initAfterJump()，因此这里先打开扩展 SFR 访问。
     * GPIO_Mode_Out_PP() 不只写 PnM0/PnM1，还会写 PnPD/PnPU/PnSR 等
     * 0x7EFE.. 扩展寄存器。EAXFR 未开时这些写入会被硬件丢弃，代码继续
     * 执行却没有任何编译错误，P3.0/P3.1/P4.1 就会保持复位态高电平。
     * 这是 AM32 早期信标路径与 Seekfree 普通 main() 的关键顺序差异。 */
    EAXFR = 1;

    /* P3.0/P3.1 先配好，后面每一处信标都同时驱动 LED 和 P3.1。 */
    escHeartbeatInit();

    /* 阶段信标 1：能走到这一行就说明复位向量、START251 启动代码、
     * main() 入口全对。LED 一个短闪都没有时，这就是唯一的基准点。 */
    escBringupBeacon(1);

#endif
    initAfterJump();

#if ESC_IMAGE_ISOLATED_UART_LOOP

/*=======================================================================
 * 隔离串口 profile（uart-bringup / uart-bringup-p1 / uart-bringup-probe /
 * softtest-1 / softtest-2）
 *
 * 契约（app/Inc/esc_image_profile.h 的 5.2/5.3 已在编译期挡住违反它的组合）：
 * **这一段绝不初始化任何 AM32 电机外设** —— 不碰 PWM / ADC / 比较器 /
 * 换相定时器，也不开总中断。所以下面每一个入口要么就地跑一个永不返回的
 * 串口回路，要么逐行照抄 service 的启动序列然后改跑串口回路。
 *=======================================================================*/
#if ESC_UART_SOFT_TEST == 1
    /* 级别 1：最小环境。只装时钟 + 调试口，不初始化任何其它外设。 */
    driverDisable();
    configSystemClock();
    softUartTestRun();
#elif ESC_UART_SOFT_TEST >= 2
    /* 级别 2：service 启动序列的**忠实子集** —— 从 initAfterJump() 一直
     * 走到 escSerialBootReport()，一步不差；唯一差别是之后不进
     * AM32 电机主循环，改跑串口轮询回路。
     *
     * ⚠⚠ 这里必须**逐行照抄**下面 #else 分支的启动序列，不要图省事只写
     *   initCorePeripherals()。第二版就是只调了它就被误判成「软件 UART
     *   与 20kHz 循环冲突」：20kHz 中断一开就会跑 tenKhzRoutine()，
     *   而它要读 eepromBuffer —— loadEEpromSettings() 还没跑，
     *   读的是未初始化数据。脚手架缺陷，不是被测代码的缺陷。
     *
     *   教训：二分镜像必须是目标镜像的真子集，否则测的是脚手架。见
     *   .skills/bisect-image-must-be-true-subset.md。
     *   ⚠ 也正因为如此，profile 头里这一档的开关与 service 档一致
     *   （控制台 / 运行期配置都是 1），它是 service 的子集而不是
     *   production 的。 */
    initCorePeripherals();
    enableCorePeripherals();
    runtimeConfigLoad();
    loadEEpromSettings();
    /* ⚠ 2026-10-04：原来这里有一句 `debugUartWriteText("AM32 debug UART
     * ready\r\n")`，**删掉了**。它原来的作用是「不用主机做任何事就能证明
     * 固件跑了」，但 CN3 上两颗 MCU 的 TX 经 BAT54 二极管或，两颗都发就叠加
     * 成乱码，主机一行也读不出来 —— 正好把要证明的事情又证明不了。
     * 现在由主机发一行命令、拿到应答来证明同样的事（`HS ... echo=`
     * 同时证明 RX 收到且 TX 真的在驱动），而且是**点名某一片**的，
     * 不存在叠加。 */
    escSerialBootReport();
    softUartTestRun();
#else
    /* 硬件 UART1 归位 P3.0/P3.1（或留在 P1.6/P1.7）的最小自检，永不返回。
     *
     * ⚠⚠ 必须自己调 configSystemClock()：它平时是在 initCorePeripherals()
     *   里面调的，而 initAfterJump() 只设了 IAP_TPS。跳过
     *   initCorePeripherals() 就等于跳过时钟配置，CPU 会停在复位默认的
     *   内部时钟上 —— 那时 TM4PS=39 算出来的 1ms 不是 1ms，
     *   按 40MHz 算出来的 UART 波特率也是错的，整个自检就没有意义。
     *   configSystemClock() 内部在晶振起不来时会停住不进主循环，
     *   所以「一个字都没收到」也能顺带说明晶振没振。
     *
     * driverDisable() 同样保留：功率级的 EN 经 R17 下拉，但先把 P3.5
     * 切成推挽输出低，压缩「固件还没跑到」这段窗口。
     *
     * 看门狗不需要喂：IWDG_Init() 也在 initCorePeripherals() 里面，
     * 本镜像根本没走到那一步。
     *
     * 不初始化 PWM/ADC/比较器/换相定时器，也不开放任何中断，
     * 所以本镜像只能验串口，不能飞、不能解锁、不能转电机。 */
    driverDisable();
    configSystemClock();
    uartBringupRun();
#endif

    /* 上面三个入口都不返回。这一段不是「兜底」也不是「死代码」：
     * 它让 main() 在隔离档下没有「掉出末尾」的路径，从而
     * 「隔离档绝不会往下走到 AM32 启动序列」成为一条**编译期**事实，
     * 而不是靠「那个函数恰好不返回」这种运行期约定。
     *
     * ⚠ 不能写成空的 `for (;;) { }`：C251 会把计数器的初始化与末次自增
     *   都判成死赋值，报 C183 并把整个循环优化掉（见 board_gpio.c 的
     *   beaconDelay 注释）。_nop_() 是真指令，优化器删不掉。
     *   喂狗是安全的：CLR_WDT 在看门狗未配置时无副作用（beaconDelay 的
     *   阶段 1 就是这么用的）。 */
    for (;;) {
        _nop_();
        RELOAD_WATCHDOG_COUNTER();
    }

#else  /* !ESC_IMAGE_ISOLATED_UART_LOOP —— 正常档 */

/*=======================================================================
 * 正常档：production / service / bench / full-bringup
 *
 * 这一段是**一条线性路径**，顺序固定，不再按 profile 分叉。哪个 profile
 * 走不走某一步，只由该步骤内部自己的 `#if` 决定（下面每一步都标了）。
 *
 *   initAfterJump();          ← 上面，对所有 profile 共用
 *   initCorePeripherals();    ← 所有正常档
 *   enableCorePeripherals();  ← 所有正常档
 *   runtimeConfigLoad();      ← ESC_RUNTIME_CONFIG_ENABLE（service 及以上）
 *   loadEEpromSettings();     ← 所有正常档
 *   escSerialBootReport();    ← ESC_DEBUG_UART_ENABLE（service 及以上）
 *   ...AM32 参数修正 + playStartupTune()...
 *   while (1) { debugUartPoll(); ... }   ← debugUartPoll 仅 ESC_DEBUG_UART_ENABLE
 *
 * ⚠ production 档走的是**同一条**路径，只是那三个诊断步骤被编译掉了。
 *   刻意不写两条独立的启动序列：两处序列一旦开始分叉，「production 少了
 *   哪一步」就会变成一个只能靠人记住的事实 —— 而这正是本任务要消灭的。
 *=======================================================================*/
    initCorePeripherals();
    /* ⚠ 2026-10-04 删掉了两行**每次上电无条件发出**的输出：
     *     debugUartWriteText("AM32 debug UART ready\r\n");
     *     debugUartWriteText("RSTCAUSE wdt="); ... escResetCauseWdtFlag()
     *   理由同上：CN3 是两颗 MCU 共享的，任何无条件发出的字节都会与另一片
     *   叠加成乱码。复位原因（wdt=0 软件复位 / wdt=1 看门狗或上电）改由
     *   `@1 ping` 的 `rst=` 字段回答 —— 主机点名问，拿到的是**这一片**的答案。 */
#if ESC_BRINGUP_LED
    escBringupBeacon(2);          /* 晶振起振 + 定时器/PWM/ADC/UART 就绪 */
#endif
    enableCorePeripherals();
    ESC_BOOT_STEP('2');
#if ESC_RUNTIME_CONFIG_ENABLE
    /* 只在运行期配置开启的 profile（service / bench / full-bringup /
     * softtest-2）执行。production 不读 Flash —— 节点号恒为编译期的
     * ESC_NODE_ADDRESS（runtime_config.c 的桩分支）。 */
    runtimeConfigLoad();
#endif
    ESC_BOOT_STEP('3');
    loadEEpromSettings();
    ESC_BOOT_STEP('4');

    /* 上电自检报告。**2026-10-04：不再发总线，改为填进 RAM 缓冲**，
     * 主机用 `@1 report` 来问（实现见 app/Src/esc_serial.c）。
     * 目的是把「烧进去跑没跑」和「跑起来但哪一步不对」区分开。
     *
     * 为什么需要：本工程没有 bootloader（STC-ISP 直烧 0xFF0000），
     * 板上又没有 bootloader 状态脚或心跳灯。烧完一片空白板子之后，
     * 「什么都没发生」至少有五种可能，猜不出来：
     *   1. 根本没烧进去
     *   2. 烧进去了但 BSL 因 P3.0/P3.1 拉低而卡在下载模式
     *   3. 晶振没起振（configSystemClock 会在那停住刷故障灯，不进到这里）
     *   4. nFAULT 上电即低，功率级锁死
     *   5. 进了主循环但控制总线上没收到飞控帧
     * 这一行一次把 2/4/5 分开，剩下 1/3 靠 `@1 ping` 有没有应答和
     * LED 闪烁判断。
     *
     * ⚠⚠ 存 RAM 比「发出去」还有一个好处：它报的是**本次上电**的真实状态。
     *   以前那行是开机几毫秒内抢着发的，两颗 MCU 的 TX 经 BAT54 二极管或
     *   叠加，主机在 CN3 上根本读不出来；改成应答式之后，主机发 `@1 report`
     *   拿到的是**点名那一片**的答案，不可能被另一片污染。
     *
     * ⚠ 门控跟着 ESC_DEBUG_UART_ENABLE 走：只有编入了控制台的 profile 才需要
     *   这份报告，因为只有它能被 `@1 report` 取走。production 里它既没人读，
     *   又要占 128 字节 xdata + 一段格式化代码，所以整块都不生成。 */
#if ESC_DEBUG_UART_ENABLE
    escSerialBootReport();
#endif
    ESC_BOOT_STEP('5');
#if ESC_BRINGUP_LED
    escBringupBeacon(3);          /* 参数载入 + 控制总线自检报告已发出 */
#endif

    /* ⚠ 栅极驱动硬保护（硬件层）：nFAULT(P3.3) 任一时刻为低就
     *   allOff() + 拉低 ENABLE + **锁死不再自动重启**。driverFaultPresent()
     *   幂等，锁存后恒返回 1，所以在 while(1) 顶部每圈查一次是安全的。
     *   上游与 Icey 都没有这一步 —— 上游硬件没有 nFAULT 输入脚。
     *   放主循环而不是 20kHz 中断：主循环一圈只有几微秒，响应同样「立刻」，
     *   但不会把 nFAULT 的读端口 + 判据塞进本来就超预算的中断里。
     *   ESC_POWER_STAGE_ENABLE == 0（AM32 之外的三个 target）时
     *   driverEnable() 根本不会被调用，电机永远不动。 */
    if (driverFaultPresent()) {
        /* allOff() + driverDisable() 已由 driverFaultPresent() 在跳变时做过，
         * 这里只把软件状态归零一次（已归零过就不再重复写，省掉每圈 4 次写）。 */
        if (armed || running || input) {
            armed = 0;
            running = 0;
            input = 0;
            duty_cycle_setpoint = 0;
        }
    }

    /* 上游的「版本回写 + saveEEpromSettings()」整段删除（契约 C-02）：
     * 参数是编译期常量，saveEEpromSettings() 是空函数，留着只是空转，
     * 而且会在 main() 开头白白多花一次结构体比较。 */

    if (eepromBuffer.eeppack.dir_reversed == 1) {
        forward = 0;
    } else {
        forward = 1;
    }
    tim1_arr = TIMER1_MAX_ARR;
    if (!eepromBuffer.eeppack.comp_pwm) {
        eepromBuffer.eeppack.use_sine_start = 0; /* sine start requires complementary pwm. */
    }

    if (eepromBuffer.eeppack.rc_car_reverse) { /* overrides a whole lot of things! */
        throttle_max_at_low_rpm = 1000;
        eepromBuffer.eeppack.bi_direction = 1;
        eepromBuffer.eeppack.use_sine_start = 0;
        low_rpm_throttle_limit = 1;
        eepromBuffer.eeppack.variable_pwm = 0;
        eepromBuffer.eeppack.brake_on_zero_throttle = 0;
        eepromBuffer.eeppack.comp_pwm = 0;
        temp_comp_pwm = 0;
        eepromBuffer.eeppack.stuck_rotor_protection = 0;
        minimum_duty_cycle = (uint16_t)(minimum_duty_cycle + 50);
        stall_protect_minimum_duty = (uint16_t)(stall_protect_minimum_duty + 50);
        min_startup_duty = (uint16_t)(min_startup_duty + 50);
    }

    ESC_BOOT_STEP('6');
    playStartupTune();
    ESC_BOOT_STEP('7');
    zero_input_count = 0;
    RELOAD_WATCHDOG_COUNTER();

#ifdef USE_ADC_INPUT
    /* 节流来自控制串口：直接置 inputSet = 1，跳过上游的
     * receiveDshotDma() / drive_by_rpm 检测。newinput 由
     * escSerialPoll() 在主循环里写。 */
    armed_count_threshold = 5000;
    inputSet = 1;
#endif

    setInputPullUp();

    /* 阶段信标 4：到这里中断全开、ESC 控制逻辑即将开始跑。打完把 P4.1
     * 交还比较器，LED 恢复成「比较器输出指示灯」的正常语义（之后静态
     * 亮或灭都是正常的）。 */
#if ESC_BRINGUP_LED
    escBringupBeacon(4);
    CMP_Init();                   /* 前面被推迟到此刻，见 board_init.c */
#endif

    while (1) {
#if ESC_DEBUG_UART_ENABLE
        /* ⚠ 2026-10-04：这一圈原来还有 `debugUartService()`（1 Hz 信标的发送
         *   端），**删掉了**。信标本身就是「没收到请求就发字节」，与应答式
         *   固件的前提直接冲突。同一文件里的 debugUartTick()（20kHz 中断里的
         *   1 Hz 计数器）也一并删除，见 stc8051u_it.c。
         *   现在这一圈是固件**唯一**可能发出字节的地方，而且只在
         *   debugUartPoll() 真的收到一行命令时。 */
        debugUartPoll();
#endif
        /* ⚠⚠ 步骤 8 只在主循环**第一圈**发。
         * 原来它放在循环体里每圈都发，实测直接刷出满屏 '888888…'，
         * 把调试口彻底堵死、还严重拖慢主循环 —— 而它本来的用途只是
         * 「确认主循环转起来了」，第一圈之后就完全没意义了。 */
        if (boot_step8_done == 0U) {
            boot_step8_done = 1U;
            ESC_BOOT_STEP('8');
        }
        motorTestPoll();
        /* e_com_time = 6 个换相间隔之和 / 2。
         * ⚠ C209 现场之六：六个 uint16_t 在 C251 里先提升到 16 位 int 再相加，
         *   6 × 2000µs = 12000 勉强够，6 × 9000µs = 54000 直接回绕。
         *   显式把第一个操作数升到 32 位，整条链就是 32 位运算。 */
        e_com_time = (int32_t)(((uint32_t)commutation_intervals[0] + commutation_intervals[1] +
                                commutation_intervals[2] + commutation_intervals[3] +
                                commutation_intervals[4] + commutation_intervals[5]) + 4UL) >> 1;

#if defined(FIXED_DUTY_MODE) || defined(FIXED_SPEED_MODE)
        setInput();
#endif

#ifdef NEED_INPUT_READY
        if (input_ready) {
            processDshot();
            input_ready = 0;
        }
#endif
        if (motorTestIsActive()) {
            setInput();
        }
        if (zero_crosses < 5) {
            if (eepromBuffer.eeppack.bi_direction) {
                min_bemf_counts_up = (uint8_t)(TARGET_MIN_BEMF_COUNTS + 1);
                min_bemf_counts_down = (uint8_t)(TARGET_MIN_BEMF_COUNTS + 1);
            } else {
                min_bemf_counts_up = (uint8_t)(TARGET_MIN_BEMF_COUNTS * 2);
                min_bemf_counts_down = (uint8_t)(TARGET_MIN_BEMF_COUNTS * 2);
            }
        } else {
            min_bemf_counts_up = TARGET_MIN_BEMF_COUNTS;
            min_bemf_counts_down = TARGET_MIN_BEMF_COUNTS;
        }

        RELOAD_WATCHDOG_COUNTER();

        if (eepromBuffer.eeppack.variable_pwm == 1) { /* uses range defined by pwm frequency setting */
            tim1_arr = (uint16_t)map(commutation_interval, 96, 200,
                                     (TIMER1_MAX_ARR / 2), TIMER1_MAX_ARR);
        }
        if (eepromBuffer.eeppack.variable_pwm == 2) {   /* uses automatic range   */
            /* ⚠⚠⚠ **未标定，禁止启用 variable_pwm = 2。**
             *
             * 这里的系数 11.3 是这么来的（整条推导链都建立在两个未经验证
             * 的前提上，审计已判定为不可信）：
             *   上游写的是 `average_interval * (CPU_FREQUENCY_MHZ/9)`，
             *   这个表达式本身就是「随主频缩放」的，也就是说**它假定主频
             *   就是它自己跑的那个 target 的主频**，换个主频直接照抄必然错。
             *   本工程把它换算成了与频率无关的形式：
             *     系数 = f₀/9 × NOMINAL_PWM / (CPU_FREQUENCY_MHZ × 1e6)
             *   但 f₀ 取多少？两种取法差 2.26 倍：
             *     f₀ = 170MHz → 18.9 × 24000/40000 = 11.3   （下面用的）
             *     f₀ =  48MHz →  5.3 × 24000/48000 =  2.65
             *   48 那个不是假设 —— 上游唯一一个 48MHz 的 target
             *   （AIRBOT_V203 / MCU_CH32V203，targets.h:5645）实际编译出来
             *   就是 `average_interval * 5`。
             *
             * **所以本系数两个候选值都没有实测支撑，取 11.3 是猜的。**
             * 与其给一个假精确的数字，不如标红。
             *
             * 正确做法（台架实测，一次就能定死）：
             *   1. 先开 variable_pwm = 1（该分支**没有**被重推，直接用
             *      TIMER1_MAX_ARR，系数是对的），示波器量实际 PWM 频率，
             *      记为 f_measured。
             *   2. variable_pwm = 2 的用途是「换相越快、PWM 频率越低以限
             *      开关损耗」，目标是比 (1) 低若干倍。按目标比例定本系数。
             *   3. 定完把上面的推导链改成实测记录。
             *
             * 出厂 default_settings[21] variable_pwm = 0，所以本段默认
             * **不执行**。要启用先做完上面三步。 */
            if (average_interval < 250 && average_interval > 100) {
                tim1_arr = (uint16_t)((uint32_t)average_interval * 113UL / 10UL);
            }
            if (average_interval < 100 && average_interval > 0) {
                tim1_arr = (uint16_t)(100UL * 113UL / 10UL);
            }
            if ((average_interval >= 250) || (average_interval == 0)) {
                tim1_arr = (uint16_t)(250UL * 113UL / 10UL);
            }
        }
        if (signaltimeout > (LOOP_FREQUENCY_HZ >> 1)) { /* half second timeout when armed; */
            if (armed) {
                escResetDiagDump("armed-timeout");
                allOff();
                armed = 0;
                input = 0;
                inputSet = 0;
                zero_input_count = 0;
                SET_DUTY_CYCLE_ALL(0);
                resetInputCaptureTimer();
                NVIC_SystemReset();
            }
            if (signaltimeout > (LOOP_FREQUENCY_HZ << 1)) { /* 2 second when not armed */
                escResetDiagDump("idle-timeout");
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

        if (tenkhzcounter > LOOP_FREQUENCY_HZ) { /* 1s sample interval 10000 */
            /* ⚠ C209 现场之七：上游写 (actual_current << 16)。actual_current 是
             *   int16_t，在 ARM 上 `int << 16` 合法（int 32 位）；C251 的 int
             *   只有 16 位，左移 16 位是未定义行为（实际得 0）。
             *   显式升到 int32_t。 */
            consumed_current += ((int32_t)actual_current << 16) / 360;
            tenkhzcounter = 0;
            if (brake_countdown > 0) {
                brake_countdown--;
            }
        }

        if ((zero_crosses > 1000) || (adjusted_input == 0)) {
            bemf_timeout_happened = 0;
        }
        if (zero_crosses > 100 && adjusted_input < 200) {
            bemf_timeout_happened = 0;
        }
        if (eepromBuffer.eeppack.use_sine_start && adjusted_input < 160) {
            bemf_timeout_happened = 0;
        }

        /* ⚠ crawler_mode 分支整个删除（设计书 §5.3）。上游 default
         *   crawler_mode = 0，所以恒走 else：
         *     adjusted_input < 150 → bemf_timeout = 100
         *     否则                  → bemf_timeout = 10
         *   逐字保留这一段。 */
        if (adjusted_input < 150) { /* startup duty cycle should be low enough to not burn motor */
            bemf_timeout = 100;
        } else {
            bemf_timeout = 10;
        }

        average_interval = (uint32_t)(e_com_time / 3);
        if (desync_check && zero_crosses > 10) {
            if ((getAbsDif((int32_t)last_average_interval, (int32_t)average_interval) >
                 (average_interval >> 1)) && (average_interval < 2000)) {
                zero_crosses = 0;
                desync_happened++;
                if ((!eepromBuffer.eeppack.bi_direction && (input > 47)) || commutation_interval > 1000) {
                    running = 0;
                }
                old_routine = 1;
                if (zero_crosses > 100) {
                    average_interval = 5000;
                }
                last_duty_cycle = (uint16_t)(min_startup_duty / 2);
            }
            desync_check = 0;
            last_average_interval = average_interval;
        }

        /* ==== 设计书 §5.2.7：NVIC 动态优先级 → EA 开关 ====
         * 上游这一段把 DShot 收发的优先级提到 0、换相链降到 1。本板没有
         * DShot（dshot_telemetry 恒 0），真正需要的「换相链不被 20kHz 循环
         * 打断」是**静态**做到的：硬件层 stc8051u_it.h 已经把 TMR0(COM_TIMER)
         * 与 TMR4(20kHz) 都设成级别 3、同级不互相抢占。所以这里保留结构
         * 仅为将来加 DShot 时有落点，实际不做任何寄存器动作。 */
        if (dshot_telemetry && (commutation_interval > DSHOT_PRIORITY_THRESHOLD)) {
            __disable_irq();
            __enable_irq();
        }

        /* ⚠⚠⚠ 下面这两个出口是应答式改造之后**唯一**还可能「不请自发」的路径。
         *   它们由 telemetry_on_interval（eeprom byte 31，出厂 0）和
         *   send_esc_info_flag（全工程无人赋值 1，启动代码清零）门控，
         *   所以出厂固件走不到这里 —— 但一旦有人把 telemetry_on_interval
         *   改成非 0，两颗 MCU 就会**无条件同时发**，TX 经 BAT54 二极管或叠加
         *   成乱码，正是「收到 0x3F 0xFF」那个故障。
         *
         *   runtimeConfigConsoleNode() 就是为此存在的：主机发 `@1` 独占之后，
         *   只有 node=1 能发，`@*` 解除。⚠ 这层过滤以前**根本没有接上**，
         *   而文档和 `status` 的 `console=` 字段都声称它生效了 —— 于是
         *   `console=` 显示 1/2 却什么都不变。现在真正接上，
         *   `tools/verify-runtime-config.py` 也会检查它在不在这里。
         *
         *   它不是电机控制逻辑，只是发送闸门，不影响任何控制量。 */
        if ((runtimeConfigConsoleNode() == RUNTIME_CONFIG_CONSOLE_BROADCAST) ||
            (runtimeConfigConsoleNode() == runtimeConfigNodeAddress())) {
            if (send_telemetry) {
#ifdef USE_SERIAL_TELEMETRY
                makeTelemPackage((int8_t)degrees_celsius, battery_voltage, actual_current,
                                 (uint16_t)(consumed_current >> 16), e_rpm);
                /* ⚠⚠ 设计书 §5b：绝不能在 20kHz 循环里调 escSerialWrite()
                 *   （入队 10 字节后要**等到 TX 环排空**才返回，@115200 约
                 *   0.87ms + 一个 REN 回环抑制窗口 0.1ms）。这里是 main() 的
                 *   while(1)，不是中断，阻塞是允许的 —— 但两块板的 TX 是二极管或的，
                 *   同时发会在线上叠加，所以 telemetry_on_interval 出厂为 0。 */
                escSerialWrite(aTxBuffer, 10);
                send_telemetry = 0;
#endif
            } else if (send_esc_info_flag) {
                makeInfoPacket();
                escSerialWrite(aTxBuffer, 49);
                send_esc_info_flag = 0;
            }
        }
        if (PROCESS_ADC_FLAG == 1) { /* for adc and telemetry set adc counter at 1khz loop rate */
            ADC_DMA_Callback(); /* common to all, Call ADC_DMA callback to get raw data */
#ifdef NO_CURRENT_SENSE
            ADC_raw_current = 0;
#endif
#ifdef NO_VOLTAGE_SENSE
            ADC_raw_volts = 0;
#endif
            /* ==== 设计书 §5.2.3：温度链路 ====
             * 本板**没有 NTC**（网表：MCU 的模拟脚只有 P0.6 = 电流、
             * P1.0 = 母线，ADC14 与 ADC0 都被占了）。上游 4 个分支里
             * STMICRO / MCU_GDE23 / ARTERY / NXP / WCH 全是别的芯片的内部
             * 温度传感器寄存器，本板一个都用不上。converted_degrees 保持 0，
             * limits.temperature 已在 loadEEpromSettings() 里置 255（关限温），
             * 于是下面 `degrees_celsius > limits.temperature` 恒假。 */
            converted_degrees = 0;
            degrees_celsius = converted_degrees;

            /* ==== 设计书 §5.2.4：标度 ====
             * 上游的 3300 是 3.3V 的 ADC 基准（上游 ST/NXP 芯片都是 3.3V）。
             * 本板 VCC = 5V（网表 pad 41 = 5V），所以换成
             * targets.h 的 ADC_MILLIVOLT_REF = 5000。
             * 量纲（上游原样保留，**不许顺手修正**）：
             *   battery_voltage 单位 0.01V（6S 25.2V → 2520 → /370 = 6 节）
             *   actual_current  单位 0.1A（20A → 2000）
             * ⚠ 两处乘法必须 32 位：smoothed_raw_current(0..4095) × 5000
             *   = 20,475,000，在 C251 的 16 位 int 里会彻底回绕。 */
            battery_voltage = (uint16_t)((((uint32_t)7 * (uint32_t)battery_voltage) +
                                          ((((uint32_t)ADC_raw_volts * ADC_MILLIVOLT_REF) / 4095UL *
                                            (uint32_t)VOLTAGE_DIVIDER) / 100UL)) >> 3);
            smoothed_raw_current = (int32_t)getSmoothedCurrent();
            actual_current = (int16_t)(((smoothed_raw_current * (int32_t)ADC_MILLIVOLT_REF / 41) -
                                         (int32_t)(CURRENT_OFFSET * 100)) / (int32_t)MILLIVOLT_PER_AMP);
            if (actual_current < 0) {
                actual_current = 0;
            }
            if (eepromBuffer.eeppack.low_voltage_cut_off == 1) {
                if (battery_voltage < (uint16_t)(cell_count * low_cell_volt_cutoff)) {
                    low_voltage_count++;
                } else {
                    if (!LOW_VOLTAGE_CUTOFF) { /* if set low cutoff has happened, require power cycle to reset */
                        low_voltage_count = 0;
                    }
                }
            }
            if (eepromBuffer.eeppack.low_voltage_cut_off == 2) {   /* absolute cut off */
                if (battery_voltage < (uint16_t)(eepromBuffer.eeppack.absolute_voltage_cutoff * 50)) {
                    low_voltage_count++;
                } else {
                    if (!LOW_VOLTAGE_CUTOFF) {
                        low_voltage_count = 0;
                    }
                }
            }
            if (low_voltage_count > (10000 - (stepper_sine * 9900))) { /* 10 second wait before cut-off */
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
            /* ⚠⚠ 判据从上游的「ADC_raw_input < 10」（无信号）改成
             *   上游**舵机路径**用的「adjusted_input == 0」（油门在中位），
             *   见 docs/ref/AM32/Src/signal.c:175-177。
             *   为什么必须换：飞控上电就在发 throttle = 0 的帧，也就是
             *   「有信号但油门在中位」。若按「无信号」判，zero_input_count
             *   永远是 0，tenKhzRoutine 里的 armed 永远置不上，
             *   电调根本不解锁 —— 而 tenKhzTimeout 那边又要求
             *   adjusted_input == 0 才开始计时，两个判据必须一致。 */
            if (adjusted_input == 0) {
                zero_input_count++;
            } else {
                zero_input_count = 0;
            }
#endif
        }
#ifdef USE_ADC_INPUT
        /* ==== 设计书 §5.2.6：节流注入点 ====
         * 上游这里是 `newinput = ADC_smoothed_input / 2; signaltimeout = 0;`
         * （每圈都把 signaltimeout 清零，因为「每圈都成功转换了一次 ADC」）。
         * 本板换成 KISS FC→ESC 帧解析器。
         * ⚠ 不能在这里无条件 signaltimeout = 0：主循环比 20kHz 循环快得多，
         *   那样信号丢失看门狗（下面 0.5s / 2s 复位）永远不触发，
         *   拔掉飞控电调会带着最后一帧的油门一直转。escSerialPoll() 内部
         *   只在**收到合法帧**时清零，校验失败的帧不清。 */
        escSerialPoll();
#endif
        stuckcounter = 0;
        if (stepper_sine == 0) {

            e_rpm = (uint16_t)(running * (600000UL / (uint32_t)e_com_time)); /* in tens of rpm */
            k_erpm = (uint16_t)(e_rpm / 10); /* ecom time is time for one electrical revolution in us */

            if (low_rpm_throttle_limit) {
                /* some hardware doesn't need this, its on by default to keep
                 * hardware / motors protected but can slow down the response
                 * in the very low end a little. */
                duty_cycle_maximum = (uint16_t)map(k_erpm, low_rpm_level, high_rpm_level,
                                                    throttle_max_at_low_rpm, throttle_max_at_high_rpm);
            } else {
                duty_cycle_maximum = 2000;
            }

            if (degrees_celsius > eepromBuffer.eeppack.limits.temperature) {
                duty_cycle_maximum = (uint16_t)map(degrees_celsius,
                                                    (eepromBuffer.eeppack.limits.temperature - 10),
                                                    (eepromBuffer.eeppack.limits.temperature + 10),
                                                    (throttle_max_at_high_rpm / 2), 1);
            }
            if (zero_crosses < 100 && commutation_interval > 500) {
                filter_level = 12;
            } else {
                filter_level = (uint8_t)map(average_interval, 100, 500, 3, 12);
            }
            if (commutation_interval < 50) {
                filter_level = 2;
            }

            if (eepromBuffer.eeppack.auto_advance) {
                auto_advance_level = (uint8_t)map(duty_cycle, 100, 2000, 13, 23);
            }

            if (INTERVAL_TIMER_COUNT() > 45000) {
                zero_throttle_brake_active = 0; /* reset on back emf timeout (rotation stop) */
                if (running) {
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
        } else { /* stepper sine */

            if (input > 48 && armed) {
                PROCESS_ADC_FLAG = 1;
                if (input > 48 && input < 137) { /* sine wave stepper */

                    if (do_once_sinemode) {
                        /* disable commutation interrupt in case set */
                        DISABLE_COM_TIMER_INT();
                        maskPhaseInterrupts();
                        SET_DUTY_CYCLE_ALL(0);
                        allpwm();
                        do_once_sinemode = 0;
                    }
                    advanceincrement();
                    step_delay = (uint16_t)map(input, 48, 120,
                                                (7000 / eepromBuffer.eeppack.motor_poles),
                                                (810 / eepromBuffer.eeppack.motor_poles));
                    delayMicros(step_delay);
                    e_rpm = (uint16_t)(600 / step_delay); /* in hundreds so 33 e_rpm is 3300 erpm */
                    e_com_time = (int32_t)((uint32_t)step_delay * 360UL);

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
                        step = (char)changeover_step;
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
                    prop_brake_duty_cycle = (uint16_t)(eepromBuffer.eeppack.drag_brake_strength * 200);
                    adjusted_duty_cycle = (uint16_t)((uint32_t)tim1_arr -
                                                     (((uint32_t)prop_brake_duty_cycle * (uint32_t)tim1_arr) / 2000UL));
                    if (adjusted_duty_cycle < 100) {
                        fullBrake();
                    } else {
                        proportionalBrake();
                        SET_DUTY_CYCLE_ALL(adjusted_duty_cycle);
                        prop_brake_active = 1;
                    }
#endif
                } else if (eepromBuffer.eeppack.brake_on_stop == 2) {
                    comStep(2);
                    SET_DUTY_CYCLE_ALL((uint16_t)(DEAD_TIME +
                                                  ((((uint32_t)eepromBuffer.eeppack.active_brake_power *
                                                     (uint32_t)tim1_arr) / 2000UL) * 10UL)));
                } else {
                    SET_DUTY_CYCLE_ALL(0);
                    allOff();
                }
                e_rpm = 0;
            }
        }
    }

#endif /* !ESC_IMAGE_ISOLATED_UART_LOOP —— 正常档启动路径结束 */
}
