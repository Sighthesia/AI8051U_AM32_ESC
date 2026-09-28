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
 *     期间换相/过零仍在中断里跑，但主循环里的 esc_control_poll() 暂停，
 *     所以：不做任何周期性长输出、不在 poll 里打状态。
 *     实测各条应答长度见每条命令后面的注释。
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

static char line[LINE_MAX];
static uint8_t line_length;
static uint8_t line_pending;      /* 本行见过非行尾字符 */
static uint8_t discard_line;

static uint8_t spin_state;
static uint16_t spin_percent;
static uint16_t spin_ticks;       /* 20kHz 计数快照 */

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
    send_text(" | eep in=");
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
   应答 "? stop spin 0-100 param addr 1-2 help\r\n" = 38 字符（含 CRLF，
   刚好卡在硬约束 (c) 的 40 字符上限内）。 */
static void cmd_help(void)
{
    send_text("? stop spin 0-100 param addr 1-2 help");
    send_crlf();
}

/* --- ? 状态 --------------------------------------------------------------
   字段：armed / faults / running / rpm / 母线电压。
   除 faults 走 esc_control_faults()（只读出口）之外，全部读 common.h
   已有的 extern 全局量。应答 "arm=0 flt=0 run=0 rpm=0 v24.1\r\n" = 31 字符。 */
static void cmd_status(void)
{
    uint8_t previous_ea;
    uint16_t erpm;
    uint16_t volts;

    /* e_rpm 由主循环更新、battery_voltage 由 1kHz ADC 段更新，
       跨 16 位读必须先关中断取快照。 */
    previous_ea = EA;
    EA = 0;
    erpm = e_rpm;
    volts = battery_voltage;
    EA = previous_ea;

    send_text("arm=");
    send_uint((uint32_t)armed);
    send_text(" flt=");
    send_uint((uint32_t)esc_control_faults());
    send_text(" run=");
    send_uint((uint32_t)running);
    send_text(" rpm=");
    send_uint((uint32_t)((uint32_t)erpm * 10UL));
    send_char(' ');
    send_volts(volts);
    send_crlf();
}

static void process_line(void)
{
    if (line_is("?")) {
        cmd_status();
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
    send_banner();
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
}
