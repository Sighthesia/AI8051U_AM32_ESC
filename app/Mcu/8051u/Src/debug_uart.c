/*
 * debug_uart.c —— 调试控制台：命令解析 + 每秒信标 + 握手 + status + test/set
 *
 * 传输层（收发）**不再是本文件的事**：2026-10-03 之前这里是 P3.0/P3.1 的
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
 *   位采样同样排队错位。**TMR3 的饥饿没有任何寄存器位能修**，软件 UART 在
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
#include "version.h"       /* VERSION_MAJOR / VERSION_MINOR */
#include "adc.h"           /* status 里的 ADC 原始量诊断 */

#if ESC_DEBUG_UART_ENABLE

extern volatile char armed;
extern uint8_t running;
extern uint16_t battery_voltage;
extern volatile uint32_t zero_crosses;
extern volatile uint16_t esc_serial_frames_ok;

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
 * 每秒设备信息信标
 *
 * 存在的理由：这是唯一能把「固件没跑 / TX 没驱动 / 接线错 / 波特率错」
 * 四种情况一次分开的手段 —— 上电后不看任何东西也会自己开口。
 *
 * ⚠ 信标必须很短。115200 下一字节 87µs，加上 REN 回环抑制窗口
 *   （突发结束后再等一个字节时间），一行 37 字符 ≈ 3.3ms、占空比约 0.3%。
 *   要是把 status 全字段塞进来会变成约 7ms，并且这段窗口里 KISS 帧会丢。
 *   调试控制台和飞控现在同线，所以信标的**长度**也是有代价的。
 * ------------------------------------------------------------------ */
#define DEBUG_UART_BEACON_TICKS  20000UL      /* 20kHz × 1s */

static volatile uint16_t beacon_div;
static volatile uint8_t beacon_due;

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

static void debugUartWriteStatus(void)
{
    debugUartWriteText("node=");
    debugUartWriteUint((uint32_t)runtimeConfigNodeAddress());
    /* console= 0 = 广播（两颗都发言）；1/2 = 只有该节点发言。
     * 它存在 Flash 里，所以扛得住 armed-timeout 的周期软复位。 */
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
    debugUartWriteText("\r\n");
}

void debugUartInit(void)
{
    /* ⚠⚠ 只复位解析器与信标状态，**一个引脚都不碰**。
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
     *     硬件固定 0 级。 */
    rx_head = 0;
    rx_tail = 0;
    command_length = 0;
    beacon_div = 0;
    beacon_due = 0;
}

void debugUartPushRx(uint8_t byte)
{
    uint8_t next = (uint8_t)((rx_head + 1U) & DEBUG_UART_RX_MASK);

    if (next != rx_tail) {
        rx_buffer[rx_head] = byte;
        rx_head = next;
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
 *      发言者：每秒信标、上电自检报告、以及**所有**回话都只由它发出，另一片彻底
 *      安静。存 Flash（`runtime_config.c` 的 byte 5），所以**扛得住那块板子
 *      1.8 秒一次的 armed-timeout 软复位**。
 *
 *      `@*` 或 `@0` 解除独占 —— 这两条**不产生任何回执**（两颗都会执行，都回话
 *      就又撞一起了）；解除成功的证据是**两颗的信标同时回来**。
 *
 * ⚠ 独占只管**主动发言**（信标、自检报告），不管命令寻址：`@1` 之后仍然可以用
 *   `@2 status` 去问另一片。要区分这两件事，是因为「主动发言」撞车会毁掉整条
 *   输出的可读性，而「显式寻址」撞不撞车由主机自己控制。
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

/* 剥掉 `@n ` 三字节前缀里的前两字节（`@` 和数字），让后面所有命令解析
 * （含 debugUartHandleMotorTest() 那一大串逐字节比较）**一行都不用改**。 */
static void debugUartStripAddress(void)
{
    uint8_t i;

    for (i = 2U; i < command_length; i++) {
        command_line[i - 2U] = command_line[i];
    }
    command_length = (uint8_t)(command_length - 2U);
    command_line[command_length] = '\0';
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
            debugUartWriteText("commands: status,set node,save,load,defaults,test arm|run|stop\r\n");
            debugUartWriteText("addressing: @1 <cmd> runs on node 1 only;\r\n");
            debugUartWriteText("            @1 (alone) makes this node the only talker;\r\n");
            debugUartWriteText("            @* or @0 releases it (no reply; two beacons resume)\r\n");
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

void debugUartTick(void)
{
    if (beacon_div < (uint16_t)DEBUG_UART_BEACON_TICKS) {
        beacon_div++;
    } else {
        beacon_div = 0;
        beacon_due = 1;
    }
}

void debugUartService(void)
{
    uint8_t previous_ea = EA;

    if (!beacon_due) {
        return;
    }
    EA = 0;
    beacon_due = 0;
    EA = previous_ea;

    /* 电机在转的时候不发信标。3.3ms 的发送会拖慢主循环的
     * setInput()/PID，而那正是最不该被诊断功能打扰的时候；
     * 更重要的是这段 REN 抑制窗口里会丢 KISS 帧。
     * 空闲时 armed 一直是 0，信标就每秒稳定出现。 */
    if (armed || running) {
        return;
    }

    /* ⚠ 独占发言：CN3 上两颗 MCU 的 RX 并联，两颗都发信标时两路信号经 BAT54
     *   二极管或叠加成乱码，主机一行也读不出来。`@1` / `@2` 独占之后只有那颗发。
     *   广播（0 = 默认）时两颗都发 —— 单片台架下就是原来的行为。 */
    if ((runtimeConfigConsoleNode() != RUNTIME_CONFIG_CONSOLE_BROADCAST) &&
        (runtimeConfigConsoleNode() != runtimeConfigNodeAddress())) {
        return;
    }

    debugUartWriteText("AM32-AI8051U ");
    debugUartWriteInfo();
    debugUartWriteText("\r\n");
}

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
