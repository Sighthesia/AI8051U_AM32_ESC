/*
 * esc_serial.c —— 控制总线（KISS ESC 协议，**FC → ESC 方向**）节流解析器
 *
 * 契约来源：.specs/2026-09-30-am32-ai8051u-design.md §5b
 * 归属：代理 B（AM32 源移植层）。这是本工程**新写**的代码，不是移植。
 *
 * ==================================================================== *
 * 帧格式（设计书 §5b 逐字节表）
 * ==================================================================== *
 *
 *   偏移  字段
 *   ----  ---------------------------------------------------------
 *    0    0x0F            帧头，只认这一个值
 *    1-4  eRPM × 4        飞控上 4 个电机的 eRPM
 *    5    throttle        0..255  ← 这就是油门来源
 *    6    counter         帧计数
 *    7    throttle^counter KISS 校验
 *    8    CRC8            X.Over 8 位，覆盖前 8 字节
 *
 *   → 校验通过时一帧是 **9 字节**（帧头 1 + 后续 8）。设计书正文写
 *     「10 字节」，但逐字节表只列到偏移 8。这里按表实现（9 字节）并用
 *     「重同步流解析器」兼容 10 字节的线上格式：任何不匹配的字节都会让
 *     状态机退回找帧头，多出来的第 10 字节（如果飞控真的发）只是被当作
 *     下一帧之前的垃圾丢掉，下一帧的 0x0F 照样能重新同步。
 *     Betaflight / INAV / ArduPilot 的解析器也是这么做的。
 *
 *   ⚠ CRC8 覆盖的是**含帧头的前 8 字节**（偏移 0..7），所以帧头也要
 *     存进接收缓冲（见下面 RX_OFF_* 的定义）。
 *
 * ⚠⚠ **不要**拿 docs/ref/AM32/Src/kiss_telemetry.c 当收帧格式：
 *   那是发送方向，10 字节但字段完全不同（温度/电压/电流/消耗/eRPM/CRC，
 *   没有帧头、没有 throttle、没有 counter）。本文件只借它的 get_crc8()。
 *
 * ==================================================================== *
 * 油门标度
 * ==================================================================== *
 *
 *   throttle 0..255  →  newinput = 1000 + throttle * 1000 / 255
 *
 * newinput 落在 1000..2000（µs 标度），这正是上游 setInput() 的
 * `eepromBuffer.bi_direction` + `dshot == 0` 分支期望的输入域
 * （docs/ref/AM32/Src/main.c:1030-1062）：死区中心在
 * 1000 ± 2×servo_dead_band，中心 → adjusted_input = 0（停机），
 * 2000 → adjusted_input = 2047（满油）。
 * 所以 throttle = 0 时电机是停的，throttle = 255 时是满油。
 *
 *   ⚠ 上游 eepromBuffer.eeppack.servo.{low,high}_threshold 是 uint8_t
 *     （0..255 存储标度），而运行期的 servo_low/high_threshold 是 uint16_t
 *     （µs 标度）。本解析器**直接输出 µs 标度**，不去碰那两个 uint8_t，
 *     换算由 loadEEpromSettings() 负责。
 *
 * ==================================================================== *
 * 两颗 MCU 同挂一条总线
 * ==================================================================== *
 *
 * 网表：RX 直接并联（各串 100Ω），TX 经 BAT54 二极管或。
 * eRPM 是 4 字节 = 飞控上的 4 个电机号，本板每颗 MCU 只驱动 1 台电机，
 * 取自己那一个字节（由 ESC_NODE_ADDRESS 决定），两片因此不会互相抢油门。
 * 取不到对应字节（比如飞控只发了 2 个电机）时按停机处理。
 *
 * ⚠ 遥测默认关闭（ESC_SERIAL_TELEMETRY_ENABLE，见文件尾）。TX 是二极管或的，
 *   两颗 MCU 同时驱动同一根线不会损坏硬件，但两路信号会在线上叠加，
 *   帧会变得无法解析。需要回话时由编译开关打开，并接受这个事实。
 *
 * ==================================================================== *
 * 这条线现在同时跑两种协议（2026-10-03）
 * ==================================================================== *
 *
 *   控制总线 UART1（P1.6 RX / P1.7 TX，115200 8N1）上现在同时有：
 *     1. KISS ESC 帧（飞控 → 电调），二进制，帧头恒为 0x0F
 *     2. 调试控制台的 ASCII 命令（主机 → 电调），见
 *        app/Mcu/8051u/Src/debug_uart.c
 *
 *   两者靠「字符集不相交」分流，而不是靠时间片或方向：
 *
 *     · KISS 帧头恒为 **0x0F**，它**不是**可打印 ASCII。
 *     · 主机发的命令行由字母、数字、空格、CR/LF 组成，**永远不会出现
 *       0x0F**（那是 ASCII 的 SI 控制字符，主机不会主动发）。
 *
 *   所以本文件在「等帧头」状态下遇到 0x20..0x7E / CR / LF 就把它转交给
 *   debugUartPushRx()，遇到其他字节才算线路垃圾。详见 RX_STATE_SYNC 分支。
 *
 * ⚠ 方向是单向各自的：飞控只发不收（ESC→FC 遥测默认关闭），主机发命令、
 *   收 ASCII 应答。两者的 TX 经 BAT54 二极管或到同一条线，两颗 MCU 的
 *   应答会**叠加**（各自看得见自己那一份的字符流但线上物理波形是错的）。
 *   台架上接主机时这是一条已知限制，见 debug_uart.c 的说明。
 */
#include "uart.h"
#include "functions.h"
#include "kiss_telemetry.h"
#include "peripherals.h"   /* driverFaultPresent() */
#include "targets.h"
#include "version.h"       /* VERSION_MAJOR / VERSION_MINOR */
#include "runtime_config.h"
#if ESC_DEBUG_UART_ENABLE
#include "debug_uart.h"    /* debugUartPushRx() —— ASCII 命令分流 */
#endif
#include "nstdint.h"
#include "nstdbool.h"

/* ------------------------------------------------------------------ *
 * 与 app/Src/main.c 的接口。声明放在本文件里而不是新建一个头，
 * 与硬件层 stc8051u_it.c 的做法一致（避免头文件互相包含）。
 * ------------------------------------------------------------------ */
extern volatile uint16_t newinput;   /* app/Src/main.c */
extern volatile char input_ready;    /* app/Src/main.c —— 通知主循环跑 setInput() */
extern volatile uint16_t signaltimeout;  /* app/Src/main.c —— TMR4 循环累加 */
/* ⚠ 必须与 app/Src/main.c / app/Mcu/8051u/Inc/commutate.h /
 *   app/Mcu/8051u/Src/debug_uart.c 的视图一致（**含 volatile**）：
 *   zero_crosses 由 CMP 零交叉 ISR（main.c 的 interruptRoutine）和主循环写，
 *   本文件的 escSerialBootReport() 读它去填上电自检行。
 *   契约见 tools/verify-isr-shared-state.py。 */
extern volatile uint32_t zero_crosses;

/* 遥测回话。默认关：两颗 MCU 的 TX 是二极管或的，同时回话线上会叠加。
 * ⚠ 取值来自 app/Inc/esc_image_profile.h（profile 开关），这里的 `#ifndef`
 *   只是兼容兜底 —— targets.h 在本文件之前已经被 include（见本文件顶部），
 *   所以 profile 的值一定先生效。 */
#ifndef ESC_SERIAL_TELEMETRY_ENABLE
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#endif

/* 单次 escSerialPoll() 最多处理多少字节。
 * 环形缓冲只有 32 字节（ESC_UART_RX_BUFFER_SIZE），所以这是上界之外
 * 又加的一层保险：万一将来把缓冲调大，这里保证主循环不会被一帧
 * 几百字节的解析饿死。115200 波特率下 16 字节 = 1.4ms。 */
#ifndef ESC_SERIAL_MAX_BYTES_PER_POLL
#define ESC_SERIAL_MAX_BYTES_PER_POLL 16U
#endif

/* 帧头 */
#define KISS_ESC_HEADER   0x0FU

/* 状态机 */
#define RX_STATE_SYNC     0   /* 等 0x0F */
#define RX_STATE_PAYLOAD  1   /* 收满 9 字节 */

/* ⚠ rx_buf 里**包含帧头**：设计书 §5b 的 CRC8「覆盖前 8 字节」指的是
 *   偏移 0..7，也就是帧头(1) + eRPM(4) + throttle(1) + counter(1) +
 *   csum(1) 共 8 字节。早期版本把帧头丢在缓冲之外、只对后面 7 字节算
 *   CRC，与设计书不符。 */
#define RX_FRAME_LEN      9U   /* 帧头 1 + payload 8 */

static uint8_t rx_state = RX_STATE_SYNC;
static uint8_t rx_buf[RX_FRAME_LEN];
static uint8_t rx_index = 0;

/* 帧内字段偏移（相对 rx_buf，即与设计书表里的偏移一致） */
#define RX_OFF_HEADER     0
#define RX_OFF_ERPM0      1   /* eRPM 字节 0（电机 1） */
#define RX_OFF_THROTTLE   5
#define RX_OFF_COUNTER    6
#define RX_OFF_CSUM       7
#define RX_OFF_CRC        8
/* CRC 覆盖偏移 0..7（含帧头） */
#define RX_CRC_LEN        8

/* 诊断计数器。刻意做成**文件级 volatile 变量**而不是取值函数：
 * 取值函数没人调用的话，链接器会整段丢掉（L16 uncalled segment），
 * 计数器也跟着消失，调试器里就看不到了。volatile 全局则一定留在映像里，
 * 上板时直接在调试器的 Watch 窗口看这几个地址即可。
 * ⚠ 头号排障问题就是「飞控到底有没有在发帧」—— frames_ok 不涨就是没收到，
 *   resyncs 暴涨 + frames_ok 为 0 就是波特率/接线/极性不对。 */
volatile uint16_t esc_serial_frames_ok = 0;
volatile uint16_t esc_serial_frames_crc_err = 0;
volatile uint16_t esc_serial_frames_csum_err = 0;
volatile uint16_t esc_serial_resyncs = 0;

/* 收到过至少一帧合法数据（throttle 有没有被飞控真正送进来过） */
volatile bool esc_serial_has_signal = 0;

/* 最近一帧里「本机」那个 eRPM 字节（ESC_NODE_ADDRESS 选出来的那个）。
 * 调试用：电机转起来时它应该随转速变化；一直是 0 说明飞控没在填 eRPM，
 * 或者 ESC_NODE_ADDRESS 选错了电机号。 */
volatile uint8_t esc_serial_own_erpm = 0;

/* ------------------------------------------------------------------ *
 * 取自己那台电机的 eRPM 字节
 *
 * ESC_NODE_ADDRESS = 1 → 第 1 个电机（eRPM 字节偏移 1）
 * ESC_NODE_ADDRESS = 2 → 第 2 个电机（eRPM 字节偏移 2）
 *
 * 返回值 = 该电机的 eRPM×4（未除 4 的原始值）。当前只用于存在性判据：
 * 飞控如果只发了 2 个电机，第 3/4 个字节是 0 → 按设计书「取不到对应字节
 * 时按停机处理」。
 * ------------------------------------------------------------------ */
static uint8_t escSerialOwnErpmByte(void)
{
    if (runtimeConfigNodeAddress() == 1U) {
        return rx_buf[RX_OFF_ERPM0 + 0];
    }
    if (runtimeConfigNodeAddress() == 2U) {
        return rx_buf[RX_OFF_ERPM0 + 1];
    }
    return 0;
}

/* ------------------------------------------------------------------ *
 * 解析一帧（已收满帧头 + 8 字节 payload）
 * ------------------------------------------------------------------ */
static void escSerialHandleFrame(void)
{
    uint8_t throttle;
    uint8_t counter;
    uint8_t erpm;

    throttle = rx_buf[RX_OFF_THROTTLE];
    counter  = rx_buf[RX_OFF_COUNTER];

    /* KISS 校验：偏移 7 = 偏移 5 ^ 偏移 6 */
    if (rx_buf[RX_OFF_CSUM] != (uint8_t)(throttle ^ counter)) {
        esc_serial_frames_csum_err++;
        return;                    /* 校验失败：不改 newinput，不清 signaltimeout */
    }

    /* CRC8 覆盖偏移 0..7（含帧头） */
    if (rx_buf[RX_OFF_CRC] != get_crc8(rx_buf, RX_CRC_LEN)) {
        esc_serial_frames_crc_err++;
        return;                    /* 同上：丢帧，不动 newinput */
    }

    /* 帧是合法的。
     * ⚠⚠ 设计书 §5b 写的是「取不到对应字节（比如飞控只发了 2 个电机）
     *   时按停机处理」。**照字面实现会把电机锁死**：静止电机的 eRPM 本来
     *   就是 0，于是「本机那一字节 == 0」永远成立 → throttle 被强制成 0
     *   → 电机永远转不起来 → eRPM 永远是 0，死锁。
     *   eRPM=0 在协议里与「没发」不可区分，所以这里放宽成：
     *   **四个字节全为 0** 才认为「飞控根本没填这个字段」→ 按停机处理；
     *   只要有任何一个电机报了 eRPM，就照常采纳 throttle。
     *   帧本身合法，所以 signaltimeout 照清（否则信号丢失看门狗
     *   会在 0.5s/2s 后复位 MCU）。 */
    erpm = (uint8_t)(rx_buf[RX_OFF_ERPM0 + 0] | rx_buf[RX_OFF_ERPM0 + 1] |
                     rx_buf[RX_OFF_ERPM0 + 2] | rx_buf[RX_OFF_ERPM0 + 3]);
    esc_serial_own_erpm = escSerialOwnErpmByte();
    if (erpm == 0) {
        throttle = 0;
    }

    /* throttle 0..255 → newinput 1000..2000（µs 标度）。
     * ⚠ 全程 32 位：throttle * 1000 最大 255000，在 C251 的 16 位 int
     *   里会回绕成负数，newinput 会变成乱七八糟的值。 */
    newinput = (uint16_t)(1000UL + ((uint32_t)throttle * 1000UL) / 255UL);

    /* 每收到一帧**合法**数据必须清 signaltimeout，否则上游的信号丢失
     * 看门狗（app/Src/main.c 的 0.5s / 2s 复位）会在解锁之后
     * 每 2 秒把 MCU 复位一次。 */
    signaltimeout = 0;
    esc_serial_has_signal = 1;
    esc_serial_frames_ok++;

    /* 通知主循环：processDshot() → setInput()。 */
    input_ready = 1;
}

/* ------------------------------------------------------------------ *
 * 这个字节是不是「调试控制台的 ASCII」，也就是该不该转交给 debug_uart.c
 *
 * 判定范围：0x20..0x7E（可打印 ASCII）+ 0x0D (CR) / 0x0A (LF)。
 * ⚠ 刻意**不**收 0x08 (BS) 和 0x7F (DEL)：它们虽然是 ASCII 控制字符，
 *   但既不是主机正常敲的东西，也更容易和二进制垃圾混淆。宁可漏掉一次
 *   主机按退格，也不放宽分流判据。
 * ⚠ 绝对不能收 0x0F —— 那是 KISS 帧头，收了就把整条协议废掉了。
 * ------------------------------------------------------------------ */
static uint8_t escSerialIsConsoleByte(uint8_t b)
{
    if (b >= 0x20U && b <= 0x7EU) {
        return 1;
    }
    if (b == 0x0DU || b == 0x0AU) {
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ *
 * escSerialPoll —— 主循环里调，收完一帧就赋值 newinput
 *
 * ⚠ 必须放主循环，**不能**放 UART 接收中断：
 *   115200 波特率下一帧 9 字节 = 0.78ms，换相主循环是 50µs 一个周期，
 *   中断里多干 0.78ms 会直接压掉 15 个换相节拍（设计书 §5b）。
 *   UART 中断（escSerialRxIsr）只做「收字节 + 塞环形缓冲」，
 *   那是硬件层的事。
 * ------------------------------------------------------------------ */
void escSerialPoll(void)
{
    uint8_t b;
    uint8_t budget = ESC_SERIAL_MAX_BYTES_PER_POLL;

    while (budget > 0U) {
        if (escSerialRead(&b) == 0) {
            break;
        }
        budget--;

        if (rx_state == RX_STATE_SYNC) {
            if (b == KISS_ESC_HEADER) {
                /* 帧头也存进缓冲：CRC8 要覆盖偏移 0..7 */
                rx_buf[RX_OFF_HEADER] = b;
                rx_state = RX_STATE_PAYLOAD;
                rx_index = 1;
            } else if (escSerialIsConsoleByte(b)) {
                /* ---- 可打印 ASCII：这是主机在发调试命令，转交控制台 ----
                 *
                 * 为什么可打印 ASCII 一定不是 KISS 帧的一部分：
                 *   能走到这个分支说明状态机**没有**在收帧，也就是这个字节
                 *   处于「两帧之间的空档」。KISS 帧头恒为 0x0F，而 0x0F 是
                 *   ASCII 的 SI 控制字符、**不在** 0x20..0x7E 里；反过来说，
                 *   主机敲的命令行里也不会出现 0x0F。所以两种协议在同一条线
                 *   上互不干扰，分流是无损的。
                 *
                 * ⚠ 真混进一帧 ASCII 也不致命：那种情况下 KISS 状态机处在
                 *   RX_STATE_PAYLOAD，ASCII 会被当成帧内容，校验（csum 与
                 *   CRC8）必然失败、整帧丢掉，然后状态机退回 SYNC，下一个
                 *   0x0F 重新同步。所以最坏后果是**丢一帧油门**，不是解析
                 *   出乱七八糟的油门值。1kHz 的飞控流下一帧 1ms 后就到。 */
#if ESC_DEBUG_UART_ENABLE
                debugUartPushRx(b);
#else
                /* 控制台没编进来就没有 ASCII 消费者。仍然**不**计 resyncs：
                 * resyncs 的语义是「飞控那边来的东西对不上」，把主机敲的
                 * 命令算进去会让这个诊断量彻底没法用。 */
#endif
            } else {
                /* 线路上的垃圾/回环/二进制残留。不必逐字节重扫 —— 下一个
                 * 0x0F 自己会重新同步（这是重同步流解析器的定义）。 */
                esc_serial_resyncs++;
            }
        } else {
            rx_buf[rx_index] = b;
            rx_index++;
            if (rx_index >= RX_FRAME_LEN) {
                rx_state = RX_STATE_SYNC;
                rx_index = 0;
                escSerialHandleFrame();
            }
        }
    }
}

/* ------------------------------------------------------------------ *
 * 遥测回话（默认关闭）
 * ------------------------------------------------------------------ */
#if ESC_SERIAL_TELEMETRY_ENABLE
/* 帧体由 app/Src/kiss_telemetry.c 的 makeTelemPackage() 填进 aTxBuffer[0..9]。
 * ⚠ escSerialWrite() 内部会**等到 TX 环排空**才返回（10 字节 @115200
 *   ≈ 0.87ms + 一个 REN 抑制窗口 100µs），绝不能在 20kHz 中断里调。
 *   这里只在主循环里由 main() 调。 */
void escSerialSendTelemetry(void)
{
    escSerialWrite(aTxBuffer, 10);
}
#endif

/* ------------------------------------------------------------------ *
 * 上电自检报告 —— **2026-10-04：改成填 RAM 缓冲，不再发总线**
 *
 * 为什么需要：本工程没有 bootloader，STC-ISP 直烧 0xFF0000，板上也没有
 * bootloader 状态脚。烧完一片空白板子，「什么都没发生」至少有五种可能：
 *   1. 根本没烧进去
 *   2. 烧进去了但 BSL 因 P3.0/P3.1 被拉低而卡在 USB 下载模式
 *   3. 晶振没起振（configSystemClock 会停在那刷故障灯，进不到这里）
 *   4. nFAULT 上电即低，功率级锁死
 *   5. 进了主循环但控制总线上收不到飞控帧
 * 主机发 `@1 report` 拿到这一段，一次把 2/4/5 分开；1 和 3 靠
 * 「`@1 ping` 有没有应答」和「LED 是不是两短一长」判断。
 *
 * ⚠⚠ **为什么必须改成 RAM**：CN3 上两颗 MCU 的 RX 并联、TX 经 BAT54 二极管或
 *   到同一根线。这份报告以前是**每次复位无条件发**的，两颗一起发就叠加成
 *   乱码，主机连「固件在不在」都判断不了 —— 也就是说它想证明的事情，恰恰
 *   被它自己的发送方式毁掉了。现在它只在 `@1 report` 应答里出现，
 *   而那条命令本身已经带 `@n` 点名，拿到的是**这一片**的答案。
 *
 * ⚠ 缓冲**不是**普通全局变量：C251 的 START251.A51 在每次启动时把
 *   EDATA/XDATA/HDATA 全清一遍。这里其实**不需要**跨复位存活（每次上电都会
 *   重新填一遍），所以放在链接器分配的 xdata 里没问题；但要知道这条规矩，
 *   否则哪天有人把 escResetDiagGet() 也改成普通变量就会静默失效
 *   （那里**确实**需要跨复位，所以它用了绝对地址 0x7000）。
 *
 * ⚠ 整块跟着 ESC_DEBUG_UART_ENABLE 门控（见 app/Inc/esc_image_profile.h）：
 *   这份报告唯一的消费者是控制台的 `@1 report`。production 档没有控制台，
 *   于是它既没人读、又要占 128 字节 xdata 加一段十进制格式化代码 ——
 *   装机固件不该为一段永远不会被问到的文本付这个钱。
 *   门控必须与 main.c 里那句 escSerialBootReport() 的门控一致，否则会出现
 *   「有声明有调用没定义」的链接错误（那反而是好事，会立刻发现）。
 * ------------------------------------------------------------------ */
#if ESC_DEBUG_UART_ENABLE

/* 报告缓冲 128 字节。当前内容约 70 字符（`AM32-AI8051U node=1 clk=XTAL40MHz
 * pw=0 nf=0 fw=2.21 ep=00` + 第二行注释），留一倍余量。
 * ⚠ 放在 xdata 而不是 edata：IRAM 只有 2KB 且已用掉约 0x4BC（见 .map），
 *   这里没必要跟寄存器组和栈抢。 */
#define ESC_BOOT_REPORT_MAX  128U

static char xdata boot_report[ESC_BOOT_REPORT_MAX];
static uint8_t boot_report_len;

/* 只往缓冲里追加，**不碰 TX 环**。
 * ⚠ 满时静默丢弃尾部剩余字符（不再追加），但保持 NUL 结尾 ——
 *   宁可少几个字符，也不能让缓冲溢出踩到相邻的变量。 */
static void bootPut(const char *s)
{
    while (*s != '\0') {
        if (boot_report_len < (ESC_BOOT_REPORT_MAX - 1U)) {
            boot_report[boot_report_len] = *s;
            boot_report_len++;
        }
        s++;
    }
    boot_report[boot_report_len] = '\0';
}

const char *escBootReportText(uint8_t *len)
{
    /* 空缓冲（理论上不会发生：main() 一定会调一次）也返回合法指针，
     * 调用方不必判空。 */
    if (boot_report_len == 0U) {
        if (len != (uint8_t *)0) {
            *len = 0U;
        }
        return "";
    }
    if (len != (uint8_t *)0) {
        *len = boot_report_len;
    }
    return (const char *)boot_report;
}

void escSerialBootReport(void)
{
    /* 手动格式化而不是 printf：C251 的 printf 会拉进 2KB 以上的浮点
     * 格式化代码（TFPU 库 + 2.4KB code），这里只需要几十个字节。 */
    static const char hexd[] = "0123456789ABCDEF";
    /* ⚠ v[1] 必须显式置 0：bootPut() 按 '\0' 收尾，而 C251 不保证未初始化
     *   的局部数组是 0。原来写的是 `uint8_t v[2];` 只赋 v[0]，v[1] 是栈上
     *   的残留 —— 一旦非 0 就会把随机字节当字符串填进缓冲。 */
    uint8_t  v[2] = { 0, 0 };
    /* nf 是运行期量（读 nFAULT 引脚），必须用变量。
     * pw 是编译期策略宏，不能先赋给变量 —— 赋了会报
     * warning C183: dead assignment eliminated（初值是常量，编译器认定
     * 这次赋值是死的），用 #if 直接写字符串。 */
    uint8_t  nf = (uint8_t)(driverFaultPresent() ? 1 : 0);

    /* ⚠ 2026-10-04 **删掉了两件事**：
     *   1. 独占发言过滤（runtimeConfigConsoleNode() 判断）—— 现在这份报告
     *      只在 `@1 report` 应答里出现，而那条命令已经带 @n 点名，再按
     *      Flash 里的独占状态过滤一遍只会让「@2 report」在 @1 独占时拿不到
     *      答案，属于两个机制打架。@n 点名已经解决了叠加问题。
     *   2. escSerialFlushRx() 与 escSerialWaitTxIdle() —— 前者是「发之前
     *      清掉 ISP 垃圾」，后者是「发完等排空」。现在**根本不发**，这两个
     *      调用都失去了意义，而且 FlushRx 会把主机刚发来的一行命令吃掉。
     *
     * ⚠ 顺带一提：现在**任何**主动发言都没了，所以 `ESC_SERIAL_TELEMETRY_ENABLE`
     *   打开时它是唯一的例外 —— 那正是 debug_uart.c 里那个「独占 latch」
     *   仍然要保留的原因（见那里的注释）。 */

    boot_report_len = 0U;
    boot_report[0] = '\0';

    bootPut("\r\nAM32-AI8051U node=");
    v[0] = (uint8_t)('0' + runtimeConfigNodeAddress()); bootPut((const char *)v);

    bootPut(" clk=");
#if ESC_CLOCK_SOURCE == ESC_CLOCK_IRC
    bootPut("IRC");
#else
    bootPut("XTAL");
#endif

    /* CPU_FREQUENCY_MHZ 的十进制。只可能是 40 或 48（targets.h 的
     * ESC_CLOCK_SOURCE 决定），直接查表，不要写除法。 */
    bootPut((const char *)(CPU_FREQUENCY_MHZ == 48 ? "48" : "40"));

    bootPut("MHz pw=");
#if ESC_POWER_STAGE_ENABLE
    bootPut("1");
#else
    bootPut("0");
#endif
    bootPut(" nf=");
    bootPut((const char *)&"01"[nf]);
    bootPut(" fw=");
    v[0] = (uint8_t)VERSION_MAJOR; bootPut((const char *)v);
    bootPut(".");
    v[0] = (uint8_t)VERSION_MINOR; bootPut((const char *)v);
    bootPut(" ep=");
    v[0] = hexd[esc_serial_own_erpm >> 4]; bootPut((const char *)v);
    v[0] = hexd[esc_serial_own_erpm & 0x0F]; bootPut((const char *)v);
    bootPut("\r\n# no-signal = no KISS frame on CN3 yet\r\n");
}

#endif /* ESC_DEBUG_UART_ENABLE —— 上电自检报告整块结束 */
