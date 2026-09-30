/*
 * eeprom.c —— 出厂参数（编译期常量，无 NVM）
 *
 * 契约：docs/ref/AM32/Inc/eeprom.h（EEprom_t 的字段偏移见那里的逐字段注释）
 * 蓝本：docs/ref/Icey7122_AM32_AI8051U/.../Mcu/8051u/Src/eeprom.c
 *
 * ⚠ 本工程**不做**参数 EEPROM、不做 bootloader（契约 C-02 / 设计书 §4.7）。
 *   read_flash_bin() 只从这份编译期数组拷贝；save_flash_nolib() 是空函数。
 *   上游 main.c 的 loadEEpromSettings() 自带「越界改写成默认值」的阶梯，
 *   那条路径已被上游测过，直接沿用即可 —— 但下面这份数组本身
 *   已经把所有会「除零 / 立刻跳闸 / 把 waitTime 算成负数」的字段填成安全值。
 *
 * 归属：代理 A（硬件层）。
 */
#include "eeprom.h"
#include "main.h"
#include "targets.h"

/* ------------------------------------------------------------------ *
 * 出厂参数，192 字节，字段偏移与 docs/ref/AM32/Inc/eeprom.h 完全一致
 *
 * 放在 xdata 而不是 code：
 *   C251 的 MemoryModel 是 3（必须保持，改 4 会换 C2SXS.LIB 并报
 *   REFERENCE MADE TO ERRONEOUS SEGMENT ?C_C51STARTUP），
 *   const/code 段的读取要走 MOVC 辅助函数；192 字节放 XRAM
 *   （XRAM 有 32KB）换来一次字节拷贝就完事，最省心也最快。
 * ------------------------------------------------------------------ */
uint8_t xdata default_settings[192] = {
    /*  0 */ 0,          /* reserved_0                                    */
    /*  1 */ 4,          /* eeprom_version = 4（<3 会走旧格式改写分支）     */
    /*  2 */ 0,          /* reserved_1                                    */
    /*  3 */ 1,          /* version.major                                 */
    /*  4 */ 0,          /* version.minor                                 */
    /*  5 */ 160,        /* max_ramp          0.1%/ms，25.5%/ms 太快      */
    /*  6 */ 0,          /* minimum_duty_cycle（0 = 用固件默认）           */
    /*  7 */ 0,          /* disable_stick_calibration                     */
    /*  8 */ 60,         /* absolute_voltage_cutoff，每级 0.5V → 60×50 =   */
                        /*   3000（0.01V）= 30.00V。本板 6S 起步，8S 满电 */
                        /*   33.6V，30V 是个既能兜住过压又不误伤的天花板。   */
                        /*   ⚠ 单位是 0.01V 不是 0.1V（此处注释曾错 10 倍）。*/
                        /*   只在 low_voltage_cut_off == 2 时被读             */
                        /*   (main.c:2190 `battery_voltage < 阈值*50`)。     */
                        /*   填 255 → 12.75V，一上电就判欠压跳闸；           */
                        /*   填 100 → 50.00V，虽不误伤但等于把这道保护关掉。 */
                        /*   留 0xFF 同 255，同样是坑。                      */
    /*  9 */ 100,        /* current_P   （0xFF 会被当成极端 PID 系数）     */
    /* 10 */ 0,          /* current_I                                    */
    /* 11 */ 100,        /* current_D                                    */
    /* 12 */ 0,          /* active_brake_power  1..5% 下管斩波，0 = 无    */
    /* 13 */ 0,          /* brake_on_zero_throttle（>9 会被改写成 0）      */
    /* 14 */ 0,          /* reserved_eeprom_3[0]                          */
    /* 15 */ 0,          /* reserved_eeprom_3[1]                          */
    /* 16 */ 0,          /* reserved_eeprom_3[2]                          */
    /* 17 */ 0,          /* dir_reversed                                  */
    /* 18 */ 1,          /* bi_direction（双向油门）                        */
                        /*   必须 1。esc_serial.c 产出 newinput ∈ [1000,2000] */
                        /*   （1000=停机、2000=满油），而 setInput() 只有在  */
                        /*   bi_direction 为真时才把这个量纲映射到 47..2047。 */
                        /*   若为 0，走的是最后那句 adjusted_input = newinput */
                        /*   —— throttle=0 时 newinput=1000 会被当成约 48%   */
                        /*   占空比的油门，**上电即飞**。                      */
                        /*   原本出厂值是 0、靠 loadEEpromSettings() 里强制   */
                        /*   置 1 兜底，那等于把参数真相放在移植层而不是参数表。*/
                        /*                                                          */
                        /*   ⚠ 连带影响（改这个值前必须知道）：               */
                        /*     main.c 里两处门限由它派生 ——                    */
                        /*       min_bemf_counts = TARGET_MIN_BEMF_COUNTS+1 = 3 */
                        /*         （否则 ×2 = 4），启动期零交叉检测门限         */
                        /*       polling_mode_changeover =                      */
                        /*         POLLING_MODE_THRESHOLD/2 = 1000（否则 2000） */
                        /*         无感闭环「轮询↔中断」切换门限                 */
                        /*     两条都是上游的判据，取值本身逐字未动，只是由    */
                        /*     这个参数决定。                                    */
    /* 19 */ 0,          /* use_sine_start（带桨叶的电机不要正弦启动）     */
    /* 20 */ 1,          /* comp_pwm  1 = 互补斩波（带死区的回馈斩波）    */
    /* 21 */ 0,          /* variable_pwm                                  */
    /* 22 */ 0,          /* stuck_rotor_protection                        */
    /* 23 */ 12,         /* advance_level → temp_advance = 12-10 = 2      */
                        /*   ⚠⚠ 必须填 11..13。上游的换算是              */
                        /*      advance   = (commutation_interval>>3)*temp_advance */
                        /*      waitTime = (commutation_interval>>1) - advance    */
                        /*   waitTime > 0 要求 temp_advance < 4，即          */
                        /*   advance_level ∈ {11,12,13}。留 0xFF 会让         */
                        /*   temp_advance = 16 → waitTime 是负数 →           */
                        /*   SET_AND_ENABLE_COM_INT 装进一个巨大的值，        */
                        /*   换相彻底跑不起来。这就是「20kHz 没跑通」        */
                        /*   最可能的直接原因。12 → advance = ci/4，          */
                        /*   waitTime = ci/4（30° 提前换相）。                 */
    /* 24 */ 24,         /* pwm_frequency 24 → 24.0kHz                     */
                        /*   （7<x<145 走 TIM1_AUTORELOAD*400/(x*100/6)，  */
                        /*     24kHz 时除数正好 400，TIMER1_MAX_ARR 不变）   */
    /* 25 */ 50,         /* startup_power 50..150                          */
    /* 26 */ 40,         /* motor_kv  → 固件换算 40*40+20 = 1620           */
    /* 27 */ 14,         /* motor_poles  ⚠ 必须 1..32                      */
                        /*   0xFF 时 rpm_level_div = 32/255 = 0，          */
                        /*   low_rpm_level = high_rpm_level = 0，           */
                        /*   然后 map(k_erpm, 0, 0, …) 除以 (0-0)。          */
    /* 28 */ 0,          /* brake_on_stop（见 phaseouts.c 里 fullBrake 的警告）*/
    /* 29 */ 0,          /* stall_protection                              */
    /* 30 */ 0,          /* beep_volume（本板无蜂鸣器脚）                  */
    /* 31 */ 0,          /* telemetry_on_interval（0 = 不发，避免占总线） */
    /* 32 */ 48,         /* servo.low_threshold   0..255 存储（见下）        */
    /* 33 */ 255,        /* servo.high_threshold                           */
    /* 34 */ 128,        /* servo.neutral                                  */
    /* 35 */ 48,         /* servo.dead_band                                */
                        /*   ⚠ 这四个字段是 uint8_t，上游的 servo_low/       */
                        /*   high_threshold 却是 uint16_t（0..2047µs 标度）。 */
                        /*   移植层必须自己做 1000..2000 → 0..255 的缩放，   */
                        /*   否则 2047 会截断成 255（warning C209）。         */
    /* 36 */ 1,          /* low_voltage_cut_off（使能逐节低压判定）        */
    /* 37 */ 50,         /* low_cell_volt_cutoff 50 → 50+250 = 300 = 3.00V  */
    /* 38 */ 0,          /* rc_car_reverse                                */
    /* 39 */ 0,          /* use_hall_sensors（本板无霍尔）                 */
    /* 40 */ 50,         /* sine_mode_changeover_thottle_level            */
    /* 41 */ 0,          /* drag_brake_strength（0 会被上游改写成 10）      */
    /* 42 */ 0,          /* driving_brake_strength                        */
    /* 43 */ 255,        /* limits.temperature 255 = 关闭限温             */
                        /*   本板无 NTC（设计书 §1.1），温度链路无硬件。   */
    /* 44 */ 25,         /* limits.current 25 → 电流环目标 25*2*100 = 5000 */
                        /*   （actual_current 单位 0.1A，即 50.0A 上限）    */
                        /*   INA180A2 × 1mΩ = 50mV/A，50A → 2.5V，          */
                        /*   5V 基准下约 2048 计数，量程合适。              */
    /* 45 */ 0,          /* sine_mode_power（正弦模式不用）                */
    /* 46 */ 3,          /* input_type = 3 = SERIAL_IN                    */
    /* 47 */ 0,          /* auto_advance                                  */

    /* 48..175  tune[128] —— PID 微调表，出厂全 0 */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,

    /* 176..191  DroneCAN（设计书 §5.3 整段删除 DroneCAN，全 0） */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

/* C251 对「不引用的形参」报 warning C47，对 `(void)x` / `x = x` 报
 * warning C138。这两个都不接受。折中办法是把参数写进一个 volatile 变量：
 * 写 volatile 有真实副作用，优化器删不掉，所以既消除 C47 也不产生 C138，
 * 而且不引入未定义行为（不碰指针指向的内容）。 */
static volatile uint32_t hal_param_sink;

/* 从编译期数组拷贝。
 *
 * ⚠ add 被刻意忽略：本工程没有参数页，上游传进来的 EEPROM_START_ADD
 *   只是历史包袱。真的去读 0xFFF800 会读到代码区，参数会变成垃圾。
 *   out_buff_len 会被夹到 192，防止上游传错长度把相邻的 xdata 写坏。 */
void read_flash_bin(uint8_t *buf, uint32_t add, int out_buff_len)
{
    int i;
    int n = out_buff_len;

    hal_param_sink = add;            /* 消费掉 add，见上面的说明 */

    if (n > EEPROM_DEFAULT_SETTINGS_LEN) {
        n = EEPROM_DEFAULT_SETTINGS_LEN;
    }
    if (n < 0) {
        n = 0;
    }
    for (i = 0; i < n; i++) {
        buf[i] = default_settings[i];
    }
}

/* 空函数。参数是编译期常量，改了也无处可存。
 * ⚠ 不要在这里偷偷加 IAP 写 flash —— 契约 C-02 明确不做参数多次烧录，
 *   而且 IAP 写 0xFFF800 会在擦除时把整扇区（含代码尾页）一起抹掉。 */
void save_flash_nolib(uint8_t *buf, int length, uint32_t add)
{
    hal_param_sink = (uint32_t)buf;
    hal_param_sink = (uint32_t)length;
    hal_param_sink = add;
}
