/*
 * debug_uart.c - P3.0/P3.1 software UART, 19200 8N1
 *
 * P1.6/P1.7 remain UART1/KISS for the flight controller. P3.0/P3.1 are a
 * separate bench channel. INT4 detects the falling start edge and TMR3 fires
 * once per bit, so the idle motor-control path pays no software-UART cost.
 */
#include "debug_uart.h"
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

#define DEBUG_UART_RX_MASK       0x0FU
#define DEBUG_UART_RX_SIZE       16U
#define DEBUG_UART_TX_MASK       0x3FU
#define DEBUG_UART_TX_SIZE       64U
#define DEBUG_UART_BIT_US       ((uint16_t)((1000000UL + (DEBUG_UART_BAUD / 2UL)) / DEBUG_UART_BAUD))
#define DEBUG_UART_HALF_US      ((uint16_t)(DEBUG_UART_BIT_US / 2U))
#define DEBUG_UART_T3_1T         0x02U
#define DEBUG_UART_T3_RUN        0x08U
#define DEBUG_UART_T3_RELOAD(us) ((uint16_t)(0x10000UL - (uint32_t)(us)))

#define DEBUG_UART_RX_IDLE       0U
#define DEBUG_UART_RX_START      1U
#define DEBUG_UART_RX_DATA       2U
#define DEBUG_UART_TX_IDLE       0U
#define DEBUG_UART_TX_ACTIVE     1U

static volatile uint8_t rx_buffer[DEBUG_UART_RX_SIZE];
static volatile uint8_t rx_head;
static volatile uint8_t rx_tail;
static volatile uint8_t rx_state;
static volatile uint8_t rx_bit_count;
static volatile uint8_t rx_shift;

static volatile uint8_t tx_state;
static volatile uint8_t tx_shift;
static volatile uint8_t tx_bit_count;
static volatile uint8_t tx_head;
static volatile uint8_t tx_tail;

static char command_line[24];
static uint8_t command_length;

/* ------------------------------------------------------------------ *
 * 每秒设备信息信标
 *
 * 存在的理由：这是唯一能把「固件没跑 / P3.1 没驱动 / 接线错 / 波特率错」
 * 四种情况一次分开的手段 —— 上电后不看任何东西也会自己开口。
 *
 * ⚠ 信标必须很短。debugUartWriteByte() 是**自旋阻塞**的：发一个字节要
 *   自旋到 TMR3 把 10 位全移完，19200 下是 521µs。所以每多一个字符
 *   就是主循环多停 0.52ms，而且整个发送期间 EX4=0，**RX 是聋的**。
 *   下面这行 37 个字符 ≈ 19ms、1Hz，占空比约 2%，可接受；
 *   要是把 status 全字段塞进来就会变成 40ms+，并且把主机命令整段吃掉。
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

static void debugUartTimerReload(uint16_t micros)
{
    uint16_t reload = DEBUG_UART_T3_RELOAD(micros);

    T3H = (uint8_t)(reload >> 8);
    T3L = (uint8_t)(reload & 0xFFU);
}

static void debugUartTimerStart(uint16_t micros)
{
    debugUartTimerReload(micros);
    T3R = 1;
}

static void debugUartTimerStop(void)
{
    T3R = 0;
}

static void debugUartPushRx(uint8_t byte)
{
    uint8_t next = (uint8_t)((rx_head + 1U) & DEBUG_UART_RX_MASK);

    if (next != rx_tail) {
        rx_buffer[rx_head] = byte;
        rx_head = next;
    }
}

void debugUartInit(void)
{
    uint8_t previous_ea = EA;

    EA = 0;
    EAXFR = 1;

    /* P3.0 input with pull-up, P3.1 push-pull idle high. */
    P3_MODE_IN_HIZ(GPIO_ModePin_0);
    P3_PULL_UP_ENABLE(GPIO_ModePin_0);
    P3_ST_ENABLE(GPIO_ModePin_0);
    P3_DIGIT_IN_ENABLE(GPIO_ModePin_0);
    P3_MODE_OUT_PP(GPIO_ModePin_1);
    P3_PULL_UP_DISABLE(GPIO_ModePin_1);
    P3_SPEED_HIGH(GPIO_ModePin_1);
    P31 = 1;

    rx_head = 0;
    rx_tail = 0;
    rx_state = DEBUG_UART_RX_IDLE;
    rx_bit_count = 0;
    rx_shift = 0;
    tx_state = DEBUG_UART_TX_IDLE;
    tx_shift = 0;
    tx_bit_count = 0;
    command_length = 0;
    beacon_div = 0;
    beacon_due = 0;

    /* INT4 is the dedicated falling-edge input on P3.0. */
    INT4IF = 0;

    /* ⚠⚠ 这里**原来**写的是 `PX4 = 1; PX4H = 0;`，是错的。
     *
     * PX4/PX4H 是 IP2^4 / IP2H^4，也就是 **TMR4（20kHz 主循环）** 的优先级位
     * —— 厂商头 stc8051u_32bit.h:225/235 写得明明白白。而 INT4 的优先级位
     * 在整份头文件里**根本没有被定义**（IP3/IP3H 只有 PI2S/PRTC/PS4/PS3，
     * 见 :391-395 / :430-434；IP/IPH/IP2/IP2H 里也没有任何 INTn 位）。
     *
     * 所以那两行的实际效果是：
     *   1. 把 20kHz 主循环的优先级改成 1 级（覆盖 TMR4_Init() 设的值）；
     *   2. INT4 自己的优先级**仍留在复位值 0（最低）**。
     *
     * 后果：INT4 是级别 0，而 ADC 是 `PADC = 1`（adc.c:61，单 bit → 级别 2）
     * —— INT4 会**被 ADC 抢占**，而两者**共用寄存器组 3**
     * （stc8051u_it.c：ADC_IRQHandler USING(3)、DEBUG_UART_EXTI USING(3)）。
     * 不同优先级的两个中断共用一个寄存器组，会把被抢占者的寄存器踩烂。
     *
     * 修法：INT4 没有独立的优先级位，只能靠**寄存器组隔离**。ADC 已挪到
     * 独占的 bank 1（stc8051u_it.c 的 USING(1)），INT4 与 TMR3 留在 bank 3。
     * ⚠ INT4 自身的优先级无法设置，仍是复位值 0 —— 所以 INT4 与 TMR3 之间
     *   也**不能**出现 TMR3 抢占 INT4 的情况。TMR3 的 ISR 全程只做寄存器
     *   操作、不调任何会开中断的函数，INT4 的 ISR 也是立即返回，不存在
     *   TMR3 跑到一半被 INT4 打断的窗口（INT4 级别更低，抢占不了 TMR3）。 */
    EX4 = 1;

    /* TMR3 uses the reference project's 1T setup: T3x12=1 and T3R=bit3.
     * TM3PS=39 makes one timer tick equal 1us at 40MHz. */
    T4T3M &= (uint8_t)~(DEBUG_UART_T3_RUN | 0x04U);
    T4T3M |= DEBUG_UART_T3_1T;
    TM3PS = (uint8_t)(CPU_FREQUENCY_MHZ - 1U);
    T3IF = 0;
    ET3 = 1;
    /* 优先级：级别 2（PS3H=1, PS3=0）。
     *
     * 手册 §13.4.3：位对写作 (PxH, Px)，00→0 级、01→1 级、**10→2 级**、
     * 11→3 级。TMR3 的位周期只有 52µs，而 20kHz 循环最坏要占 27~55µs
     * （AGENTS.md 的估算），两者都是 50µs 量级 —— 同级时低优先级的那一个
     * 要等对方跑完，TMR3 会被推迟超过一个位周期，直接错位。
     *
     * 排成级别 2 的理由：能抢占 20kHz 主循环（那个循环抖几微秒无所谓），
     * 但仍低于换相链（CMP 与 TMR0 都是级别 3），不碰零交叉时刻。
     * TMR3 的 ISR 每 52µs 才进一次、每次只移一个位，代价极小。 */
    PS3H = 1;
    PS3  = 0;

    EA = previous_ea;
}

void debugUartPoll(void)
{
    uint8_t byte;
    uint8_t test_result;

    if (!debugUartRead(&byte)) {
        return;
    }

    if (byte == '\r' || byte == '\n') {
        if (command_length == 0U) {
            return;
        }
        command_line[command_length] = '\0';

        /* 握手：主机发来任何一行，先无条件回一条 HS。
         * 这一条同时证明两件事 —— RX 真的收到了（P3.0 / INT4 / TMR3），
         * 且 TX 真的发得出去（P3.1）。只有信标的话，RX 坏了完全看不出来。 */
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

    /* 电机在转的时候不发信标。19ms 的阻塞发送会拖慢主循环的
     * setInput()/PID，而那正是最不该被诊断功能打扰的时候。
     * 空闲时 armed 一直是 0，信标就每秒稳定出现。 */
    if (armed || running) {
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

/* ------------------------------------------------------------------ *
 * 发送环形缓冲
 *
 * 为什么要改掉原来「一个字节自旋 521µs」那套：
 *   1. debugUartWriteByte() 原来是**阻塞**的，每字节自旋到 TMR3 把 10 位
 *      全移完。19200 下是 521µs，一行 40 字符就是主循环停 21ms。
 *   2. 更糟的是它在整字节期间 `EX4 = 0` —— **RX 是聋的**。每秒一次信标
 *      就意味着每秒有 19ms 的接收盲区，主机在这窗口里发的命令被静默
 *      丢掉，且主机完全看不出发生了什么。
 *   3. 缓冲化之后主循环不再被拖住，RX 只在「当前那一帧」期间让路。
 *
 * 代价：tx_buffer 64 字节进 IRAM（IRAM 总共只有 2KB，见 AGENTS.md）。
 * ⚠ tx_head / tx_tail 已在上方与 rx_* 一起声明，**不要在这里重复声明** ——
 *   之前重复过一份，C251 容忍但属于隐患。
 * ------------------------------------------------------------------ */
static volatile uint8_t tx_buffer[DEBUG_UART_TX_SIZE];

uint8_t debugUartTxIdle(void)
{
    /* 缓冲空且当前没有正在移位的字节 = 全部输出完毕。 */
    return (uint8_t)((tx_tail == tx_head) &&
                     (tx_state == DEBUG_UART_TX_IDLE));
}

/* 启动发送下一字节。必须在 EA=0 的临界区里调用（它读 rx_state，
 * 而 rx_state 会被 INT4 中断改）。 */
static void debugUartTxKick(void)
{
    if (tx_state != DEBUG_UART_TX_IDLE || rx_state != DEBUG_UART_RX_IDLE) {
        return;
    }
    if (tx_tail == tx_head) {
        return;
    }
    tx_shift = tx_buffer[tx_tail];
    tx_tail = (uint8_t)((tx_tail + 1U) & DEBUG_UART_TX_MASK);
    tx_bit_count = 0;
    tx_state = DEBUG_UART_TX_ACTIVE;
    EX4 = 0;                  /* 本帧期间不让 RX 进来：TMR3 收发共用 */
    P31 = 0;                  /* 起始位 */
    debugUartTimerStart(DEBUG_UART_BIT_US);
}

void debugUartWriteByte(uint8_t byte)
{
    uint8_t previous_ea = EA;
    uint8_t next = (uint8_t)((tx_head + 1U) & DEBUG_UART_TX_MASK);

    EA = 0;
    if (next != tx_tail) {
        tx_buffer[tx_head] = byte;
        tx_head = next;
        debugUartTxKick();
        EA = previous_ea;
        return;
    }
    EA = previous_ea;

    /* 缓冲满。信标只有 37 字符、握手 43 字符，64 字节的缓冲正常走不到
     * 这里；真走到了也只能等 ISR 腾位置，不能丢字节。 */
    while ((uint8_t)((tx_head + 1U) & DEBUG_UART_TX_MASK) == tx_tail) {
        RELOAD_WATCHDOG_COUNTER();
    }
    EA = 0;
    tx_buffer[tx_head] = byte;
    tx_head = next;
    debugUartTxKick();
    EA = previous_ea;
}

void debugUartWriteText(const char *text)
{
    while (*text != '\0') {
        debugUartWriteByte((uint8_t)*text);
        text++;
    }
}

void DEBUG_UART_EXTI_IRQHandler(void)
{
    INT4IF = 0;
    if (rx_state != DEBUG_UART_RX_IDLE || P30) {
        return;
    }

    rx_state = DEBUG_UART_RX_START;
    rx_bit_count = 0;
    rx_shift = 0;
    debugUartTimerStart(DEBUG_UART_HALF_US);
}

void DEBUG_UART_TIMER_IRQHandler(void)
{
    T3IF = 0;

    if (tx_state == DEBUG_UART_TX_ACTIVE) {
        if (tx_bit_count < 8U) {
            P31 = (uint8_t)(tx_shift & 1U);
            tx_shift >>= 1;
            tx_bit_count++;
            debugUartTimerReload(DEBUG_UART_BIT_US);
            return;
        }
        if (tx_bit_count == 8U) {
            P31 = 1;          /* stop bit */
            tx_bit_count++;
            debugUartTimerReload(DEBUG_UART_BIT_US);
            return;
        }
        /* 一帧发完。缓冲里还有就紧接着发下一帧，期间保持 EX4 = 0；
         * 只有缓冲空了才交还 RX 并停掉 TMR3。 */
        RELOAD_WATCHDOG_COUNTER();
        if (tx_tail != tx_head) {
            tx_shift = tx_buffer[tx_tail];
            tx_tail = (uint8_t)((tx_tail + 1U) & DEBUG_UART_TX_MASK);
            tx_bit_count = 0;
            P31 = 0;
            debugUartTimerReload(DEBUG_UART_BIT_US);
            return;
        }
        tx_state = DEBUG_UART_TX_IDLE;
        EX4 = 1;
        INT4IF = 0;
        debugUartTimerStop();
        return;
    }

    if (rx_state == DEBUG_UART_RX_IDLE) {
        debugUartTimerStop();
        return;
    }

    if (rx_state == DEBUG_UART_RX_START) {
        if (P30) {
            rx_state = DEBUG_UART_RX_IDLE;
            debugUartTimerStop();
        } else {
            /* Middle of start bit is valid; next event is bit 0 center. */
            rx_state = DEBUG_UART_RX_DATA;
            rx_bit_count = 0;
            rx_shift = 0;
            debugUartTimerReload(DEBUG_UART_BIT_US);
        }
        return;
    }

    if (rx_bit_count < 8U) {
        if (P30) {
            rx_shift |= (uint8_t)(1U << rx_bit_count);
        }
        rx_bit_count++;
        debugUartTimerReload(DEBUG_UART_BIT_US);
        return;
    }

    /* Stop bit must be high. */
    if (P30) {
        debugUartPushRx(rx_shift);
    }
    rx_state = DEBUG_UART_RX_IDLE;
    debugUartTimerStop();

    /* 接收刚空闲：如果发送缓冲里还压着字节，现在就接着发。
     * 不这么做的话，一次 RX 会把缓冲里的 TX 一直卡住到下一次
     * debugUartWriteByte() 才发得出去。 */
    if (tx_tail != tx_head) {
        debugUartTxKick();
    }
}

#endif /* ESC_DEBUG_UART_ENABLE */
