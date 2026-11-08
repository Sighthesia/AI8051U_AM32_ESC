/*
 * escbus_app.c
 *
 * ESC Bus 的硬件侧：UART1 收字节 -> 协议层 -> 全局油门/解锁状态。
 *
 * 为什么在主环轮询而不是 UART 中断：
 *   文档 §7.2。20 kHz 主环 + 500 kbps 下每 22 us 一次 RX 中断，中断进出
 *   开销会挤占换相比较器中断。轮询每次最多消费 8 字节，一帧 CTRL 16 字节
 *   352 us = 7 个主环周期，2 个周期收完，不会积压。
 *
 * 为什么超时用主环 tick 而不是时间戳：
 *   tenKhzRoutine 就是 20 kHz 的定时器中断，tick 数天然就是时间。
 *   读 AP_HAL 式的 millis() 在这里不存在，也不该为此引入一个定时器。
 *
 * 安全语义（文档 §4.4）：
 *   - CTRL.ARM=0           -> 立刻 disarmed，油门归零
 *   - CTRL.ARM=1 且无故障   -> 交给既有 armed 逻辑（不在这里直接置位）
 *   - 超时                 -> 油门归零 + disarmed + 停换相
 *   - 保留位非 0 / CRC 错   -> 整帧丢弃，保持上一帧状态（不因噪声停车）
 *
 * 最后一条是刻意的：链路噪声不应该让电机停转，否则一根松线就是一次坠机。
 * 真正需要停车的是“收不到帧”，由超时处理。
 */

#include "escbus_app.h"
#include "escbus.h"
#include "uart.h"
/* functions.h 必须排在 main.h 之前：main.h 声明了 fastPID 类型的 speedPid /
 * currentPid / stallPid，而 fastPID 定义在 functions.h 里。反过来 C251 会把
 * 那些声明当成函数形参（error C42/C29）。 */
#include "functions.h"
#include "main.h"        /* armed, signaltimeout, running */
#include "input.h"       /* newinput, adjusted_input, inputSet */
#include "phaseouts.h"   /* allOff */
#include "commutate.h"   /* maskPhaseInterrupts */

#if ESC_BUS_ENABLED

static escbus_rx_t  escbusRx;
static escbus_ctrl_t escbusCtrl;
static uint8_t      escbusHaveCtrl;      /* 是否曾经收到过合法 CTRL */
static uint16_t     escbusIdleTicks;     /* 距离上一帧合法 CTRL 的 tick 数 */
static uint16_t     escbusTimeouts;      /* 超时发生次数（诊断） */
static uint8_t      escbusLinkAlive;
static uint8_t      escbusLastSeq;

/* --------------------------------------------------------------------------
 * 初始化
 *
 * UART1 已由 initCorePeripherals() 里的 UART1_Init() 打开（SCON/AUXR/定时器 2）。
 * 这里只做两件事：复位状态机、确保接收使能。
 * -------------------------------------------------------------------------- */
void escbusAppInit(void)
{
    escbus_rx_reset(&escbusRx);
    escbusHaveCtrl = 0u;
    escbusIdleTicks = 0u;
    escbusTimeouts = 0u;
    escbusLinkAlive = 0u;
    escbusLastSeq = 0u;

    /* REN = 1：允许接收。UART1_Init 里 SCON = 0xD0 已含 REN，这里再置一次
     * 是为了在 ESC_BUS_ENABLED 打开但 UART1_Init 的帧格式被改动后仍然明确。 */
    REN = 1;

    /* 清掉可能残留的接收标志，否则第一次 poll 会立刻读到垃圾。 */
    RI = 0;
}

/* --------------------------------------------------------------------------
 * 失联处理
 *
 * 与既有 signaltimeout 的行为保持一致（main.c:2101 起）：超时关输出、
 * 停换相、要求重新解锁。**不复位**——NVIC_SystemReset 在 AI8051U 上是
 * while(1)（targets.h），复位会永久停在原地，飞控看到的 TEL 就断了。
 * -------------------------------------------------------------------------- */
static void escbusAppEnterTimeout(void)
{
    escbusTimeouts++;
    escbusLinkAlive = 0u;
    escbusHaveCtrl = 0u;

    newinput = 0;
    adjusted_input = 0;
    armed = 0;
    inputSet = 0;

    allOff();
    maskPhaseInterrupts();
    running = 0;

    /* 让既有的信号超时逻辑也认为链路断了，这样它的 0.5 s / 2 s 分支
     * 不会在我们已经处理过之后再触发一次。 */
    signaltimeout = ESC_BUS_TIMEOUT_TICKS;
}

/* --------------------------------------------------------------------------
 * 处理一帧 CTRL
 * -------------------------------------------------------------------------- */
static void escbusAppHandleCtrl(const escbus_frame_t *frame)
{
    if (escbus_decode_ctrl(frame->payload, frame->len, &escbusCtrl) == 0u) {
        /* 长度不对或保留位非 0：丢弃，保持上一帧状态 */
        return;
    }
    if (escbus_ctrl_for_node(&escbusCtrl, escbusAppAddress()) == 0u) {
        return;
    }

    escbusHaveCtrl = 1u;
    escbusIdleTicks = 0u;
    escbusLinkAlive = 1u;
    escbusLastSeq = frame->seq;

    /* 解锁意图。注意：ARM=1 只表示“允许解锁”，真正的 armed 仍由既有的
     * 握手（零油门持续 1 秒 + directAppMotorEnablePermitted）决定。
     * 这里只在 ARM=0 时强制收回，绝不主动置 armed=1——那条路径必须经过
     * direct_app.c 的安全闸门。 */
    if (escbusCtrl.armed == 0u) {
        armed = 0;
        inputSet = 0;
        newinput = 0;
        adjusted_input = 0;
        signaltimeout = 0;
        return;
    }

    /* 刹车：油门归零，但不收回解锁状态（AM32 的 brake_on_stop 需要
     * 保持 armed 才能主动刹车）。 */
    if (escbusCtrl.brake != 0u) {
        newinput = 0;
    } else {
        newinput = (int16_t)escbus_throttle_to_us(escbusCtrl.throttle);
    }

    /* 反转。既有的 setInput() 通过 forward 变量处理方向，这里只记录意图，
     * 真正的换相方向由 setInput() 的 bi_direction 分支决定。 */

    /* 信号超时计数清零：链路活着，不该被 PWM 捕获的超时逻辑误判。 */
    signaltimeout = 0;

    /* inputSet 表示“已确定输入类型”。收到合法 CTRL 就说明是 SERIAL_IN。 */
    inputSet = 1;
}

/* --------------------------------------------------------------------------
 * 主环 tick
 * -------------------------------------------------------------------------- */
void escbusAppTick(void)
{
    escbus_frame_t frame;
    uint8_t got;
    uint8_t avail;

    /* 每 tick 最多消费 8 字节。RI 是“收到一个字节”的标志，这里逐个取。 */
    for (avail = 0u; avail < ESCBUS_POLL_BUDGET; avail++) {
        if (RI == 0) {
            break;
        }
        RI = 0;
        if (escbus_feed(&escbusRx, SBUF, &frame, escbusAppAddress()) == ESCBUS_OK) {
            if (frame.type == ESCBUS_TYPE_CTRL) {
                escbusAppHandleCtrl(&frame);
            }
            /* 其它类型（TEL/PARAM/NODE_*）在接收端暂不处理：
             * TEL 由本节点发送，收到说明是回环，已被 src==self 挡掉；
             * PARAM_REQ 需要写 EEPROM，留到参数通道实现时再加。 */
        }
    }

    /* 超时推进。只在收到帧时清零，所以 100 ms 无帧就会触发。 */
    if (escbusIdleTicks < 0xFFFFu) {
        escbusIdleTicks++;
    }
    if (escbusHaveCtrl && escbusIdleTicks > ESC_BUS_TIMEOUT_TICKS) {
        escbusAppEnterTimeout();
    }

    /* 从未收到过任何 CTRL：保持油门为 0，但不主动改 armed。
     * 上电时 armed 本来就是 0，主动清零反而会覆盖测试镜像的初始状态。 */
    if (!escbusHaveCtrl) {
        newinput = 0;
    }
}

/* --------------------------------------------------------------------------
 * 查询
 * -------------------------------------------------------------------------- */
uint8_t escbusAppAddress(void)
{
    return (uint8_t)ESC_BUS_NODE_ADDRESS;
}

uint8_t escbusAppLinkAlive(void)
{
    return escbusLinkAlive;
}

uint16_t escbusAppFramesOk(void)     { return escbusRx.frames_ok; }
uint16_t escbusAppFramesBadCrc(void) { return escbusRx.frames_bad_crc; }
uint16_t escbusAppFramesSelf(void)   { return escbusRx.frames_self; }
uint16_t escbusAppTimeoutCount(void) { return escbusTimeouts; }
uint8_t  escbusAppLastSeq(void)      { return escbusLastSeq; }

#endif /* ESC_BUS_ENABLED */
