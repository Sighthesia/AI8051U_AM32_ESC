/*
 * debug_uart.c —— 调试控制台：**应答式**命令解析 + ping/report/status/test/set
 *
 * ⚠⚠⚠ **2026-10-04：改成严格应答式 —— 固件在没收到请求时不发一个字节。**
 *
 * 物理原因：CN3（P1.6/P1.7）上**两颗 MCU 的 RX 并联**，TX 各自经 BAT54
 * 二极管或到同一根线。两片都在发 → 两路信号叠加 → 主机收到 `0x3F 0xFF …`
 * 这类非法位模式，什么都读不出来。给命令加 `@<n>` 前缀只解决了「回话」
 * 方向；**主动发言**（1 Hz 信标、上电自检报告、启动轨迹、复位诊断）仍然
 * 会撞。所以这次把一切主动发言全部取消：
 *
 *   · 1 Hz 信标          → 删除（本文件 / stc8051u_it.c / main.c 三处）
 *   · `AM32 debug UART ready` → 删除（main.c，两处）
 *   · `RSTCAUSE wdt=`    → 删除（main.c），改由 `ping` 的 `boot=` 回答
 *   · 上电自检报告        → 填 RAM，主机用 `report` 问
 *   · 启动轨迹 `ESC_BOOT_STEP` → 记 RAM，主机用 `status`/`report` 的 `trace=` 问
 *   · 复位诊断 `RST <reason> …` → 记 RAM，主机用 `status` 的 `rst=` 问
 *
 * 现在全工程「固件发出字节」只剩 debugUartPoll() 这一条路径，而它只在
 * 真的收到一行命令时才走到发送分支（验收方式见 AGENTS.md）。
 *
 * 传输层（收发）**不是本文件的事**：2026-10-03 之前这里是 P3.0/P3.1 的
 * 软件 UART（INT4 检测起始边沿 + TMR3 逐位移位，19200 8N1），现在整条线
 * 搬到控制总线 UART1（P1.6 RX / P1.7 TX，115200 8N1），与飞控 KISS 帧同线。
 * 字节收发一律转发给 app/Mcu/8051u/Src/uart.c：
 *     debugUartRead()     → escSerialRead()
 *     debugUartWriteByte()→ escSerialWriteByte()（TX 环 + TI 中断，非阻塞）
 *     debugUartTxIdle()   → escSerialTxIdle()
 *
 * ⚠⚠ **为什么必须离开软件 UART**（不是风格问题，是硬件事实）：
 *   手册 §13.3 向量/优先级查询次序表 + §13.4.3 优先级寄存器：
 *     PX4/PX4H  = IP2^4/IP2H^4  → 属于 **INT4**
 *     PS3/PS3H  = IP3^0/IP3H^0  → 属于 **UART3**，不是 Timer3
 *     PS4/PS4H  = IP3^1/IP3H^1  → 属于 **UART4**，不是 Timer4
 *     Timer3、Timer4、INT2、INT3、Timer2 **没有优先级位，硬件固定 0 级**
 *   厂商头 stc8051u_32bit.h:225/235 确实声明了 `sbit PX4 = IP2^4;`
 *   `sbit PX4H = IP2H^4;`，但只给了地址没写归属 —— 之前误读成 TMR4 的。
 *
 *   于是软件 UART 的两个中断（INT4 起始边沿、TMR3 位采样）**都固定 0 级**，
 *   和同样固定 0 级的 TMR4（20kHz 主循环，占每 50µs 中的 27~55µs）**彼此
 *   无法抢占**：起始边沿最多被压掉一整个 ISR 时长，而起始位只有 52µs；
 *   位采样同样排队错位。**TMR3 的饥饿没有任何寄存器位可修**，软件 UART 在
 *   结构上就不可用 —— 症状正是「信标发得出去、一条命令都不回」。
 *
 * 归属：控制台逻辑归本文件；字节传输归 uart.c。
 */
#include "debug_uart.h"
#include "uart.h"
#include "peripherals.h"
#include "targets.h"
#include "common.h"
#include "runtime_config.h"
#include "motor_test.h"
#include "eeprom.h"        /* eepromBuffer.eeppack.telemetry_on_interval */
#include "version.h"       /* VERSION_MAJOR / VERSION_MINOR */
#include "adc.h"           /* status 里的 ADC 原始量诊断 */

#if ESC_DEBUG_UART_ENABLE

/* ⚠ C251 的坑：变量**先被引用、后定义**时，编译器会把那次引用当成隐式声明
 *   `extern int xxx`，然后在真正的定义处报
 *   `error C53: redefinition of 'xxx': different basic types`，
 *   连带的 C73/C83/C100/C122 全是它的次生错误。
 *   `debug_uart_con_total` 正是这样：debugUartWritePong()（第 450 行附近）
 *   引用它，而定义在第 530 行附近的 debugUartPushRx() 之前 —— 所以必须在这里
 *   显式前置声明。 */
extern volatile uint16_t debug_uart_con_total;

extern volatile char armed;
/* ⚠ 必须与 app/Inc/common.h / app/Src/main.c 一致（含 volatile）：
 *   running 由 main() 写、被 TMR4 的 20kHz 循环读。 */
extern volatile uint8_t running;
extern uint16_t battery_voltage;
extern volatile uint32_t zero_crosses;
extern volatile uint16_t esc_serial_frames_ok;

/* ---- 2026-10-04 应答式：以下三个来自 app/Src，跨文件接口 ----
 * ⚠ 与 app/Src/main.c / esc_serial.c 的接口沿用本文件既有做法：直接在 .c
 *   里 extern 声明（那两个文件也一样），不新建头 —— 见 esc_serial.c 顶部
 *   「与 app/Src/main.c 的接口」那段注释。
 *   ⚠ 这三个符号**只在 ESC_DEBUG_UART_ENABLE 时被引用**，所以用同样的 #if
 *   包住；关掉调试控制台的配置（build-bench 之外的诊断镜像）不会因为缺声明
 *   而报错。 */

/* 上电自检报告文本（app/Src/esc_serial.c 的 escSerialBootReport() 填的）。
 * ⚠ 返回的是**内部缓冲的指针**，不是拷贝 —— 不要保存它，下次 report
 *   会重填。 */
extern const char *escBootReportText(uint8_t *len);

/* 启动轨迹（app/Src/main.c 的 ESC_BOOT_STEP 宏 → escBootTraceMark()）。
 * ⚠ 这两个函数读的是**绝对地址区**（0x7040），不是链接器分配的对象 ——
 *   因为 C251 的 START251.A51 每次启动都清空 EDATA/XDATA/HDATA，而轨迹
 *   恰恰要跨软复位存活。理由见 main.c 的注释。 */
extern uint8_t escBootTraceLength(void);
extern char    escBootTraceChar(uint8_t i);

/* 复位诊断（app/Src/main.c，同样在绝对地址区 0x7000）。
 * 返回 0（NULL）= 本次上电还没触发过软复位，或 RAM 没跨复位保留。 */
typedef struct {
    uint8_t  magic;
    uint8_t  valid;
    char     reason[20];
    uint16_t signaltimeout;
    uint8_t  armed;
    uint8_t  cell_count;
    uint16_t battery_voltage;
    uint16_t tenkhzcounter;
} esc_reset_diag_t;
extern const esc_reset_diag_t *escResetDiagGet(void);

/* 复位原因（WDT_FLAG 采样，board_protection.c 的 initAfterJump 里做的）。
 * 1 = 上电/看门狗复位，0 = 软件复位（SWRST）。
 * ⚠ 以前这个值是开机无条件发一行 `RSTCAUSE wdt=` 的，那一行 2026-10-04
 *   删掉了（两片叠加），现在改成在这里按需回答。 */
extern uint8_t escResetCauseWdtFlag(void);

/* ------------------------------------------------------------------ *
 * 控制台自己的 16 字节接收小环
 *
 * 为什么不直接读 escSerialRead()：那条环归 KISS 解析器
 * （app/Src/esc_serial.c 的 escSerialPoll）所有，它在等帧头时把可打印
 * ASCII 转发到这里。两个消费者必须各有一份缓冲，否则一行命令的后半段
 * 会被 KISS 状态机当成帧内容吞掉。
 *
 * ⚠ 16 字节够用：最长的命令是 `set node 1`（10 字节）和
 *   `test run 20 2000`（15 字节），加上 \r\n 在 16 字节内。
 *   溢出的字节直接丢（命令本来就超长，丢尾字符等于主机没打完）。
 *   单写者 = escSerialPoll()，单读者 = debugUartPoll()，两者都在主循环，
 *   不需要关中断。
 * ------------------------------------------------------------------ */
/* 控制台 RX 环 32 字节（可用 31）。⚠ 从 16 提到 32 的原因：加了 `@n ` 前缀之后
 * 最长的命令变成 `@1 test run 20 2000` = 19 字符，加 CR/LF 是 21 字节，原来
 * 16 字节的环（可用 15）装不下。主循环每圈只取一个字节、115200 下 87µs 才来
 * 一个字节，理论上来不及积压；但环满时 `debugUartPushRx()` 是**静默丢弃**的 ——
 * 丢一个字符整条命令就变成 `ERR`，现象看起来却像固件解析错了。宁可多花 16 字节
 * near memory 也不要这种难查的故障。 */
#define DEBUG_UART_RX_MASK   0x1FU
#define DEBUG_UART_RX_SIZE   32U

static volatile uint8_t rx_buffer[DEBUG_UART_RX_SIZE];
static volatile uint8_t rx_head;
static volatile uint8_t rx_tail;

/* 命令行缓冲 32 字节（可用 31），与上面 RX 环的理由一致：`@1 test run 20 2000`
 * 是 19 字符。装不下时 `debugUartPoll()` 收尾会把 command_length 清零重同步，
 * 现象是「命令偶尔没反应」。 */
static char command_line[32];
static uint8_t command_length;

/* ------------------------------------------------------------------ *
 * 每秒设备信息信标 —— **2026-10-04 整段删除**
 *
 * 它存在的理由（2026-10-03）是「这是唯一能把『固件没跑 / TX 没驱动 / 接线错
 * / 波特率错』四种情况一次分开的手段 —— 上电后不看任何东西也会自己开口」。
 *
 * ⚠⚠ 但这个理由在 CN3 是**两颗 MCU 共享**的线面前不成立：两颗都发信标时，
 *   两路信号经 BAT54 二极管或叠加成乱码，主机一行也读不出来 —— 它想区分的
 *   那几种情况里，「固件没跑」这一种反而变成了「收到乱码」，无法区分。
 *   换句话说：**主动发言在这个拓扑下是自毁的诊断手段**。
 *
 * 所以现在改成纯应答式：主机发 `@1 ping`，收到 `PONG ...` 说明固件在跑、
 * P1.7 在驱动；带 `@n` 点名保证拿到的是**这一片**的答案，天然没有叠加。
 * 代价是「什么都不做就听不到任何东西」—— 但那本来也是唯一能同时听清
 * 两片的办法。
 *
 * 被删掉的东西：beacon_div / beacon_due / DEBUG_UART_BEACON_TICKS /
 * debugUartTick() / debugUartService()，以及 stc8051u_it.c 里 20kHz 中断
 * 中对 debugUartTick() 的那一行调用、main.c 主循环里的 debugUartService()。
 * ------------------------------------------------------------------ */

static void debugUartWriteVersion(void)
{
    /* ⚠ minor 必须是 volatile：VERSION_MINOR 是编译期常量 21，直接写
     *   `if (VERSION_MINOR < 10U)` 会被常量折叠掉，然后报
     *   warning C183: dead assignment eliminated + C177: unreachable code。
     *   （这版固件恰好不触发，但改版本号到 8/9 时补零逻辑会被悄悄删掉。）
     *   走一次 volatile 变量，折叠就断了。 */
    volatile uint16_t minor;

    debugUartWriteUint((uint32_t)VERSION_MAJOR);
    debugUartWriteText(".");
    minor = (uint16_t)VERSION_MINOR;
    if (minor < 10U) {
        debugUartWriteText("0");
    }
    debugUartWriteUint((uint32_t)minor);
}

/* 设备标识：编号 + 版本 + 时钟源。三个字段都是「这块板子是谁」的关键信息，
 * 且都能在不用接飞控的情况下读出来。 */
static void debugUartWriteInfo(void)
{
    debugUartWriteText("node=");
    debugUartWriteUint((uint32_t)runtimeConfigNodeAddress());
    debugUartWriteText(" fw=");
    debugUartWriteVersion();
    debugUartWriteText(" clk=");
#if ESC_CLOCK_SOURCE == ESC_CLOCK_IRC
    debugUartWriteText("48M");
#else
    debugUartWriteText("40M");
#endif
}

/* 回显主机发来的原始字节。非可打印字符换成 '.'，免得收到乱码时
 * 回包里再出现乱码，两边都读不下去。 */
static void debugUartWriteEcho(const char *text, uint8_t length)
{
    uint8_t i;
    uint8_t ch;

    for (i = 0; i < length; i++) {
        ch = (uint8_t)text[i];
        if (ch < 0x20U || ch > 0x7EU) {
            ch = (uint8_t)'.';
        }
        debugUartWriteByte(ch);
    }
}

static uint8_t debugUartIsSetNode(uint8_t node)
{
    return (uint8_t)(command_length == 10U &&
                     command_line[0] == 's' && command_line[1] == 'e' &&
                     command_line[2] == 't' && command_line[3] == ' ' &&
                     command_line[4] == 'n' && command_line[5] == 'o' &&
                     command_line[6] == 'd' && command_line[7] == 'e' &&
                     command_line[8] == ' ' && command_line[9] == ('0' + node));
}

static uint16_t debugUartParseNumber(uint8_t start, uint8_t *ok)
{
    uint16_t value = 0;
    uint8_t i = start;

    *ok = 0;
    while (i < command_length && command_line[i] == ' ') {
        i++;
    }
    if (i >= command_length || command_line[i] < '0' || command_line[i] > '9') {
        return 0;
    }
    *ok = 1;
    while (i < command_length && command_line[i] >= '0' && command_line[i] <= '9') {
        value = (uint16_t)(value * 10U + (uint16_t)(command_line[i] - '0'));
        i++;
    }
    return value;
}

static uint8_t debugUartHandleMotorTest(void)
{
    uint8_t ok;
    uint16_t duty;
    uint16_t duration;
    uint8_t separator;

    if (command_length == 8U &&
        command_line[0] == 't' && command_line[1] == 'e' &&
        command_line[2] == 's' && command_line[3] == 't' &&
        command_line[4] == ' ' && command_line[5] == 'a' &&
        command_line[6] == 'r' && command_line[7] == 'm') {
        motorTestArm();
#if !ESC_MOTOR_TEST_ENABLE
        return 6U;
#else
        return motorTestIsArmed() ? 1U : (driverFaultPresent() ? 7U : 4U);
#endif
    }
    if (command_length == 9U &&
        command_line[0] == 't' && command_line[1] == 'e' &&
        command_line[2] == 's' && command_line[3] == 't' &&
        command_line[4] == ' ' && command_line[5] == 's' &&
        command_line[6] == 't' && command_line[7] == 'o' &&
        command_line[8] == 'p') {
        motorTestStop();
        return 2U;
    }
    if (command_length < 10U || command_line[0] != 't' ||
        command_line[1] != 'e' || command_line[2] != 's' ||
        command_line[3] != 't' || command_line[4] != ' ' ||
        command_line[5] != 'r' || command_line[6] != 'u' ||
        command_line[7] != 'n' || command_line[8] != ' ') {
        return 0;
    }

    duty = debugUartParseNumber(9U, &ok);
    if (!ok) {
        return 3U;
    }
    separator = 9U;
    while (separator < command_length && command_line[separator] >= '0' &&
           command_line[separator] <= '9') {
        separator++;
    }
    duration = debugUartParseNumber((uint8_t)(separator + 1U), &ok);
    if (!ok) {
        return 3U;
    }
    if (duty == 0U || duty > MOTOR_TEST_MAX_DUTY_PERCENT ||
        duration == 0U || duration > MOTOR_TEST_MAX_DURATION_MS) {
        return 3U;
    }
#if !ESC_MOTOR_TEST_ENABLE
    return 6U;
#else
    if (!motorTestIsArmed()) {
        return 4U;
    }
    if (driverFaultPresent() || driverFaultLatched()) {
        return 7U;
    }
    return motorTestRun((uint8_t)duty, duration) ? 5U : 4U;
#endif
}

/* ------------------------------------------------------------------ *
 * `trace=` 字段（启动轨迹）
 *
 * ⚠ 长度固定 = ESC_BOOT_TRACE_SLOTS 个字符，没走到的步骤补 '.'，于是
 *   「停在哪」一眼能看出来，不必数位置：
 *     trace=2345678   走完了
 *     trace=2345..    停在 playStartupTune() 之前（'6' 之后）
 *     trace=........  一步都没走到（main() 开头就挂了）
 *
 * ⚠ escBootTraceChar() 在越界时返回 '.' 而不是 '\0'，所以状态行不会被
 *   截断 —— 这也正是它与普通「按 '\0' 收尾的字符串」不同的地方。
 *   步数见 targets.h 的 ESC_BOOT_TRACE 注释（'1'..'8'）。
 * ------------------------------------------------------------------ */
#define ESC_BOOT_TRACE_SLOTS  7U      /* 实际发出的步是 '2'..'8' */

static void debugUartWriteBootTrace(void)
{
    uint8_t i;

    debugUartWriteText(" trace=");
    for (i = 0; i < ESC_BOOT_TRACE_SLOTS; i++) {
        debugUartWriteByte((uint8_t)escBootTraceChar(i));
    }
}

/* ------------------------------------------------------------------ *
 * `rst=` 字段（复位诊断）
 *
 * 打印上一次软复位的记录。⚠ `rst=0` 时**不打后面那些字段** —— 那些值在
 * 「本次上电还没软复位过」时是没有意义的（全是本次上电刚跑起来的初始值，
 * 读出来只会误导人）。
 * ------------------------------------------------------------------ */
static void debugUartWriteResetDiag(void)
{
    const esc_reset_diag_t *d = escResetDiagGet();

    debugUartWriteText(" rst=");
    if (d == (const esc_reset_diag_t *)0) {
        debugUartWriteText("0");
        return;
    }
    debugUartWriteText("1 ");
    debugUartWriteText(d->reason);
    debugUartWriteText(" st=");
    debugUartWriteUint((uint32_t)d->signaltimeout);
    debugUartWriteText(" armed=");
    debugUartWriteUint((uint32_t)d->armed);
    debugUartWriteText(" cell=");
    debugUartWriteUint((uint32_t)d->cell_count);
    debugUartWriteText(" vin=");
    debugUartWriteUint((uint32_t)d->battery_voltage);
    debugUartWriteText(" tenk=");
    debugUartWriteUint((uint32_t)d->tenkhzcounter);
}

static void debugUartWriteStatus(void)
{
    debugUartWriteText("node=");
    debugUartWriteUint((uint32_t)runtimeConfigNodeAddress());
    /* console= 0 = 广播（两颗都发言）；1/2 = 只有该节点发言。
     * ⚠ 2026-10-04：应答式之后**已经没有常态的主动发言了**（信标、上电
     *   自检报告、启动轨迹、复位诊断全部改成「存 RAM 等主机来问」），
     *   这个 latch 现在只掐**遥测**（ESC_SERIAL_TELEMETRY_ENABLE=1 时
     *   escSerialWrite() 是唯一的主动发言）。机制保留，理由见
     *   runtime_config.h 里 byte 5 的注释。 */
    debugUartWriteText(" console=");
    debugUartWriteUint((uint32_t)runtimeConfigConsoleNode());
    debugUartWriteText(" cfg=");
    debugUartWriteText(runtimeConfigIsValid() ? "flash" : "default");
    debugUartWriteText(" armed=");
    debugUartWriteUint((uint32_t)armed);
    debugUartWriteText(" run=");
    debugUartWriteUint((uint32_t)running);
    debugUartWriteText(" v=");
    debugUartWriteUint((uint32_t)battery_voltage);
    debugUartWriteText(" zc=");
    debugUartWriteUint(zero_crosses);
    debugUartWriteText(" ok=");
    debugUartWriteUint((uint32_t)esc_serial_frames_ok);
    /* ADC 原始量：直接读硬件返回了什么，不必从 battery_voltage 反推。
     * adh/adl 是 ADC_RES/ADC_RESL 快照，cfg 是 ADCCFG 回读（看 RESFMT）。 */
    debugUartWriteText(" rawv=");
    debugUartWriteUint((uint32_t)ADC_raw_volts);
    debugUartWriteText(" rawi=");
    debugUartWriteUint((uint32_t)ADC_raw_current);
    debugUartWriteText(" adh=");
    debugUartWriteUint((uint32_t)adc_dbg_res_hi);
    debugUartWriteText(" adl=");
    debugUartWriteUint((uint32_t)adc_dbg_res_lo);
    debugUartWriteText(" cfg=");
    debugUartWriteUint((uint32_t)adc_dbg_cfgfmt);
    /* ⚠ 追加在最后，不动任何现有字段 —— 老的解析脚本不会被打断。 */
    debugUartWriteBootTrace();
    debugUartWriteResetDiag();
    debugUartWriteText("\r\n");
}

/* ------------------------------------------------------------------ *
 * `ping` 命令 —— 应答式固件的「我活着，而且我是谁」
 *
 * 这一条替代了 2026-10-04 删掉的 1 Hz 信标和开机横幅：
 *   · 收到 PONG           → 固件在跑、P1.7 在驱动、这一片就是它
 *   · 发了 `ping` 没回音  → 接收方向不通（查 P1.6 接线 / RX-TX 接反 /
 *                          GND 没共地），或者固件没跑
 * 带 `@1` 前缀时拿到的是 node=1 的答案，**不会**被另一片的 TX 污染。
 *
 * `boot=` 是复位原因：0 = 软件复位（SWRST，即信号超时那条路），1 = 上电或
 * 看门狗。它替代了以前开机无条件发的 `RSTCAUSE wdt=` 那一行。
 * ------------------------------------------------------------------ */
static void debugUartWritePong(void)
{
    debugUartWriteText("PONG ");
    debugUartWriteInfo();
    debugUartWriteText(" nf=");
    debugUartWriteUint((uint32_t)(driverFaultPresent() ? 1U : 0U));
    debugUartWriteText(" armed=");
    debugUartWriteUint((uint32_t)armed);
    debugUartWriteText(" run=");
    debugUartWriteUint((uint32_t)running);
    debugUartWriteText(" v=");
    debugUartWriteUint((uint32_t)battery_voltage);
    debugUartWriteText(" zc=");
    debugUartWriteUint(zero_crosses);
    debugUartWriteText(" ok=");
    debugUartWriteUint((uint32_t)esc_serial_frames_ok);
    debugUartWriteText(" boot=");
    debugUartWriteUint((uint32_t)escResetCauseWdtFlag());
    /* ⚠ `tele=` 是「**唯一还可能主动发言的开关**」的可观测值。
     *   telemetry_on_interval = 0（出厂值，eeprom.c 的 byte 31）时，
     *   main.c 的 `if (send_telemetry)` 永远不会成立，固件就是纯应答式。
     *   一旦有人把它改成非 0，主循环会**无条件**周期性发 10 字节遥测帧
     *   （设计书 §5b），两颗 MCU 同时发则线上叠加 —— 那时 `tele=` 就能
     *   在上板前一眼看出来，不必等到输出变成乱码才发现。
     *   ⚠ 它属于上游遥测机制，本次改动**没有**碰它（见 AGENTS.md）。 */
    debugUartWriteText(" tele=");
    debugUartWriteUint((uint32_t)eepromBuffer.eeppack.telemetry_on_interval);

    /* ---- 链路分层判据 ----------------------------------------------
     * 应答式固件不主动发言，所以「主机什么都没收到」至少有四种完全不同的
     * 原因，光看输出分不开。这四个计数器一条 `ping` 就把它们分开：
     *
     *   rx=0            主机一个字节都没送到 P1.6 → 接线 / RX-TX 接反 / 没共地
     *   rx>0 con=0      字节进了 UART 却没分流到控制台 → 分流判据 / 波特率
     *   con>0 tx=0      命令收到了但没匹配上 → 命令解析
     *   tx>0 主机仍收不到 → TX 侧 → **口模式 / 波特率**
     *                    （P1.7 曾经配成准双向口，驱动不动 33Ω 总线，
     *                     见 board_gpio.c 的 GPIO_Init）
     */
    debugUartWriteText(" rx=");
    debugUartWriteUint((uint32_t)esc_uart_rx_total);
    debugUartWriteText(" con=");
    debugUartWriteUint((uint32_t)debug_uart_con_total);
    debugUartWriteText(" tx=");
    debugUartWriteUint((uint32_t)esc_uart_tx_total);
}

/* ------------------------------------------------------------------ *
 * `report` 命令 —— 把「存进 RAM 的上电自检 + 启动轨迹」一次交出来
 *
 * 这两样东西以前都是**每次上电无条件发**的（分别来自
 * `escSerialBootReport()` 和 `ESC_BOOT_STEP()`），在 CN3 这个两颗 MCU
 * 共享的拓扑下必然叠加。现在它们记在 RAM 里，只有主机点名问的时候才出现：
 *   1. 上电自检行（node / clk / pw / nf / fw / ep）+ 那行 no-signal 注释
 *   2. `trace=` 启动轨迹
 *
 * ⚠ 用 debugUartWriteText() 原样转发 escBootReportText() 的内容，而不是
 *   自己重新格式化：那份文本的**格式**只有一个来源（esc_serial.c），
 *   两处各写一遍必然漂移。
 * ------------------------------------------------------------------ */
static void debugUartWriteReport(void)
{
    uint8_t len = 0U;
    const char *text = escBootReportText(&len);

    if (len > 0U) {
        /* ⚠ 逐字节发而不是 debugUartWriteText(text)：那份文本以 \r\n 开头，
         *   按 '\0' 收尾，语义上可以直接转发，但**必须**确认它没有内嵌
         *   '\0'。esc_serial.c 的 bootPut() 是按 '\0' 追加的，所以内嵌
         *   '\0' 不可能存在 —— 逐字节发还能顺手把非可打印字符挡掉，
         *   防止上电时那块 RAM 的随机内容变成控制字符打到总线上。 */
        uint8_t i;
        uint8_t ch;

        for (i = 0; i < len; i++) {
            ch = (uint8_t)text[i];
            if (ch < 0x20U || ch > 0x7EU) {
                ch = (uint8_t)'.';
            }
            debugUartWriteByte(ch);
        }
    }
    debugUartWriteBootTrace();
    debugUartWriteText("\r\n");
}

void debugUartInit(void)
{
    /* ⚠⚠ 只复位解析器状态，**一个引脚都不碰**。
     *
     * 2026-10-03 之前这里配的是 P3.0（输入带上拉）+ P3.1（推挽空闲高），
     * 因为那是软件 UART 的 RX/TX。现在控制台走 UART1 的 P1.6/P1.7，
     * 由 uart.c 的 UART1_Init() 负责。
     *
     * P3.0/P3.1 现在**完全交还给 ISP**（U4/U8 的 BSL 口）：把它们配成推挽
     * 输出会和 USB 转串口芯片的 TX 顶在一起打架，而它们同时还是 BSL 检测
     * 脚（手册 p.55：上电时 P3.0/P3.1/P3.2 不能同时为低，否则进 USB 下载
     * 模式）。ESC_BRINGUP_LED=1 的诊断镜像会另行走示波器信标路径，
     * 两者由 targets.h 的互斥检查隔开。
     *
     * 之前这里写过的两处中断优先级配置也已删除，因为对应的中断本身没了：
     *   · `PX4 = 1; PX4H = 0;` —— 错。PX4/PX4H 是 IP2^4/IP2H^4，属于
     *     **INT4**（手册 §13.3 表里 INT4 向量 16、优先级位 PX4/PX4H），
     *     不是 TMR4 的。写它等于每次开调试口都改 INT4 的优先级。
     *   · `PS3H = 1; PS3 = 0;` —— 错。PS3/PS3H 是 IP3^0/IP3H^0，属于
     *     **UART3**（向量 17），不是 Timer3。TMR3 在手册里**没有优先级位**，
     *     硬件固定 0 级。
     *
     * ⚠ 2026-10-04：这里原来的 `beacon_div = 0; beacon_due = 0;` 也删了
     *   —— 1 Hz 信标整个取消（见文件里那段被删掉的信标注释）。 */
    rx_head = 0;
    rx_tail = 0;
    command_length = 0;
}

/* 转交给控制台的字节数。⚠ volatile 全局而不是 static + 取值函数：没人调用的
 * static 函数会被链接器整段丢掉（L16），计数器也会跟着消失。 */
volatile uint16_t debug_uart_con_total = 0;

void debugUartPushRx(uint8_t byte)
{
    uint8_t next = (uint8_t)((rx_head + 1U) & DEBUG_UART_RX_MASK);

    if (next != rx_tail) {
        rx_buffer[rx_head] = byte;
        rx_head = next;
        debug_uart_con_total++;
    }
}

/* ------------------------------------------------------------------ *
 * 单线上的节点寻址
 *
 * 物理事实：控制总线 CN3（P1.6/P1.7）上**两颗 MCU 的 RX 是并联的**。主机发一行
 * 命令，两片都收到、都回话，而 TX 各自经 BAT54 二极管或到同一根线 —— 两路信号
 * 在线上**叠加**，物理波形既不是字节 1 的也不是字节 2 的，上位机解析不出东西。
 *
 * 两层解法，分工不同、别混用：
 *
 *   1. **命令前缀 `@<n>`（瞬时）** —— `@1 status` 只有 node=1 执行并回话，
 *      另一片**完全静默**（连握手都不发）。它只影响这一条命令，不改任何状态。
 *      不带 `@` 前缀 = 广播 = 旧行为（单片台架最方便）。
 *
 *   2. **独占发言 `@<n>` 单独一行（持久）** —— 让 node=n 成为这台总线上**唯一**
 *      主动发言者。存 Flash（`runtime_config.c` 的 byte 5），所以**扛得住那块板子
 *      1.8 秒一次的 armed-timeout 软复位**。
 *
 *      `@*` 或 `@0` 解除独占 —— 这两条**不产生任何回执**（两颗都会执行，都回话
 *      就又撞一起了）。
 *
 * ⚠⚠ 2026-10-04：**应答式之后，这个 latch 现在只掐遥测。**
 *   常态的主动发言（信标、上电自检报告、启动轨迹、复位诊断）已经全部取消，
 *   所以「独占发言」在默认镜像下**没有任何可见效果** —— 这一点必须说清楚，
 *   否则会以为「不发声是因为被 latch 掐了」，实际是应答式本身就不发声。
 *   机制**保留**而不是删掉，理由：`ESC_SERIAL_TELEMETRY_ENABLE=1` 时
 *   `escSerialWrite()` 是**唯一**的主动发言，而两颗同时驱动 TX 会让帧变成
 *   不可解析的垃圾（设计书 §5b）。latch 就是为它准备的。
 *
 * ⚠ latch 只管**主动发言**，不管命令寻址：`@1` 之后仍然可以用 `@2 status`
 *   去问另一片。要区分这两件事，是因为「主动发言」撞车会毁掉整条输出的
 *   可读性，而「显式寻址」撞不撞车由主机自己控制。
 * ------------------------------------------------------------------ */
#define DEBUG_ADDR_NONE       0U   /* 不给我，静默丢弃 */
#define DEBUG_ADDR_BROADCAST  1U   /* 无前缀 / 广播 */
#define DEBUG_ADDR_RELEASE    2U   /* @* 或 @0：解除独占，不回执 */
#define DEBUG_ADDR_CLAIM      3U   /* @n 独占：给我，改状态并回执 */
#define DEBUG_ADDR_COMMAND    4U   /* @n 命令：给我，剥掉前缀后继续解析 */

static uint8_t debugUartApplyAddress(void)
{
    uint8_t node;

    if (command_line[0] != '@') {
        return DEBUG_ADDR_BROADCAST;
    }
    if (command_length < 2U) {
        return DEBUG_ADDR_NONE;
    }
    if (command_line[1] == '*') {
        return DEBUG_ADDR_RELEASE;
    }
    if (command_line[1] < '0' || command_line[1] > '9') {
        return DEBUG_ADDR_NONE;
    }

    node = (uint8_t)(command_line[1] - '0');
    if (node == 0U) {
        return DEBUG_ADDR_RELEASE;
    }
    if (node != runtimeConfigNodeAddress()) {
        /* 写给别人的。⚠ 必须**完全静默** —— 回一句 ERR 或 HS 就等于又制造一次
         * 叠加，让主机看到的那条线永远读不出来。 */
        return DEBUG_ADDR_NONE;
    }
    if (command_length == 2U) {
        return DEBUG_ADDR_CLAIM;
    }
    return DEBUG_ADDR_COMMAND;
}

/* 剥掉 `@n ` 前缀，让后面所有命令解析（含 debugUartHandleMotorTest()
 * 那一大串逐字节比较）**一行都不用改**。
 *
 * ⚠⚠⚠ 原来这里只剥了 **2 字节**（`@` 和数字），把 ` `@1 ping` 里的
 * **空格留在了第 0 位** —— 于是 `command_line[0] == ' '`，
 * `ping`/`status`/`report`/`save`/`load`/`defaults`/`test` **全部失配**，
 * 文档里每一条带地址的命令都只能得到 `ERR`。
 *
 * 而那个空格是文档语法的一部分（`@1 status`，不是 `@1status`），
 * 所以这是「按文档敲命令一条都不通」的直接原因。
 * 现在剥完 2 字节之后**再跳过所有空格**，两种写法都接受：
 * `@1 status` 与 `@1status` 等价。
 *
 * ⚠ 同理，任何命令本身也不该带前导空格 —— 主机若多敲一个空格就会失配。
 *   这里一并容忍，因为主机脚本里多一个空格是极容易发生的事。 */
static void debugUartStripAddress(void)
{
    uint8_t source;
    uint8_t i;

    source = 2U;
    while ((source < command_length) && (command_line[source] == ' ')) {
        source++;
    }

    i = 0U;
    while ((uint8_t)(source + i) < command_length) {
        command_line[i] = command_line[source + i];
        i++;
    }
    command_line[i] = '\0';
    command_length = i;
}

static void debugUartSetConsole(uint8_t node)
{
    if (runtimeConfigConsoleNode() == node) {
        return;              /* 已经是这个状态，别去擦 Flash */
    }
    runtimeConfigSetConsoleNode(node);
    if (runtimeConfigSave()) {
        debugUartWriteText("OK console=");
        debugUartWriteUint((uint32_t)node);
        debugUartWriteText(" saved\r\n");
    } else {
        /* 写不进去也要说，但要说清**内存里已经生效**了 —— 否则主机以为没生效，
         * 下一条命令又带着旧的独占状态来。 */
        debugUartWriteText("OK console=");
        debugUartWriteUint((uint32_t)node);
        debugUartWriteText(" WARN not-saved\r\n");
    }
}

void debugUartPoll(void)
{
    uint8_t byte;
    uint8_t test_result;
    uint8_t addr;

    if (!debugUartRead(&byte)) {
        return;
    }

    if (byte == '\r' || byte == '\n') {
        if (command_length == 0U) {
            return;
        }
        command_line[command_length] = '\0';

        addr = debugUartApplyAddress();
        if (addr == DEBUG_ADDR_NONE) {
            command_length = 0;
            return;
        }
        if (addr == DEBUG_ADDR_RELEASE) {
            /* 静默：两颗都执行、都回话就又撞了。信标双双回来就是成功标志。 */
            if (runtimeConfigConsoleNode() != RUNTIME_CONFIG_CONSOLE_BROADCAST) {
                runtimeConfigSetConsoleNode(RUNTIME_CONFIG_CONSOLE_BROADCAST);
                runtimeConfigSave();
            }
            command_length = 0;
            return;
        }
        if (addr == DEBUG_ADDR_CLAIM) {
            debugUartSetConsole(runtimeConfigNodeAddress());
            command_length = 0;
            return;
        }
        if (addr == DEBUG_ADDR_COMMAND) {
            debugUartStripAddress();
        }

        /* 握手：主机发来任何一行，先无条件回一条 HS。
         * 这一条同时证明两件事 —— RX 真的收到了（UART1 P1.6），
         * 且 TX 真的发得出去（P1.7）。只有信标的话，RX 坏了完全看不出来。 */
        debugUartWriteText("HS ");
        debugUartWriteInfo();
        debugUartWriteText(" rx=");
        debugUartWriteUint((uint32_t)command_length);
        debugUartWriteText(" echo=");
        debugUartWriteEcho(command_line, command_length);
        debugUartWriteText("\r\n");

        test_result = debugUartHandleMotorTest();
        if (command_length == 1U && command_line[0] == '?') {
            debugUartWriteText("REPLY-ONLY: this firmware sends nothing until you send.\r\n");
            debugUartWriteText("commands: ping,report,status,set node,save,load,defaults,test arm|run|stop\r\n");
            debugUartWriteText("  ping    PONG node=.. fw=.. clk=.. nf=.. boot=..  (is it alive)\r\n");
            debugUartWriteText("  report  boot self-check line + trace=  (last power-on)\r\n");
            debugUartWriteText("  status  node/armed/run/v/zc/ok + trace= + rst=\r\n");
            debugUartWriteText("addressing: @1 <cmd> runs on node 1 only (no reply from the other);\r\n");
            debugUartWriteText("            @1 (alone) makes this node the sole talker (telemetry latch);\r\n");
            debugUartWriteText("            @* or @0 releases it (no reply; it is silent either way)\r\n");
        } else if (debugUartIsSetNode(1U) || debugUartIsSetNode(2U)) {
            runtimeConfigSetNodeAddress((uint8_t)(command_line[9] - '0'));
            debugUartWriteText("OK node\r\n");
        } else if (command_length == 4U && command_line[0] == 's' &&
                   command_line[1] == 'a' && command_line[2] == 'v' &&
                   command_line[3] == 'e') {
            motorTestStop();
            if (runtimeConfigSave()) {
                debugUartWriteText("OK saved\r\n");
            } else {
                debugUartWriteText("ERR save\r\n");
            }
        } else if (command_length == 4U && command_line[0] == 'l' &&
                   command_line[1] == 'o' && command_line[2] == 'a' &&
                   command_line[3] == 'd') {
            motorTestStop();
            runtimeConfigLoad();
            debugUartWriteText(runtimeConfigIsValid() ? "OK loaded\r\n" : "ERR invalid\r\n");
        } else if (command_length == 8U && command_line[0] == 'd' &&
                   command_line[1] == 'e' && command_line[2] == 'f' &&
                   command_line[3] == 'a' && command_line[4] == 'u' &&
                   command_line[5] == 'l' && command_line[6] == 't' &&
                   command_line[7] == 's') {
            motorTestStop();
            runtimeConfigRestoreDefaults();
            debugUartWriteText("OK defaults\r\n");
        } else if (test_result == 1U) {
            debugUartWriteText("OK armed\r\n");
        } else if (test_result == 2U) {
            debugUartWriteText("OK stopped\r\n");
        } else if (test_result == 5U) {
            debugUartWriteText("OK running\r\n");
        } else if (test_result == 4U) {
            debugUartWriteText("ERR not-armed\r\n");
        } else if (test_result == 3U) {
            debugUartWriteText("ERR range\r\n");
        } else if (test_result == 6U) {
            debugUartWriteText("ERR power-disabled\r\n");
        } else if (test_result == 7U) {
            debugUartWriteText("ERR fault\r\n");
        } else if (command_length == 6U &&
                   command_line[0] == 's' && command_line[1] == 't' &&
                   command_line[2] == 'a' && command_line[3] == 't' &&
                   command_line[4] == 'u' && command_line[5] == 's') {
            debugUartWriteStatus();
        } else if (command_length == 4U &&
                   command_line[0] == 'p' && command_line[1] == 'i' &&
                   command_line[2] == 'n' && command_line[3] == 'g') {
            /* 应答式固件的「我活着」。带 `@n` 前缀时拿到的是**这一片**的
             * 答案，不会被另一片的 TX 叠加污染。 */
            debugUartWritePong();
        } else if (command_length == 6U &&
                   command_line[0] == 'r' && command_line[1] == 'e' &&
                   command_line[2] == 'p' && command_line[3] == 'o' &&
                   command_line[4] == 'r' && command_line[5] == 't') {
            /* 上面已经无条件回过一条 HS 握手了，这里再把「存进 RAM 的
             * 上电自检报告 + 启动轨迹」交出来 —— 它们以前是每次上电
             * 无条件发出去的，现在只在被问到时才出现。 */
            debugUartWriteReport();
        } else {
            debugUartWriteText("ERR\r\n");
        }
        command_length = 0;
        return;
    }

    if (command_length < (uint8_t)(sizeof(command_line) - 1U)) {
        command_line[command_length] = (char)byte;
        command_length++;
    } else {
        command_length = 0;
    }
}

/* ⚠ 2026-10-04：debugUartTick() 与 debugUartService() **整段删除**。
 *   它们是 1 Hz 信标的计数器与发送端；信标是「没收到请求就发字节」，与
 *   应答式固件的前提直接冲突。同一次改动还删掉了：
 *     · stc8051u_it.c 里 20kHz 中断对 debugUartTick() 的调用；
 *     · main.c 主循环里的 debugUartService()；
 *     · debug_uart.h 里这两个函数的声明。
 *   于是「固件发出字节」这件事在全工程只剩 debugUartPoll() 一条路径，
 *   而它只在真的收到一行命令时才走到发送分支。
 *   核对方法见 AGENTS.md「验收 6」的调用点清单。 */

void debugUartWriteUint(uint32_t value)
{
    char digits[11];
    uint8_t count = 0;

    if (value == 0UL) {
        debugUartWriteByte((uint8_t)'0');
        return;
    }
    while (value != 0UL && count < 10U) {
        digits[count] = (char)('0' + (uint8_t)(value % 10UL));
        value /= 10UL;
        count++;
    }
    while (count != 0U) {
        count--;
        debugUartWriteByte((uint8_t)digits[count]);
    }
}

/* ------------------------------------------------------------------ *
 * 传输层转发
 *
 * 字节收发的唯一实现在 app/Mcu/8051u/Src/uart.c：UART1 的 RX 环 + TX 环，
 * 收发都由向量 4 的 ISR 驱动，主循环只入队/出队，不再自旋等 TI。
 * 两个使用者（KISS 帧解析器 esc_serial.c、调试控制台本文件）共用同一套
 * 发送状态机，不存在第二套。
 * ------------------------------------------------------------------ */
uint8_t debugUartRead(uint8_t *byte)
{
    uint8_t previous_ea = EA;
    uint8_t got = 0;

    EA = 0;
    if (rx_tail != rx_head) {
        *byte = rx_buffer[rx_tail];
        rx_tail = (uint8_t)((rx_tail + 1U) & DEBUG_UART_RX_MASK);
        got = 1;
    }
    EA = previous_ea;
    return got;
}

void debugUartWriteByte(uint8_t byte)
{
    escSerialWriteByte(byte);
}

void debugUartWriteText(const char *text)
{
    while (*text != '\0') {
        debugUartWriteByte((uint8_t)*text);
        text++;
    }
}

uint8_t debugUartTxIdle(void)
{
    return escSerialTxIdle();
}

#endif /* ESC_DEBUG_UART_ENABLE */
