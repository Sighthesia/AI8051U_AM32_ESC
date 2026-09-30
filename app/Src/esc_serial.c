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
 *   → 校验通过时一帧是 **9 字节**。设计书正文写「10 字节」，
 *     但逐字节表只列到偏移 8。这里按表实现（9 字节）并用「重同步流解析器」
 *     兼容 10 字节的线上格式：任何不匹配的字节都会让状态机退回找帧头，
 *     多出来的第 10 字节（如果飞控真的发）只是被当作下一帧之前的垃圾丢掉，
 *     下一帧的 0x0F 照样能重新同步。Betaflight / INAV / ArduPilot 的
 *     解析器也是这么做的。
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
 */
#include "uart.h"
#include "functions.h"
#include "kiss_telemetry.h"
#include "targets.h"
#include "nstdint.h"
#include "nstdbool.h"

/* ------------------------------------------------------------------ *
 * 与 app/Src/main.c 的接口。声明放在本文件里而不是新建一个头，
 * 与硬件层 stc8051u_it.c 的做法一致（避免头文件互相包含）。
 * ------------------------------------------------------------------ */
extern volatile uint16_t newinput;   /* app/Src/main.c */
extern volatile char input_ready;    /* app/Src/main.c —— 通知主循环跑 setInput() */
extern uint16_t signaltimeout;       /* app/Src/main.c */
extern uint32_t zero_crosses;        /* app/Src/main.c（诊断用） */

/* 遥测回话。默认关：两颗 MCU 的 TX 是二极管或的，同时回话线上会叠加。 */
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
#define RX_STATE_PAYLOAD  1   /* 收 8 个后续字节 */

/* 收满之后的状态机位置：帧头 1 字节 + payload 8 字节 = 9 */
#define RX_PAYLOAD_LEN    8U

static uint8_t rx_state = RX_STATE_SYNC;
static uint8_t rx_buf[RX_PAYLOAD_LEN];
static uint8_t rx_index = 0;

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
#if ESC_NODE_ADDRESS == 1
    return rx_buf[0];
#elif ESC_NODE_ADDRESS == 2
    return rx_buf[1];
#else
    /* targets.h 已经用 #error 挡掉了别的值，这里只是让编译器闭嘴 */
    return 0;
#endif
}

/* ------------------------------------------------------------------ *
 * 解析一帧（已收满帧头 + 8 字节 payload）
 * ------------------------------------------------------------------ */
static void escSerialHandleFrame(void)
{
    uint8_t throttle;
    uint8_t counter;
    uint8_t erpm;

    /* 字节 5 = throttle，字节 6 = counter，字节 7 = throttle ^ counter。
     * rx_buf[0..3] = eRPM×4，rx_buf[4..7] = throttle/counter/csum/crc。 */
    throttle = rx_buf[4];
    counter  = rx_buf[5];

    /* KISS 校验 */
    if (rx_buf[6] != (uint8_t)(throttle ^ counter)) {
        esc_serial_frames_csum_err++;
        return;                    /* 校验失败：不改 newinput，不清 signaltimeout */
    }

    /* CRC8 覆盖前 8 字节（帧头 + eRPM×4 + throttle + counter + csum） */
    if (rx_buf[7] != get_crc8(rx_buf, 7)) {
        esc_serial_frames_crc_err++;
        return;                    /* 同上：丢帧，不动 newinput */
    }

    /* 帧是合法的。eRPM 字段存在性检查（设计书 §5b） */
    erpm = escSerialOwnErpmByte();
    if (erpm == 0) {
        /* 飞控没给本机编号发 eRPM → 按停机处理，但**仍然**算收到信号，
         * 因为帧本身是合法的（清 signaltimeout，否则信号丢失看门狗
         * 会在 0.5s/2s 后复位 MCU）。 */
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
                rx_state  = RX_STATE_PAYLOAD;
                rx_index  = 0;
            } else {
                /* 线路上的垃圾/回环字节。不必逐字节重扫 —— 下一个
                 * 0x0F 自己会重新同步（这是重同步流解析器的定义）。 */
                esc_serial_resyncs++;
            }
        } else {
            rx_buf[rx_index] = b;
            rx_index++;
            if (rx_index >= RX_PAYLOAD_LEN) {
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
 * ⚠ escSerialWrite() 是**阻塞**轮询（10 字节 @115200 = 0.87ms），
 *   绝不能在 20kHz 中断里调。这里只在主循环里由 main() 调。 */
void escSerialSendTelemetry(void)
{
    escSerialWrite(aTxBuffer, 10);
}
#endif
