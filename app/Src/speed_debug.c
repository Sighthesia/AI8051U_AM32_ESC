/*
 * speed_debug.c —— 台架转速调试命令台（banner + 命令解析）
 *
 * 传输层在 Mcu/8051u/Src/debug_uart.c（P3.0 RX / P3.1 TX，9600 8N1）。
 * 本文件只做「一行命令 -> 一次应答」的解析，所有字符串收发都在主循环
 * 上下文里跑，绝不进中断。
 *
 * 入口只有两个，main.c 已经调好了，不要改调用点：
 *     speed_debug_init()    开机打一次 banner
 *     speed_debug_poll()    主循环每轮调一次
 *
 * ============================== 三条硬约束 ==============================
 *
 * (a) ESC_POWER_STAGE_ENABLE == 0 的构建里 `spin` 必须是 no-op。
 *     见下面 cmd_spin()：整个注帧路径都包在 #if ESC_POWER_STAGE_ENABLE 里，
 *     编译器直接把它丢掉。也就是说安全构建里光有调试口也**不可能**转动
 *     电机，esc_control.c 那道编译期闸门不会被绕开。
 *
 * (b) `addr` 必须走固件自己的 save_flash_nolib()（app/Src/main.c:810 的
 *     saveEEpromSettings() 用的就是它），不要另写一套页布局，否则会和
 *     tools/make-app-image.py / Esc Configurator 漂移。写的是
 *     eepromBuffer.eeppack.can.esc_index，结构体偏移 177
 *     （app/Mcu/8051u/Inc/eeprom.h:94）。
 *     ⚠ ESC_NODE_ADDRESS 是编译期常量、在 esc_control_init() 里传进
 *     esc_protocol_init()，所以改完 EEPROM **本机地址不会立刻变**，
 *     要重新编译才生效（见 cmd_addr 的应答文案）。
 *
 * (c) 运行时只回短应答：任何单条回复 <= 40 字符（含 CRLF）。
 *     9600 下 1 字符 1.04ms，40 字符 ≈ 42ms 阻塞主循环。
 *     期间换相/过零仍在中断里跑，但主循环里的 esc_control_poll() 暂停。
 *     实测各条应答长度见每条命令后面的注释。
 *     ⚠ 唯一的长输出是心跳帧（定长二进制 6 字节）和 `hello`（复述 banner）。
 *       心跳是「有意的周期阻塞」，因为它换来的是主机不用再抓任何上电窗口 ——
 *       这正是调试口存在的意义。`hello` 只在人工敲的时候发。
 *       要接电机前先 `hb 0` 把心跳关掉，硬约束 (c) 就完全恢复了。
 *
 * ============================== 心跳与握手 ==============================
 *
 * banner 只在上电复位那一下打一次，9600 下窗口 84ms，人工上电很难抓住，
 * 于是「板子到底活没活」一直无法判定。现在改成上电后按 ESC_DEBUG_HEARTBEAT_HZ
 * （默认 10Hz）主动往外发定长二进制帧，主机什么时候打开都在流上。
 *
 * 帧格式（6 字节，小端无对齐，逐字节发出）
 *   off 0  A5        同步
 *   off 1  5A        帧头第二字节（双字节 magic，主机靠它快速重新同步）
 *   off 2  seq       0..255，每帧 +1（回绕）
 *   off 3  flags     bit0 armed      bit1 running
 *                    bit2 ESC_POWER_STAGE_ENABLE
 *                    bit3 ESC_DEBUG_CONSOLE
 *                    bit4-5 节点地址（ESC_NODE_ADDRESS & 3）
 *                    bit6 eeprom_seeded（参数页自愈是否执行过）
 *                    bit7 偶校验（bit0-6 的异或补齐）
 *   off 4  v10       母线电压，单位 0.1V，饱和到 255（覆盖到 25.5V，2S-6S 富余）
 *   off 5  xor       off2 ^ off3 ^ off4
 *
 * 主机侧的三重一致性检查，任意一条不过就丢帧：双字节 magic、奇偶位、
 * xor 校验。再加 seq 单调递增 —— 丢帧和固件复位（seq 跳回小值）都看得出来。
 *
 * ⚠ 不做「补发」：主循环若被拖慢，hb_ticks 直接重取当前 tenkhzcounter，
 *   而不是 += period。否则一次卡顿会攒出十几帧连着发，把主循环彻底堵死。
 *
 * 握手：主机发 `hello`，板子把 banner 原样复述一遍（身份 + 全部关键参数）。
 *   看到回包 = 双向链路通；再看到心跳 = 上行周期流也通。两者都到才算板子活了。
 *   `hb [0..20]` 运行时改频率（0 = 关），不用重烧。
 * ==========================================================================
 */
#include "speed_debug.h"
#include "debug_uart.h"
#include "main.h"
#include "common.h"
#include "eeprom.h"
#include "functions.h"
#include "peripherals.h"
#include "targets.h"
#include "esc_control.h"
#include "esc_protocol.h"
#include "version.h"

/* ---- 行缓冲 -----------------------------------------------------------
   最长命令是 "spin 100"（8 字符）和 "addr 2"（6 字符），24 足够。
   收不满就置 discard_line，等下一个行尾整行丢弃。 */
#define LINE_MAX      24

/* 租约 100ms（ESC_TIMEOUT_MS），按 20kHz 计数 = 2000 拍。
   续租取一半（1000 拍 = 50ms）留一倍裕量。 */
#define LEASE_TICKS   ((uint16_t)(ESC_TIMEOUT_MS * (LOOP_FREQUENCY_HZ / 1000) / 2))

/* spin 状态机 */
#define SPIN_IDLE     0
#define SPIN_ARM      1
#define SPIN_RUN      2

/* ---- 心跳帧 ---------------------------------------------------------------
   见文件头「心跳与握手」一节。6 字节 @9600 = 6.25ms 阻塞。 */
#define HB_LEN            6
#define HB_SYNC0          0xA5
#define HB_SYNC1          0x5A
#define HB_HZ_MAX         20          /* 6.25ms x 20 = 12.5% CPU，再高会啃主循环 */

/* 心跳节拍。tenkhzcounter 是 10kHz 计数，每秒被主循环清零一次
   （main.c:1849），所以周期上限就是 1 秒 = 10000 拍。 */
#define HB_TICK_HZ        10000

static char line[LINE_MAX];
static uint8_t line_length;
static uint8_t line_pending;      /* 本行见过非行尾字符 */
static uint8_t discard_line;

static uint8_t spin_state;
static uint16_t spin_percent;
static uint16_t spin_ticks;       /* 20kHz 计数快照 */

static uint8_t hb_hz;             /* 0 = 关 */
static uint8_t hb_seq;
static uint16_t hb_ticks;

/* 跨中断读的量，统一在这里取快照。e_rpm / battery_voltage 由 1kHz ADC 段、
   armed / running 由 10kHz 例程写，16 位读必须先关中断。 */
static uint8_t snap_armed;
static uint8_t snap_running;
static uint8_t snap_faults;
static uint16_t snap_volts;

/* ============================ 输出小工具 ================================ */

static void send_char(char c)
{
    debug_uart_write_byte((uint8_t)c);
}

static void send_text(const char *text)
{
    while (*text) send_char(*text++);
}

static void send_crlf(void)
{
    send_char('\r');
    send_char('\n');
}

/* 无符号十进制。C251 的 int 是 16 位，uint32 的高位要自己转。 */
static void send_uint(uint32_t value)
{
    char digits[11];
    uint8_t count = 0;

    if (!value) {
        send_char('0');
        return;
    }
    while (value && count < 10) {
        digits[count++] = (char)('0' + (uint8_t)(value % 10));
        value /= 10;
    }
    while (count) send_char(digits[--count]);
}

/* battery_voltage 是 0.1V 为单位（main.c 的换算），打成 vNN.N */
static void send_volts(uint16_t tenths)
{
    send_char('v');
    send_uint((uint32_t)((uint32_t)tenths / 10UL));
    send_char('.');
    send_uint((uint32_t)((uint32_t)tenths % 10UL));
}

/* ============================== banner ================================= */
/*
  开机一次。台架要靠它一眼看出「烧进去的到底是不是我这份镜像」，所以
  关键参数全在这行里：固件版本、两个编译开关、编译期节点地址、以及
  EEPROM 里的输入类型 / PWM 频率 / 电机参数 / 限温限流。
  典型一行 82 字符（含 CRLF），9600 下 ≈ 85ms 一次性阻塞；
  800 字符的硬上限还差得远。

  `hello` 命令会原样复述这一行，所以错过上电窗口也有办法补看。
*/
static void send_banner(void)
{
    send_text("AM32 v");
    send_uint((uint32_t)VERSION_MAJOR);
    send_char('.');
    send_uint((uint32_t)VERSION_MINOR);
    send_text(" dbg=");
    send_uint((uint32_t)ESC_DEBUG_CONSOLE);
    send_text(" pwr=");
    send_uint((uint32_t)ESC_POWER_STAGE_ENABLE);
    send_text(" node=");
    send_uint((uint32_t)ESC_NODE_ADDRESS);
    send_text(" hb=");
    send_uint((uint32_t)hb_hz);
    send_text(" | eep ");
    if (eeprom_seeded) {
        send_text("seeded ");
    } else {
        send_text("keep ");
    }
    send_text("in=");
    send_uint((uint32_t)eepromBuffer.eeppack.input_type);
    send_text(" pwm=");
    send_uint((uint32_t)eepromBuffer.eeppack.pwm_frequency);
    send_text("kv=");
    send_uint((uint32_t)motor_kv);
    send_text(" poles=");
    send_uint((uint32_t)eepromBuffer.eeppack.motor_poles);
    send_text(" tmax=");
    send_uint((uint32_t)eepromBuffer.eeppack.limits.temperature);
    send_text(" imax=");
    send_uint((uint32_t)eepromBuffer.eeppack.limits.current);
    send_crlf();
}

/* ============================ 启动信标 ================================== */
/*
  在 main() 的几个初始化关口各发一次 "S<n>\r\n"，主机一眼就能看出固件走到哪一步。
  定位用，不是功能代码。设计上刻意做了三件事：

  (1) 裸位翻，绕过 debug_uart。直接驱动 P3.1，所以哪怕 debug_uart_init()
      的引脚配置没生效、或者 P3_MODE_OUT_PP 用错了，这里照样有波形 ——
      这正是要区分的两种情况。

  (2) 先发一段 5ms/5ms 的低频方波 x5。任何波特率、示波器、万用表、
      甚至一个挂在 P3.1 上的 LED 都能看见。收到方波 = 引脚确实被驱动了；
      只收到 9600 的 ASCII = 引脚没问题、只是波特率对不上。

  (3) 每个位都喂看门狗。看门狗超时只有 9.8ms，而方波单半周期 5ms、
      一个字符 1.04ms，跨度接近超时。S4/S5 这两关看门狗已经使能，
      不喂就会被复位 —— 那信标反而成了「看门狗在杀你」的假象。
      喂狗放在最前面 S1/S2 关无害：IWDG_Init() 要到 main() 1703 行才调用，
      那之前 WDT_CONTR 没被配置，写它没有任何副作用。

  (4) 每一关重复 BEACON_REPEAT 次。⚠ 这个是必须的，不是保险。
      一开始每关只发一次，结果和 banner 一样的毛病：主机晚 200ms 打开口
      就什么都收不到，S2/S3/S4 三个阶段号全丢，等于白加。信标的意义正是
      「在还没到心跳之前就能定位」，那就不能只发一次。
      6 次 x 50ms = 每关约 0.4s，三关共约 1.2s 上电窗口；再晚就由主循环的
      10Hz 心跳接管（那是持续的）。1.2s 的上电阻塞在 init 阶段是可接受的 ——
      换相主循环那时尚未启动。

  阶段编号（改 main() 时一并改这里的注释）：
     S2  initCorePeripherals() 之后 —— 时钟 + 全外设 + 调试口就绪
     S3  loadEEpromSettings() 之后 —— 参数页自愈完成
     S4  版本回写 EEPROM 之后
     S5  主循环第一轮（之后就是 10Hz 心跳接管）
  一个信标都没收到 = app 没能活过 initCorePeripherals()，或者引脚就没接。
*/
/* 每关重复次数。6 x 50ms ≈ 0.4s，见上面 (4) 的说明。 */
#define BEACON_REPEAT      6

static void beacon_put(uint8_t level, uint16_t us)
{
    P31 = level;
    RELOAD_WATCHDOG_COUNTER();
    delayMicros(us);
}

static void beacon_byte(uint8_t b)
{
    uint8_t i;

    beacon_put(0, 104);
    for (i = 0; i < 8; i++) {
        beacon_put((uint8_t)((b >> i) & 1), 104);
    }
    beacon_put(1, 104);
}

void speed_debug_stage(uint8_t stage)
{
    uint8_t i, r;

    /* 强制推挽。debug_uart_init() 在 initCorePeripherals() 里早就调过了，
       这里兜底：万一是它没生效，下面第一轮方波仍能给出「引脚在动」的线索。 */
    P3_MODE_OUT_PP(0x02);

    for (r = 0; r < BEACON_REPEAT; r++) {
        /* 低频方波：与波特率无关的「引脚确实动了」证据 */
        for (i = 0; i < 5; i++) {
            beacon_put(0, 5000);
            beacon_put(1, 5000);
        }

        beacon_byte('S');
        if (stage >= 10) {                 /* 阶段号是两位数的情形 */
            beacon_byte((uint8_t)('0' + (uint8_t)(stage / 10)));
        }
        beacon_byte((uint8_t)('0' + (uint8_t)(stage % 10)));
        beacon_byte('\r');
        beacon_byte('\n');

        /* 重复间隔。方波本身已占约 50ms，这里再补一点让每轮约 0.4s。 */
        for (i = 0; i < 10; i++) {
            beacon_put(1, 20000);
        }
    }
}

/* ============================ 状态快照 ================================== */
/*
  armed / running / battery_voltage / faults 都由中断侧更新。eeprom_seeded
  只在 loadEEpromSettings() 里写一次（主循环之前的上下文），不在这里取。

  ⚠ 快照必须在关中断的同一段里读完，不能先 EA=0 读 armed、再 EA=1 去调
    esc_control_faults() —— 那样两次读之间可能已经换过一次中断，读到的是
    不同时刻的组合，主机看不出矛盾但数据是错的。
*/
static void take_snapshot(void)
{
    uint8_t previous_ea = EA;

    EA = 0;
    snap_armed = (uint8_t)armed;
    snap_running = running;
    snap_volts = battery_voltage;
    snap_faults = esc_control_faults();
    EA = previous_ea;
}

/* ============================ 心跳帧 ==================================== */
/*
  发一帧 6 字节，格式见文件头。整个发送是纯轮询阻塞 6.25ms，其中换相与
  过零捕获仍在中断里跑，暂停的只是主循环里的 esc_control_poll()。

  每字节都喂一次看门狗（debug_uart_write_byte 的末尾），9.8ms 超时够用。
*/
static void send_heartbeat(void)
{
    uint8_t frame[HB_LEN];
    uint8_t flags;
    uint8_t parity;
    uint8_t v10;

    take_snapshot();

    flags = (uint8_t)(snap_armed & 1);
    flags |= (uint8_t)((snap_running & 1) << 1);
    flags |= (uint8_t)((ESC_POWER_STAGE_ENABLE & 1) << 2);
    flags |= (uint8_t)((ESC_DEBUG_CONSOLE & 1) << 3);
    flags |= (uint8_t)((ESC_NODE_ADDRESS & 3) << 4);
    flags |= (uint8_t)((eeprom_seeded & 1) << 6);

    /* 偶校验：把 bit0-6 的异或补进 bit7，使整字节 1 的个数为偶 */
    parity = (uint8_t)(flags & 0x7F);
    parity = (uint8_t)(parity ^ (parity >> 4));
    parity = (uint8_t)(parity ^ (parity >> 2));
    parity = (uint8_t)(parity ^ (parity >> 1));
    if (parity & 1) flags |= 0x80;

    /* battery_voltage 是 0.1V 单位，饱和到 255（25.5V）。2S-6S 最坏 25.2V，
       刚好在量程内；超量程宁可饱和也不要回绕成 0 —— 0 会被误读成「没电池」。 */
    v10 = (snap_volts > 255U) ? 255U : (uint8_t)snap_volts;

    frame[0] = HB_SYNC0;
    frame[1] = HB_SYNC1;
    frame[2] = hb_seq;
    frame[3] = flags;
    frame[4] = v10;
    frame[5] = (uint8_t)(hb_seq ^ flags ^ v10);

    hb_seq++;                 /* 0..255 回绕，C251 的 uint8_t 自然溢出 */

    {
        uint8_t i;
        for (i = 0; i < HB_LEN; i++) {
            send_char((char)frame[i]);
        }
    }
}

/*
  按 hb_hz 的节拍发心跳，10kHz 计数（tenkhzcounter 每秒被主循环清零，
  所以 uint16_t 的回绕减法在这里是安全的，周期上限 1 秒）。

  ⚠ 一次 poll 最多发一帧，且 hb_ticks 重取当前值而不是 += period。
    主循环若被换相判据之类拖慢几百微秒，累加式的写法会攒出补发，
    一次卡顿就可能连发十几帧把主循环堵死 80ms —— 那比不发光环糟得多。
*/
static void heartbeat_feed(void)
{
    uint16_t period;
    uint16_t elapsed;

    /* 上限夹取放在这里而不是 speed_debug_init()：这里的 hb_hz 还可能被
       `hb` 命令改，编译器折不动，于是编译期默认值和运行时改值走同一条路。
       放 init 里会被常量折叠成永假分支，报 C177。 */
    if (hb_hz > HB_HZ_MAX) {
        hb_hz = HB_HZ_MAX;
    }
    if (hb_hz == 0) return;
    period = (uint16_t)(HB_TICK_HZ / hb_hz);
    if (period == 0) return;              /* 只在 hb_hz 异常大时可能，兜底 */
    elapsed = (uint16_t)(tenkhzcounter - hb_ticks);
    if (elapsed < period) return;

    send_heartbeat();
    hb_ticks = tenkhzcounter;             /* 从现在起算，不补发 */
}

/* ============================== 命令 ==================================== */

/* 整行是否等于 text（要求完全相等，长度也要对上） */
static uint8_t line_is(const char *text)
{
    uint8_t index = 0;
    while (text[index] && index < line_length) {
        if (line[index] != text[index]) return 0;
        index++;
    }
    return (uint8_t)(text[index] == 0 && index == line_length);
}

/* 取 line 里的第一个十进制数。found=1 有数字，found=0 没有。
   超过 3 位视为非法（spin 只可能取 0..100，addr 只可能取 1/2）。 */
static uint16_t line_arg(uint8_t *found)
{
    uint8_t i = 0;
    uint16_t value = 0;

    while (i < line_length && (line[i] < '0' || line[i] > '9')) i++;
    if (i >= line_length) {
        *found = 0;
        return 0;
    }
    *found = 1;
    for (; i < line_length && line[i] >= '0' && line[i] <= '9'; i++) {
        if (value > 999) return 0xFFFF;         /* 离谱的数直接判非法 */
        value = (uint16_t)(value * 10 + (uint16_t)(line[i] - '0'));
    }
    return value;
}

/* 把一帧 ESC 广播协议命令塞进 esc_control.c 的接收环。
   走的是和真实控制串口完全相同的路径（同样的 CRC、同样的租约、
   同样的编译期功率级闸门），不需要改 esc_control.c。 */
static void inject_frame(unsigned char command, uint16_t value)
{
    unsigned char frame[ESC_FRAME_SIZE];
    unsigned char i;

    esc_frame(frame, ESC_NODE_ADDRESS, command, value);
    for (i = 0; i < ESC_FRAME_SIZE; i++) {
        esc_uart_receive(frame[i]);
    }
}

/* --- stop ----------------------------------------------------------------
   节流归零并解除锁定：ESC_CMD_STOP 走 esc_protocol_trip()，
   faults 清零、armed=0、throttle=0、租约失效。应答 "stopped\r\n" = 9 字符。 */
static void cmd_stop(void)
{
    spin_state = SPIN_IDLE;
    inject_frame(ESC_CMD_STOP, 0);
    send_text("stopped");
    send_crlf();
}

/* --- spin <0-100> --------------------------------------------------------
   硬约束 (a)：安全构建里整段注帧代码都不编译，只回一行拒绝说明。
   —— 调试口只是观测手段，不能成为绕过 esc_control.c 那道编译期闸门的
      后门；否则 ESC_POWER_STAGE_ENABLE=0 这个保险就形同虚设。
   应答（bench 构建）"arming 30%, wait 1s\r\n" = 23 字符。 */
static void cmd_spin(void)
{
#if ESC_POWER_STAGE_ENABLE
    uint8_t found;
    uint16_t percent = line_arg(&found);

    if (!found) {
        send_text("spin <0-100>");
        send_crlf();
        return;
    }
    if (percent > 100) {
        send_text("spin 0..100");
        send_crlf();
        return;
    }
    if (percent == 0) {
        cmd_stop();
        return;
    }
    spin_percent = percent;
    spin_state = SPIN_ARM;
    spin_ticks = tenkhzcounter;
    send_text("arming ");
    send_uint((uint32_t)percent);
    send_text("%, wait 1s");
    send_crlf();
#else
    /* 安全构建：连参数都不解析，只回一行说明为什么不行 */
    send_text("spin blocked: pwr stage off");
    send_crlf();
#endif
}

/* --- spin 的租约维持 ------------------------------------------------------
   esc_control.c 的租约是 100ms（ESC_TIMEOUT_MS），超时就 ESC_FAULT_TIMEOUT
   直接掉功率级。协议还要求「零节流满 1 秒（ESC_ARM_MS）之后才允许 ARM」，
   且未 armed 时给非零节流会被直接拒绝（esc_protocol.c 的 accept_frame）。
   所以 spin 不是发一帧就完事：
     SPIN_ARM 阶段每 50ms 重发一帧 THROTTLE=0，续租并累计零节流时长；
       满 1s 后发 ARM，再发 THROTTLE=<n>。
     SPIN_RUN 阶段每 50ms 重发 THROTTLE=<n> 续租 —— 这就是「锁定」。
   本函数在 speed_debug_poll() 里被调用，跑在 esc_control_poll() 之前，
   本轮注入的帧同一轮就被消费掉，arm 判据里的 1s 计时才准。 */
#if ESC_POWER_STAGE_ENABLE
static void spin_feed(void)
{
    uint16_t elapsed;

    if (spin_state == SPIN_IDLE) return;
    elapsed = (uint16_t)(tenkhzcounter - spin_ticks);
    if (elapsed < LEASE_TICKS) return;      /* 还没到续租点 */

    spin_ticks = tenkhzcounter;
    if (spin_state == SPIN_ARM &&
        elapsed >= (uint16_t)(ESC_ARM_MS * (LOOP_FREQUENCY_HZ / 1000))) {
        /* 先 ARM —— 协议要求 armed==1 才接受非零节流 */
        inject_frame(ESC_CMD_ARM, 0);
        spin_state = SPIN_RUN;
    }
    /* 0..100 -> 节流 0..2000（esc_control.c: newinput = throttle + 47） */
    inject_frame(ESC_CMD_THROTTLE,
                 (uint16_t)((spin_state == SPIN_RUN) ? (spin_percent * 20) : 0));
}
#endif

/* --- param ---------------------------------------------------------------
   应答 "in=3 pwm=24 kv=1620 poles=14\r\n" = 30 字符。 */
static void cmd_param(void)
{
    send_text("in=");
    send_uint((uint32_t)eepromBuffer.eeppack.input_type);
    send_text(" pwm=");
    send_uint((uint32_t)eepromBuffer.eeppack.pwm_frequency);
    send_text("kv=");
    send_uint((uint32_t)motor_kv);
    send_text(" poles=");
    send_uint((uint32_t)eepromBuffer.eeppack.motor_poles);
    send_crlf();
}

/* --- addr <1|2> ----------------------------------------------------------
   硬约束 (b)：必须调固件自己的 save_flash_nolib()，参数区布局由
   app/Mcu/8051u/Inc/eeprom.h 和 tools/make-app-image.py 共同定义。
   写的是 can.esc_index（结构体偏移 177，对应 flash 0xFFF800 + 177）。
   save_flash_nolib() 会先擦掉 0xFFF800 起的 512 字节整页再写 192 字节，
   擦页要几毫秒；看门狗超时只有约 9.8ms（peripherals.c IWDG_Init 设
   WDT_CONTR 预分频 = 5 → 2^15 个 WDT 时钟），所以这里临时关掉看门狗，
   写完立刻恢复并清一次计数。擦到一半被复位会留下全 0xFF 的参数页，
   那比不复位严重得多。

   ⚠ 这里的 inject_frame(ESC_CMD_STOP) 故意不受 ESC_POWER_STAGE_ENABLE 约束：
     STOP 帧只会把 faults 清零、armed/throttle/lease 归零（esc_protocol_trip），
     单调地减少功率，不存在「借调试口开门」的可能，所以安全构建里保留它无害。
     反过来 cmd_spin() 里的非零节流注帧就必须编译期裁掉。
   应答 "node 1 eeprom ok; needs reflash\r\n" = 33 字符。 */
static void cmd_addr(void)
{
    uint8_t found;
    uint16_t node = line_arg(&found);
    uint8_t saved_wdt;
    unsigned char ok;

    if (!found || (node != 1 && node != 2)) {
        send_text("addr must be 1 or 2");
        send_crlf();
        return;
    }

    /* 先把节流拉零，避免正在转的时候擦 flash（不发确认行） */
    spin_state = SPIN_IDLE;
    inject_frame(ESC_CMD_STOP, 0);

    eepromBuffer.eeppack.can.esc_index = (uint8_t)node;

    saved_wdt = WDT_CONTR;
    EN_WDT = 0;
    ok = save_flash_nolib(eepromBuffer.buffer, sizeof(eepromBuffer.buffer),
                          eeprom_address);
    WDT_CONTR = saved_wdt;
    RELOAD_WATCHDOG_COUNTER();

    if (!ok) {
        send_text("addr flash verify FAILED");
        send_crlf();
        return;
    }
    /* 必须说清楚：本机地址不立刻变（ESC_NODE_ADDRESS 是编译期常量） */
    send_text("node ");
    send_uint((uint32_t)node);
    send_text(" eeprom ok; needs reflash");
    send_crlf();
}

/* --- help ----------------------------------------------------------------
   应答 "? hello hb stop spin param addr help\r\n" = 36 字符（含 CRLF，
   在硬约束 (c) 的 40 字符上限内）。hb 的取值范围由 `hb` 命令自己回。 */
static void cmd_help(void)
{
    send_text("? hello hb stop spin param addr help");
    send_crlf();
}

/* --- hello（握手） --------------------------------------------------------
   把开机 banner 原样复述一遍。主机发这一条就能同时确认三件事：
     1. 下行通（板子收到了这条命令）；
     2. 固件在跑且时钟对（版本/参数是从活着的状态里读出来的）；
     3. 烧进去的确实是这份镜像（dbg / pwr / node 三个编译期开关在行里）。
   典型 88 字符 ≈ 92ms 阻塞，但只在人工敲的时候发生，不在周期路径上。
   ⚠ banner 里的 hb= 是「当前」频率而不是编译期默认值 —— `hb` 改过之后
     这里报的是改后的值，主机据此知道自己改成功了。 */
static void cmd_hello(void)
{
    send_banner();
}

/* --- hb [0..20] ----------------------------------------------------------
   运行时改心跳频率，0 = 关。返回当前生效值。
     "hb=10\r\n"  = 7 字符     "hb off\r\n" = 8 字符
   带参数时立刻重置节拍基准，让新频率从这条命令之后开始算。
   改 0 的用途就是「要接电机了」：心跳 6.25ms 阻塞会暂停 esc_control_poll()
   约 125 个 20kHz 循环，关掉之后硬约束 (c) 就完全恢复。 */
static void cmd_hb(void)
{
    uint8_t found;
    uint16_t value = line_arg(&found);

    if (found) {
        if (value > HB_HZ_MAX) {
            value = HB_HZ_MAX;
        }
        hb_hz = (uint8_t)value;
        hb_ticks = tenkhzcounter;      /* 立刻按新周期起算 */
    }
    if (hb_hz == 0) {
        send_text("hb off");
    } else {
        send_text("hb=");
        send_uint((uint32_t)hb_hz);
    }
    send_crlf();
}

/* --- ? 状态 --------------------------------------------------------------
   字段：armed / faults / running / rpm / 母线电压。
   走 take_snapshot()，与心跳帧共用同一份快照口径，两条路径读到的数
   不会互相矛盾。应答 "arm=0 flt=0 run=0 rpm=0 v24.1\r\n" = 31 字符。 */
static void cmd_status(void)
{
    uint8_t previous_ea;
    uint16_t erpm;

    /* e_rpm 由主循环更新、battery_voltage 由 1kHz ADC 段更新，
       跨 16 位读必须先关中断取快照。 */
    previous_ea = EA;
    EA = 0;
    erpm = e_rpm;
    EA = previous_ea;

    take_snapshot();

    send_text("arm=");
    send_uint((uint32_t)snap_armed);
    send_text(" flt=");
    send_uint((uint32_t)snap_faults);
    send_text(" run=");
    send_uint((uint32_t)snap_running);
    send_text(" rpm=");
    send_uint((uint32_t)((uint32_t)erpm * 10UL));
    send_char(' ');
    send_volts(snap_volts);
    send_crlf();
}

static void process_line(void)
{
    if (line_is("?")) {
        cmd_status();
    } else if (line_is("hello")) {
        cmd_hello();
    } else if (line_is("hb")) {
        cmd_hb();
    } else if (line_is("stop")) {
        cmd_stop();
    } else if (line_is("spin")) {
        cmd_spin();
    } else if (line_is("param")) {
        cmd_param();
    } else if (line_is("addr")) {
        cmd_addr();
    } else if (line_is("help")) {
        cmd_help();
    } else {
        /* 未知命令必须吭一声，不要静默 —— 人工敲的命令漏了字符时，
           静默会让人以为板子死了。 */
        send_text("? ");
        send_crlf();
    }
}

/* ============================== 对外入口 ================================ */

void speed_debug_init(void)
{
    line_length = 0;
    line_pending = 0;
    discard_line = 0;
    spin_state = SPIN_IDLE;
    spin_percent = 0;
    spin_ticks = 0;
    /*
      阻塞 84ms 打 banner。调用点在 main() 的 esc_control_init() 之前，
      那时主循环还没跑起来，所以这段时间里换相主循环无从谈起。
      看门狗已经在 main() 更早处使能（9.8ms 超时），
      debug_uart_write_byte() 每字节喂一次，84 次喂狗，够。
    */
    /*
      hb_hz 必须在 send_banner() 之前设好：banner 里会回显 hb=<当前频率>，
      顺序反了会打出一行 hb=0，跟「默认 10Hz」对不上，看着像故障。
      ⚠ 这里不要夹 HB_HZ_MAX 上限。ESC_DEBUG_HEARTBEAT_HZ 是编译期常量，
        写 `if (hb_hz > HB_HZ_MAX)` 会被编译器常量折叠成永假，直接报
        warning C177 unreachable code（safe 变体 120 -> 121 就是它）。
        上限的夹取放在 heartbeat_feed()，那里 hb_hz 还能被 `hb` 命令改，
        编译器折不动，编译期默认值和运行时改值也就走同一条路。
    */
    hb_hz = ESC_DEBUG_HEARTBEAT_HZ;
    hb_seq = 0;
    hb_ticks = 0;              /* tenkhzcounter 从 0 起数，周期基准自然对齐 */

    send_banner();
    /*
      不在这里手工补发第一帧。banner 本身就要占 92ms，而 hb_ticks 从 0 起算、
      周期 1000 拍（100ms），所以第一帧会在 init 返回后约 100ms 由
      heartbeat_feed() 自然发出 —— 和之后每一帧走完全相同的代码路径。
      手工补发只是多一条路径、多一个能出错的地方，换不到任何东西。
    */
}

void speed_debug_poll(void)
{
    uint8_t byte;
    uint8_t budget = 32;

    /* 空闲态的 RX 开销：一次引脚读，不碰定时器、不进中断 */
    debug_uart_rx_poll();

    while (budget-- && debug_uart_read_byte(&byte)) {
        if (byte == '\r' || byte == '\n') {
            /* \r 和 \n 都当行尾，CRLF 靠 line_pending 天然去重：
               \r 触发一次处理并复位，随后 \n 看到 line_pending==0 就跳过。
               这样 LF / CR / CRLF 三种主机都能用。 */
            if (line_pending && !discard_line) process_line();
            line_length = 0;
            line_pending = 0;
            discard_line = 0;
        } else {
            line_pending = 1;
            if (line_length < LINE_MAX - 1 && !discard_line) {
                /* 人工敲的终端习惯大写，命令统一折成小写再比对 */
                if (byte >= 'A' && byte <= 'Z') byte = (uint8_t)(byte + 32);
                line[line_length++] = (char)byte;
            } else {
                discard_line = 1;
            }
        }
    }

#if ESC_POWER_STAGE_ENABLE
    spin_feed();
#endif

    /*
      心跳放在最末尾：上面任何一条命令的应答都是在本函数内一次发完的，
      所以应答绝不会从中间被心跳帧切开。主机只要按 A5 5A 同步扫描就都能解析。
    */
    heartbeat_feed();
}
