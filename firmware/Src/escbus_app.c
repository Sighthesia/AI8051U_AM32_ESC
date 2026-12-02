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
#include "escbus_tx.h"
#include "uart.h"
/* functions.h 必须排在 main.h 之前：main.h 声明了 fastPID 类型的 speedPid /
 * currentPid / stallPid，而 fastPID 定义在 functions.h 里。反过来 C251 会把
 * 那些声明当成函数形参（error C42/C29）。 */
#include "functions.h"
#include "main.h"        /* armed, signaltimeout, running */
#include "input.h"       /* newinput, adjusted_input, inputSet */
#include "commutate.h"   /* maskPhaseInterrupts */
#include "phaseouts.h"   /* allOff */
#include "eeprom.h"      /* LOW_VOLTAGE_CUTOFF / use_current_limit / limits */
#include "direct_app.h"  /* direct_app_nfault_asserted */
#if ESC_BUS_EXTERNAL_RX
#include "escbus_tone.h"
#include "sounds.h"
#include "peripherals.h"
#endif
#if ESC_BUS_BOOTAPP_MAINT
#include "bootapp_runtime_maint.h"
#include "bootloader_handoff.h"
#include "esc_node_config.h"
#endif

#if ESC_BUS_ENABLED

/*
 * 前台排空预算。
 *
 * 20 kHz tick 里的 escbus_poll() 用 ESCBUS_POLL_BUDGET（8 字节）：那是中断
 * 上下文，每个字节的开销都要算进换相抖动。前台 escbusAppProcess() 跑在主
 * while(1)，要处理的是 1 kHz 的 16 字节 CTRL 加上本节点自己 22 字节 TEL 的
 * 回环（R30 把 A/B 桥起来），约 20 kB/s；64 字节的 ring 按 8 字节排空跟不上，
 * 按 32 字节排空仍然有上界。
 */
#if ESC_BUS_EXTERNAL_RX
#define ESCBUS_FOREGROUND_BUDGET 32u
#else
#define ESCBUS_FOREGROUND_BUDGET ESCBUS_POLL_BUDGET
#endif

static escbus_rx_t  escbusRx;
#if !ESC_BUS_COMPACT_CTRL
/* 紧凑模式下 legacy 解析结果没有消费方，声明留着会让 Keil 报未使用。 */
static escbus_ctrl_t escbusCtrl;
#endif
#if ESC_BUS_COMPACT_CTRL
/* 紧凑模式只有一套接收状态：legacy 解析器根本不实例化，所以一个字节
 * 流不可能被两种解释交替处理。 */
static escbus_compact_rx_t escbusCompactRx;
static escbus_compact_ctrl_t escbusCompactCtrl;
#endif
static escbus_tx_t  escbusTx;
static uint8_t      escbusHaveCtrl;      /* 是否曾经收到过合法 CTRL */
static uint16_t     escbusIdleTicks;     /* 距离上一帧合法 CTRL 的 tick 数 */
static uint16_t     escbusTimeouts;      /* 超时发生次数（诊断） */
static uint8_t      escbusLinkAlive;
static uint8_t      escbusLastSeq;

/* 哪种格式在收，就报哪种格式的坏 CRC 计数。两者不会同时活动。 */
static uint16_t escbusAppBadCrc(void)
{
#if ESC_BUS_COMPACT_CTRL
    return escbusCompactRx.frames_bad_crc;
#else
    return escbusRx.frames_bad_crc;
#endif
}
static uint8_t      escbusCrcErrRecent;  /* 最近 1 s 内出现过 CRC 错 */
static uint16_t     escbusCrcErrWindow;  /* 1 s = 20000 tick 的计时 */
static uint16_t     escbusCrcErrSeen;    /* 上一次比较时的 frames_bad_crc */
static uint8_t      escbusDesyncRecent;  /* 最近 1 s 内发生过真失步 (desync_happened) */
static uint16_t     escbusDesyncWindow;
static uint8_t      escbusDesyncSeen;
/* TEL status debounce.  DRV8320H nFAULT and the startup BEMF timeout both
 * pulse for a few hundred microseconds while the bridge switches, and a single
 * sample would latch a FAULT bit that the flight controller then reports as a
 * node failure even though the motor is running normally.  A bit is only
 * published after it has been seen in ESCBUS_STATUS_DEBOUNCE consecutive TEL
 * snapshots (~6 ms apart, so ~50 ms), and is dropped as soon as it clears. */
#define ESCBUS_STATUS_DEBOUNCE 8u
static uint8_t      escbusNfaultCount;
static uint8_t      escbusStallCount;
#if ESC_BUS_BOOTAPP_MAINT
/*
 * 维护入口（ESC_BUS_BOOTAPP_MAINT）。判定规则全在
 * firmware/BootApp/Src/bootapp_runtime_maint.c，这里只提供三个硬件动作与
 * CHIPID 读取。
 *
 * 三个动作对应界面的三个注入回调：确认输出安全 / 发送一帧 / 写 mailbox 并复位。
 */

/* P1.7 = CN3.1，经 BAT54 二极管与飞控共用。只能开漏拉低，不能推挽驱动。 */
#define ESCBUS_MAINT_TX_PIN_MASK      0x80u
#define ESCBUS_MAINT_FRAME_BYTES      ((uint8_t)BOOTAPP_RUNTIME_MAINT_FRAME_LEN)
#define ESCBUS_MAINT_TI_POLL_LIMIT    0xFFFFu
/* 停止位之后的释放等待：按 40 MHz 下循环计数估的 ~30 us，只是软件上界，
 * 不是标定过的延时（本镜像没有 bootloader 的 1 us TMR0 时基）。 */
#define ESCBUS_MAINT_STOP_WAIT_POLLS  128u
/* P4.1 = STATUS_LED_PIN，LED1 经 R25 到地，与 bootloader 同一条引脚同一个节拍。 */
#define ESCBUS_MAINT_LED_MASK         0x02u
/* 1 us 时基：主环 20 kHz，一个 tick 就是 50 us。 */
#define ESCBUS_MAINT_TICK_US          ((uint32_t)(1000000ul / LOOP_FREQUENCY_HZ))

static bootapp_runtime_maint_t escbusMaint;

#if ESC_BUS_RX_DIAG
/* Bench diagnostic only, never set in a release build: the lamp answers "is the
 * receive path alive".  off = no byte has arrived, ~10 Hz = bytes arrive,
 * ~33 Hz = a CTRL frame decoded.  The main loop runs at 20 kHz. */
extern volatile uint8_t escbusDiagBytes;
static volatile uint8_t escbusDiagCtrl;
static uint16_t escbusDiagTick;
#endif
static uint8_t escbusMaintUid[7];

/*
 * 动态节点地址（文档 §6.5）。上电从 0x00FFFA00 的 16 字节记录读出来，未配发
 * 时为 ESC_NODE_UNASSIGNED（0），节点用地址 0x0E 上线。只有 PROV_ASSIGN
 * 把记录写成功之后才会改变。
 */
static uint8_t  escbusMaintLocalNode;
/* 20 kHz 主环累加的 1 us 时钟：配发帧的槽位延迟与 10 Hz 闪烁都以它为准。 */
static uint32_t escbusMaintClockUs;

/*
 * 传给 escbus_feed() 的本机地址。未配发时必须传 ESCBUS_SELF_UNASSIGNED
 * 这个哨兵：传 0 会让接收端以为自己是飞控，从而收下单播帧。
 */
static uint8_t escbusAppSelfAddress(void)
{
    if (escbusMaintLocalNode == ESC_NODE_UNASSIGNED) {
        return (uint8_t)ESCBUS_SELF_UNASSIGNED;
    }
    return escbusMaintLocalNode;
}

/* 读 CHIPID0..6：在 0x7EFDxx 扩展区，必须先置 EAXFR。读前保存、读后恢复
 * P_SW2，避免给别处的寄存器访问留下副作用。 */
static void escbusMaintReadUid(void)
{
    uint8_t saved;

    saved = P_SW2;
    P_SW2 = (uint8_t)(saved | 0x80u);
    escbusMaintUid[0] = CHIPID0;
    escbusMaintUid[1] = CHIPID1;
    escbusMaintUid[2] = CHIPID2;
    escbusMaintUid[3] = CHIPID3;
    escbusMaintUid[4] = CHIPID4;
    escbusMaintUid[5] = CHIPID5;
    escbusMaintUid[6] = CHIPID6;
    P_SW2 = saved;
}

/*
 * 把输出强制到安全态并回读确认。与 escbusAppEnterTimeout() 做同样的动作，
 * 但不计超时次数：维护锁定不是链路故障，诊断里的 timeouts 不该被它污染。
 * 回读而不是假设：写进去的值没有读回来就不算确认。
 */
static uint8_t escbusMaintConfirmSafe(void *context)
{
    uint8_t safe;

    (void)context;

    /* 先屏蔽可能重新启动换相定时器的中断，与失联路径同一个顺序。 */
    maskPhaseInterrupts();
    DISABLE_COM_TIMER_INT();

    newinput = 0;
    adjusted_input = 0;
    armed = 0;
    inputSet = 0;
#if ESC_BUS_EXTERNAL_RX
    escbusAppArmingToneCancel();
    input = 0;
    duty_cycle = duty_cycle_setpoint = 0;
    zero_input_count = armed_timeout_count = 0;
#endif
    allOff();
    running = 0;
    DRV_ENABLE_PIN = 0;

    safe = 1u;
    if (newinput != 0 || adjusted_input != 0 || armed != 0 || running != 0) {
        safe = 0u;
    }
    if (DRV_ENABLE_PIN != 0) {
        safe = 0u;
    }
    return safe;
}

/* 释放 P1.7：高阻输入、锁存为高，线上只剩外部上拉。 */
static void escbusMaintReleaseTx(void)
{
    P1M1 |= ESCBUS_MAINT_TX_PIN_MASK;
    P1M0 &= (uint8_t)~ESCBUS_MAINT_TX_PIN_MASK;
    P1 |= ESCBUS_MAINT_TX_PIN_MASK;
}

/*
 * 发一帧 MAINT_ACK。电气规则与 bootloader 相同：整帧期间 P1.7 开漏
 * （M1=1、M0=1），锁存保持高电平，所以这条线只会被拉低、不会与飞控对推；
 * 最后一字节的停止位走过去之后再放回高阻。
 *
 * 接收 ISR 会清 TI，所以发送期间必须关掉 ES；每条退出路径都恢复原值。
 */
static uint8_t escbusMaintTxFrame(void *context, const uint8_t *bytes,
                                  uint8_t length)
{
    uint8_t index;
    uint8_t es_enabled;
    uint16_t polls;

    (void)context;
    if (bytes == 0 || length == 0u) {
        return 0u;
    }
    if (length > ESCBUS_MAINT_FRAME_BYTES) {
        return 0u;
    }

    es_enabled = ES;
    ES = 0;

    P1 |= ESCBUS_MAINT_TX_PIN_MASK;
    P1M1 |= ESCBUS_MAINT_TX_PIN_MASK;
    P1M0 |= ESCBUS_MAINT_TX_PIN_MASK;

    for (index = 0u; index < length; index++) {
        SBUF = bytes[index];
        polls = 0u;
        while (TI == 0) {
            polls++;
            if (polls >= ESCBUS_MAINT_TI_POLL_LIMIT) {
                TI = 0;
                escbusMaintReleaseTx();
                ES = es_enabled;
                return 0u;
            }
        }
        TI = 0;
    }

    /* TI 在停止位开始时置位：最后一字节还在线上。先等出去再撤掉开漏驱动。 */
    for (polls = 0u; polls < (uint16_t)ESCBUS_MAINT_STOP_WAIT_POLLS; polls++) {
        _nop_();
    }
    escbusMaintReleaseTx();
    ES = es_enabled;
    return 1u;
}

/*
 * ENTER 被接受之后：关中断、再确认一次输出安全、把本次握手写进复位后仍
 * 保留的 XDATA mailbox（0x7FE0），然后软复位进 bootloader。
 *
 * 复位由 bootloader_soft_reset() 执行，它不返回。mailbox 写失败就不复位：
 * 节点留在锁定、输出关闭的状态，而不是回到正常控制。
 */
static void escbusMaintWriteMailboxAndReset(void *context, uint8_t node,
                                            const uint8_t uid[7],
                                            uint16_t nonce, uint8_t frame_seq)
{
    bootloader_handoff_mailbox_t mailbox;
    uint8_t index;

    (void)context;

    EA = 0;
    (void)escbusMaintConfirmSafe(0);

    mailbox.node = node;
    for (index = 0u; index < BOOTLOADER_HANDOFF_UID_LEN; index++) {
        mailbox.uid[index] = uid[index];
    }
    mailbox.nonce = nonce;
    mailbox.frame_seq = frame_seq;

    if (bootloader_handoff_mailbox_write(&mailbox) != 0u) {
        bootloader_soft_reset();
    }
}

#if !ESC_BUS_EXTERNAL_RX
/* 把一帧已经解析好的数据交给维护入口（轮询接收路径的回调用）。返回 1 = 这帧
 * 由维护层吃掉了（无论结果是否成功）；返回 0 = 与维护无关，调用方按原逻辑处理。
 * 前台解析路径不用它，因为那里要在回调前后单独关 ET4。 */
static uint8_t escbusMaintDispatch(const escbus_frame_t *frame,
                                   uint32_t now_us)
{
    /* 配发帧永远与维护会话无关：它没有会话、没有 token、也不写应用区。
     * 未配发的节点能收到单播以外的东西只有这一类，所以它必须排在最前面。 */
    if (escbus_prov_is_type(frame->type) != 0u) {
        (void)bootapp_runtime_maint_handle_prov(&escbusMaint, frame, now_us);
        return 1u;
    }
    if (escbus_maint_request_for_me(frame->type, frame->src, frame->dst,
                                    escbusAppAddress()) == 0u) {
        return 0u;
    }
    (void)bootapp_runtime_maint_handle(&escbusMaint, frame);
    return 1u;
}
#endif

/*
 * PROV_IDENTIFY 的闪烁输出：P4.1 推挽。先把锁存拉低再切模式，否则从高阻输入
 * 切到输出的瞬间会按随机的锁存值亮一下。
 */
static void escbusMaintLedMode(void)
{
    P4 &= (uint8_t)~ESCBUS_MAINT_LED_MASK;
    gpio_mode_set(STATUS_LED_PORT, STATUS_LED_MODE_PIN, GPIO_Mode_Out_PP);
    P4 &= (uint8_t)~ESCBUS_MAINT_LED_MASK;
}

static void escbusMaintLedSet(void *context, uint8_t on)
{
    (void)context;
    if (on != 0u) {
        P4 |= ESCBUS_MAINT_LED_MASK;
    } else {
        P4 &= (uint8_t)~ESCBUS_MAINT_LED_MASK;
    }
}

/*
 * PROV_ASSIGN 的落盘动作：写 0x00FFFA00 上的身份记录（esc_node_config_save）。
 *
 * 只有确认过输出安全、电机确实没有转、驱动器已经被关掉才允许改写身份页：
 * bootapp_runtime_maint 已经先调过 confirm_safe_outputs，这里再核对一遍全局量，
 * 因为这是全树唯一会写 0xFFFA00 的地方，而“写入成功”会直接变成一个可寻址的
 * 节点地址。写失败就不改 local_node，节点继续以 0x0E 上线、继续拒收单播。
 */
static uint8_t escbusMaintSaveNodeId(void *context, uint8_t node_id)
{
    (void)context;
    if (armed != 0 || running != 0 || inputSet != 0 || newinput != 0) {
        return 0u;
    }
    if (DRV_ENABLE_PIN != 0) {
        return 0u;
    }
    if (esc_node_config_save(node_id) == 0u) {
        return 0u;
    }
    escbusMaintLocalNode = node_id;
    return 1u;
}
#endif /* ESC_BUS_BOOTAPP_MAINT */
#if ESC_BUS_EXTERNAL_RX
static uint8_t escbusAppReady;
static uint8_t escbusSetInputDiv;
static escbus_tone_t escbusTone;
static uint8_t escbusToneApplied;
/* ARM=0 或 throttle=0（含 brake）的 CTRL 见过之后才置 1。飞控解锁的那一刻
 * 就直接给非零油门，所以"见过静止"而不是"静止持续一秒"才是解锁前提。
 * escbusAppInit() 与 escbusAppEnterTimeout() 都清 0。 */
static uint8_t escbusSeenSafeZero;
volatile uint32_t escbus_foreground_passes;
volatile uint16_t escbus_arm_notifications;
volatile uint16_t escbus_rx_overflows;

void escbusAppArmingToneCancel(void)
{
    escbus_tone_cancel(&escbusTone);
    if (escbusToneApplied) {
        allOff();
        SET_PRESCALER_PWM(0);
        SET_AUTO_RELOAD_PWM(PWM_MAX_ARR);
        SET_DUTY_CYCLE_ALL(0);
        escbusToneApplied = 0u;
    }
}

void escbusAppArmingToneStart(void)
{
    escbus_tone_start(&escbusTone);
    escbus_arm_notifications++;
}

uint8_t escbusAppArmingToneTick(void)
{
    uint8_t stage;
    stage = escbus_tone_tick(&escbusTone,
        (uint8_t)(armed && inputSet && escbusLinkAlive && newinput == 0 && !running),
        (uint16_t)(LOOP_FREQUENCY_HZ / 10));
    if (!stage) {
        escbusAppArmingToneCancel();
        return 0u;
    }
    if (stage != escbusToneApplied) {
        SET_AUTO_RELOAD_PWM(PWM_AUTORELOAD);
        SET_PRESCALER_PWM(stage == 1u ? 80u : (stage == 2u ? 70u : 40u));
        setCaptureCompare();
        (*comStepTable[2])();
        escbusToneApplied = stage;
    }
    return 1u;
}
#endif

/* --------------------------------------------------------------------------
 * 初始化
 *
 * UART1 已由 initCorePeripherals() 里的 UART1_Init() 打开（SCON/AUXR/定时器 2）。
 * 这里只做两件事：复位状态机、确保接收使能。
 * -------------------------------------------------------------------------- */
void escbusAppInit(void)
{
    escbus_rx_reset(&escbusRx);
    escbus_tx_reset(&escbusTx);
#if ESC_BUS_COMPACT_CTRL
    escbus_compact_rx_reset(&escbusCompactRx);
#endif
    escbusHaveCtrl = 0u;
    escbusIdleTicks = 0u;
    escbusTimeouts = 0u;
    escbusLinkAlive = 0u;
    escbusLastSeq = 0u;
    escbusCrcErrRecent = 0u;
    escbusCrcErrWindow = 0u;
    escbusCrcErrSeen = 0u;
    escbusDesyncRecent = 0u;
    escbusDesyncWindow = 0u;
    escbusDesyncSeen = desync_happened;
    escbusNfaultCount = 0u;
    escbusStallCount = 0u;

    /* REN = 1：允许接收。UART1_Init 里 SCON = 0xD0 已含 REN，这里再置一次
     * 是为了在 ESC_BUS_ENABLED 打开但 UART1_Init 的帧格式被改动后仍然明确。 */
    REN = 1;

    /* 清掉可能残留的接收标志，否则第一次 poll 会立刻读到垃圾。 */
    RI = 0;
#if ESC_BUS_EXTERNAL_RX
    escbusSetInputDiv = 0u;
    escbusAppReady = 1u;
    escbusSeenSafeZero = 0u;
    escbusUartRxStart();
#endif
#if ESC_BUS_BOOTAPP_MAINT
    {
        bootapp_runtime_maint_ops_t maintOps;

        /* 身份先于传输：没有 UID 就不该应答任何握手。 */
        escbusMaintReadUid();
        /* 动态地址（文档 §6.5）：未配发的节点读到 0，它接下来会用 0x0E 上线
         * 只等广播配发帧；已配发的节点直接从身份页拿到自己的地址。 */
        escbusMaintLocalNode = esc_node_config_load();
        escbusMaintClockUs = 0ul;
        escbusMaintLedMode();

        maintOps.context = 0;
        maintOps.confirm_safe_outputs = escbusMaintConfirmSafe;
        maintOps.tx_frame = escbusMaintTxFrame;
        maintOps.write_mailbox_and_reset = escbusMaintWriteMailboxAndReset;
        maintOps.save_node_id = escbusMaintSaveNodeId;
        maintOps.led_set = escbusMaintLedSet;
        bootapp_runtime_maint_init(&escbusMaint, escbusMaintLocalNode,
                                   escbusMaintUid, &maintOps);
    }
#endif
#if ESC_BUS_RX_DIAG
    /* Diagnostic build: state the interrupt enables explicitly instead of
     * relying on whatever earlier init left behind. */
    ES = 1;
    EA = 1;
#endif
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
    /* Mask the interrupt that can re-arm the commutation timer first. */
    maskPhaseInterrupts();
    DISABLE_COM_TIMER_INT();
    escbusTimeouts++;
    escbusLinkAlive = 0u;
    escbusHaveCtrl = 0u;

    newinput = 0;
    adjusted_input = 0;
    armed = 0;
    inputSet = 0;
#if ESC_BUS_EXTERNAL_RX
    escbusAppArmingToneCancel();
    input = 0;
    duty_cycle = duty_cycle_setpoint = 0;
    zero_input_count = armed_timeout_count = 0;
    escbusSeenSafeZero = 0u;
#endif

    allOff();
    running = 0;
    old_routine = 1;
    zero_crosses = 0;
    desync_check = 0;
    bemf_timeout_happened = 0;
    commutation_interval = 10000;
    average_interval = 5000;
    last_average_interval = 5000;
    commutation_intervals[0] = 0;
    commutation_intervals[1] = 0;
    commutation_intervals[2] = 0;
    commutation_intervals[3] = 0;
    commutation_intervals[4] = 0;
    commutation_intervals[5] = 0;

    /* Bus mode excludes the legacy main-loop pseudo-reset path. */
    signaltimeout = ESC_BUS_TIMEOUT_TICKS;
}

/* --------------------------------------------------------------------------
 * 应用一帧已经解码且已取到本节点油门的控制命令
 *
 * legacy 与 compact 共用这一段：格式只影响“怎么从字节里取出 armed/brake/
 * throttle”，取出来之后的解锁、刹车、油门与超时语义必须完全一致，否则
 * 两个格式的安全行为会分叉。
 * -------------------------------------------------------------------------- */
static void escbusAppApplyCtrl(uint8_t armed_cmd, uint8_t brake, uint8_t throttle,
                               uint8_t seq)
{
    escbusHaveCtrl = 1u;
    escbusIdleTicks = 0u;
    escbusLinkAlive = 1u;
    escbusLastSeq = seq;

    /* ARM=0：立刻收回解锁、停换相、油门归零。顺序是先屏蔽能重新启动换相
     * 定时器的中断，再关使能，最后关输出。 */
    if (armed_cmd == 0u) {
#if ESC_BUS_EXTERNAL_RX
        maskPhaseInterrupts();
        DISABLE_COM_TIMER_INT();
        /* 静止状态确实出现过：下一次 ARM=1 可以立刻解锁。 */
        escbusSeenSafeZero = 1u;
#endif
        armed = 0;
        inputSet = 0;
        newinput = 0;
        adjusted_input = 0;
        signaltimeout = 0;
#if ESC_BUS_EXTERNAL_RX
        escbusAppArmingToneCancel();
        input = 0;
        duty_cycle = duty_cycle_setpoint = 0;
        zero_input_count = armed_timeout_count = 0;
        allOff();
        running = 0;
        old_routine = 1;
        zero_crosses = 0;
        desync_check = 0;
        bemf_timeout_happened = 0;
        commutation_interval = 10000;
        average_interval = 5000;
        last_average_interval = 5000;
        commutation_intervals[0] = 0;
        commutation_intervals[1] = 0;
        commutation_intervals[2] = 0;
        commutation_intervals[3] = 0;
        commutation_intervals[4] = 0;
        commutation_intervals[5] = 0;
#endif
        return;
    }

    /* 刹车：油门归零，但不收回解锁状态（AM32 的 brake_on_stop 需要
     * 保持 armed 才能主动刹车）。 */
    if (brake != 0u) {
        newinput = 0;
    } else {
#if ESC_BUS_EXTERNAL_RX
        /* This port consumes normalized AM32 input, not servo microseconds. */
        newinput = throttle == 0u ? 0 :
            (int16_t)(47u + ((uint32_t)throttle * 2000u) / 255u);
#else
        newinput = (int16_t)escbus_throttle_to_us(throttle);
#endif
    }

    /* 信号超时计数清零：链路活着，不该被 PWM 捕获的超时逻辑误判。 */
    signaltimeout = 0;

    /* inputSet 表示“已确定输入类型”。收到合法 CTRL 就说明是 SERIAL_IN。 */
    inputSet = 1;

#if ESC_BUS_EXTERNAL_RX
    /*
     * 解锁（文档 §4.2）。飞控解锁的同一刻就发出 MOT_SPIN_ARM 对应的非零
     * 油门，或者从 ARM=0/thr=0 直接切到 ARM=1/thr>0；它从不先发一秒零油门。
     * 所以判据是"见过安全零值"而不是"零油门持续一秒"：
     *   - ARM=0（上一个分支）或 throttle=0 或 brake 时记下安全零值
     *   - ARM=1 时，见过安全零值且 directAppMotorEnablePermitted() 通过就
     *     立刻置 armed；零油门时再补一声解锁音，非零油门直接起转
     * 收回解锁的路径不经过这里：ARM=0 与 COMM_TIMEOUT 都立即停机。
     * nFAULT 每帧实时采样，TEL 的 status 跟着变。
     */
    direct_app_nfault_asserted = (DRV_NFAULT_PIN == 0) ? 1u : 0u;
    if (newinput == 0) {
        escbusSeenSafeZero = 1u;
    }
    if (!armed && escbusSeenSafeZero != 0u &&
        directAppMotorEnablePermitted() != 0u) {
        armed = 1;
    }
    if (newinput != 0) {
        escbusAppArmingToneCancel();
    }
#endif /* ESC_BUS_EXTERNAL_RX */
}

/* --------------------------------------------------------------------------
 * 处理一帧 CTRL
 * -------------------------------------------------------------------------- */
#if !ESC_BUS_COMPACT_CTRL
static void escbusAppHandleCtrl(const escbus_frame_t *frame)
{
#if ESC_BUS_RX_DIAG
    escbusDiagCtrl = 1u;
#endif
    if (escbus_decode_ctrl(frame->payload, frame->len, &escbusCtrl) == 0u) {
        /* 长度不对或保留位非 0：丢弃，保持上一帧状态 */
        return;
    }
    if (escbus_ctrl_for_node(&escbusCtrl, escbusAppAddress()) == 0u) {
        return;
    }

    escbusAppApplyCtrl(escbusCtrl.armed, escbusCtrl.brake, escbusCtrl.throttle,
                       frame->seq);
}
#endif /* !ESC_BUS_COMPACT_CTRL */

#if ESC_BUS_COMPACT_CTRL
/* 紧凑帧：没有 poll、没有地址，只有六个槽位与 flags。 */
static void escbusAppHandleCompact(escbus_compact_ctrl_t *ctrl)
{
    if (escbus_compact_for_node(ctrl, escbusAppAddress()) == 0u) {
        return;
    }
    escbusAppApplyCtrl(ctrl->armed, ctrl->brake, ctrl->throttle, ctrl->seq);
}
#endif /* ESC_BUS_COMPACT_CTRL */

/* --------------------------------------------------------------------------
 * 遥测快照（文档 §4.3）
 *
 * 只读既有全局量，不新增任何状态。每个字段的来源写在行后的注释里，
 * 改 AM32 代码时能直接找到对应关系。
 *
 * 未标定的量：MILLIVOLT_PER_AMP / CURRENT_OFFSET 都未实测
 * （firmware/DirectApp/README.md §6 B4），所以 current 只能当参考。
 * 但协议不负责标定，把原值发出去比不发有用。
 * -------------------------------------------------------------------------- */
#if !ESC_BUS_COMPACT_CTRL
static void escbusAppBuildTel(escbus_tel_t *tel)
{
    uint16_t status = 0u;

    /* nFault 与解锁闸门每帧实时采样一次：这两个值决定了"能不能起转"，
     * 用上电时的快照回传等于报旧状态。 */
    direct_app_nfault_asserted = (DRV_NFAULT_PIN == 0) ? 1u : 0u;

    /* 位图。与文档 §4.3 的表一一对应。 */
    if (degrees_celsius > eepromBuffer.eeppack.limits.temperature) {
        status |= ESCBUS_ST_OVER_TEMP;
    }
    if (LOW_VOLTAGE_CUTOFF) {
        status |= ESCBUS_ST_LOW_VOLTAGE;
    }
    if (bemf_timeout_happened > bemf_timeout) {
        if (escbusStallCount < ESCBUS_STATUS_DEBOUNCE) {
            escbusStallCount++;
        }
    } else {
        escbusStallCount = 0u;
    }
    if (escbusStallCount >= ESCBUS_STATUS_DEBOUNCE) {
        status |= ESCBUS_ST_STALL;
    }
    if (escbusDesyncRecent) {
        status |= ESCBUS_ST_DESYNC;
    }
    if (use_current_limit && (duty_cycle_setpoint > use_current_limit_adjust)) {
        status |= ESCBUS_ST_OVERCURRENT;
    }
    if (direct_app_nfault_asserted) {
        if (escbusNfaultCount < ESCBUS_STATUS_DEBOUNCE) {
            escbusNfaultCount++;
        }
    } else {
        escbusNfaultCount = 0u;
    }
    if (escbusNfaultCount >= ESCBUS_STATUS_DEBOUNCE) {
        status |= ESCBUS_ST_DRIVER_FAULT;
    }
    /* 闸门本身也能挡住起转（编译期确认项、B1 探针构建）。闸门关着却报
     * ARMED/RUNNING 会让飞控以为电机在转，所以这一位必须一起回传。 */
    if (directAppMotorEnablePermitted() == 0u) {
        status |= ESCBUS_ST_DRIVER_FAULT;
    }
    if (escbusLinkAlive == 0u) {
        status |= ESCBUS_ST_COMM_TIMEOUT;
    }
    if (escbusCrcErrRecent) {
        status |= ESCBUS_ST_BAD_CRC;
    }
    tel->status = status;

    /* 状态机快照。顺序很重要：先判故障，再判运行。 */
    if (status & (ESCBUS_ST_OVER_TEMP | ESCBUS_ST_LOW_VOLTAGE |
                  ESCBUS_ST_STALL | ESCBUS_ST_DRIVER_FAULT |
                  ESCBUS_ST_DESYNC)) {
        tel->state = ESCBUS_STATE_FAULT;
    } else if (stepper_sine) {
        tel->state = ESCBUS_STATE_SINE_START;
    } else if (running) {
        tel->state = ESCBUS_STATE_RUNNING;
    } else if (prop_brake_active) {
        tel->state = ESCBUS_STATE_BRAKING;
    } else if (armed) {
        tel->state = ESCBUS_STATE_ARMED;
    } else {
        tel->state = ESCBUS_STATE_IDLE;
    }

    /*
     * 转速。AM32 的 e_rpm 在两条路径上单位不同（文档 §12.2 第 8 条）：
     *   main.c:2355  e_rpm = running * (600000 / e_com_time)   电转速/10
     *   main.c:2463  e_rpm = 600 / step_delay                 电转速/100 量级
     * 协议要求“电转速/100”。正弦启动分支自己算，其余路径把 /10 转成 /100。
     */
    /* AM32 e_rpm = running * (600000 / e_com_time) where e_com_time is in
     * 10 us / 0.5 us scaled units = erpm/10 (verified on bench: 41600 / 10 =
     * 4160 RPM).  Protocol TEL.erpm is erpm/100. */
    if (stepper_sine) {
        tel->erpm = e_rpm;
    } else {
        tel->erpm = (uint16_t)(e_rpm / 10u);
    }

    /* current 单位：实际电流（1 = 10 mA）。am32 已经把 actual_current
     * 算成 10 mA 单位（main.c:2301 注释 “10mA”）。直接透传。 */
    tel->current = (actual_current < 0) ? 0u : (uint16_t)actual_current;

    /* battery_voltage 单位是 10 mV（main.c:2299 的 VOLTAGE_DIVIDER/100）。 */
    tel->voltage = battery_voltage;

    tel->temp = (int8_t)degrees_celsius;

    /* 输出占空比 0..255。duty_cycle 的上限是 2000（文档 §4.2 的 PWM 量程）。 */
    if (duty_cycle <= 0) {
        tel->duty = 0u;
    } else if (duty_cycle >= 2000) {
        tel->duty = 255u;
    } else {
        tel->duty = (uint8_t)((duty_cycle * 255L) / 2000L);
    }

    /* consumed_current 是 float mAh（main.c:2149 累加）。截断到 uint16。 */
    if (consumed_current <= 0.0f) {
        tel->consumed = 0u;
    } else if (consumed_current >= 65535.0f) {
        tel->consumed = 65535u;
    } else {
        tel->consumed = (uint16_t)consumed_current;
    }

    tel->last_seq = escbusLastSeq;
}
#endif /* !ESC_BUS_COMPACT_CTRL */

/* --------------------------------------------------------------------------
 * 主环 tick
 * -------------------------------------------------------------------------- */
#if ESC_BUS_RX_DIAG
static void escbusDiagLamp(void)
{
    uint16_t period;
    /* Backstop: poll the receive flag the way the loader does, so a byte is
     * detected even when the UART interrupt is never taken.  Any single catch
     * is enough to tell "the UART receives" from "the UART does not". */
    if (RI != 0u) {
        (void)SBUF;
        RI = 0u;
        escbusDiagBytes = 1u;
    }
    period = (escbusDiagCtrl != 0u) ? 300u
           : ((escbusDiagBytes != 0u) ? 1000u : 0u);
    if (period == 0u) {
        return;
    }
    if (++escbusDiagTick >= period) {
        escbusDiagTick = 0u;
        P41 = (P41 != 0) ? 0 : 1;
    }
}
#endif

void escbusAppTick(void)
{
#if ESC_BUS_RX_DIAG
    escbusDiagLamp();
#endif
#if ESC_BUS_BOOTAPP_MAINT
    /* 20 kHz hot path: only advance the 1 us clock here.  In external-RX
     * builds the maint tick and 1 s fault windows run in foreground
     * escbusAppProcess() so tenKhzRoutine() stays well inside its 50 us
     * budget and never starves open-loop BEMF polling or main(). */
    escbusMaintClockUs += ESCBUS_MAINT_TICK_US;
#if !ESC_BUS_EXTERNAL_RX
    bootapp_runtime_maint_set_state(&escbusMaint,
                                    (uint8_t)(armed != 0 ? 1u : 0u),
                                    (uint8_t)(running != 0 ? 1u : 0u));
    bootapp_runtime_maint_tick(&escbusMaint, escbusMaintClockUs);
#endif
#endif
#if !ESC_BUS_EXTERNAL_RX
    escbus_frame_t frame;
    escbus_tel_t tel;
    uint8_t avail;
#if ESC_BUS_BOOTAPP_MAINT
    uint8_t maint_locked;
    uint8_t unassigned;

    /*
     * 未配发的节点必须完全静默：它没有单播地址，所以收不到可信的 CTRL；
     * 也没有合法的发送方地址，所以不能发 TEL。这一条和“维护锁定”走同一条
     * fail-closed 路径。锁定期间每 tick 把输出拉回安全态：别的路径（例如既
     * 有的解锁逻辑）再改一次这些全局量，也不会让电机重新上电。
     */
    unassigned = (uint8_t)(escbusMaintLocalNode == ESC_NODE_UNASSIGNED ? 1u
                                                                    : 0u);
    maint_locked = (uint8_t)(unassigned != 0u
                             || bootapp_runtime_maint_is_locked(&escbusMaint)
                                    != 0u);
    if (maint_locked != 0u) {
        (void)escbusMaintConfirmSafe(0);
    }
#endif

    /*
     * 发送与接收的先后顺序：先推进发送，再收。
     *
     * 理由：发送占用本 tick 的最后一个字节位置（写 SBUF），放在前面可以
     * 保证每 tick 的发送点固定在同一个位置，不给换相中断引入随机性。
     * 接收是纯内存操作，放在后面无所谓。
     */
#if ESC_BUS_BOOTAPP_MAINT
    if (maint_locked == 0u) {
        (void)escbus_tx_tick(&escbusTx);
    }
#else
    (void)escbus_tx_tick(&escbusTx);
#endif

    /* 每 tick 最多消费 8 字节。RI 是“收到一个字节”的标志，这里逐个取。 */
    for (avail = 0u; avail < ESCBUS_POLL_BUDGET; avail++) {
        if (RI == 0) {
            break;
        }
        RI = 0;
#if ESC_BUS_BOOTAPP_MAINT
        /* 未配发的节点用 0x0E 这个哨兵注册接收端：传 0 会被当成飞控自己。 */
        if (escbus_feed(&escbusRx, SBUF, &frame, escbusAppSelfAddress())
            == ESCBUS_OK) {
#else
        if (escbus_feed(&escbusRx, SBUF, &frame, escbusAppAddress()) == ESCBUS_OK) {
#endif
#if ESC_BUS_BOOTAPP_MAINT
            if (escbusMaintDispatch(&frame, escbusMaintClockUs) != 0u) {
                maint_locked = (uint8_t)(unassigned != 0u
                    || bootapp_runtime_maint_is_locked(&escbusMaint) != 0u);
                if (maint_locked != 0u) {
                    (void)escbusMaintConfirmSafe(0);
                }
                continue;
            }
            if (maint_locked != 0u) {
                /* 锁定或未配发期间 CTRL 不处理，也就没有 TEL 回传。 */
                continue;
            }
#endif
            if (frame.type == ESCBUS_TYPE_CTRL) {
                escbusAppHandleCtrl(&frame);

                /*
                 * 文档 §9.3：TEL 只能在被 poll 选中时发送。
                 * 条件：
                 *   - 本节点就是 CTRL.poll 指定的那一路
                 *   - 上一帧 TEL 已经发完（否则会覆盖 buf，帧被截断）
                 *
                 * 上一帧没发完就跳过本轮，下一个超帧（1 ms 后）再试。
                 * 发射器一帧只需 22 个 tick（1.1 ms），比轮询周期
                 * 6 ms 短得多，所以正常情况下不会错过。
                 */
                if (escbusCtrl.poll == escbusAppAddress() &&
                    escbus_tx_busy(&escbusTx) == 0u) {
                    escbusAppBuildTel(&tel);
                    (void)escbus_build_tel(&escbusTx, &tel, escbusAppAddress(),
                                           escbusLastSeq);
                }
            }
            /* 其它类型（PARAM_REQ / NODE_*）暂不处理，留到参数通道实现时再加。
             * TEL 收到说明是回环，已被 src==self 挡掉，走不到这里。 */
        }
    }

#else
    if (!escbusAppReady) {
        return;
    }
    /* Match ss15hold221 directAppBenchTick(): run setInput() every 10th 20 kHz
     * tick (2 kHz) inside tenKhzRoutine() so startup/duty clamping is 100%
     * synchronous with the 20 kHz loop and never races with foreground ET4=0. */
    if (escbusHaveCtrl != 0u && escbusTone.stage == 0u) {
        escbusSetInputDiv++;
        if (escbusSetInputDiv >= 10u) {
            escbusSetInputDiv = 0u;
            setInput();
        }
    }
#endif

#if !ESC_BUS_EXTERNAL_RX
    /* CRC 错统计的 1 s 滑动窗口，给 status.BAD_CRC 用。 */
    if (escbusCrcErrWindow > 0u) {
        escbusCrcErrWindow--;
        if (escbusCrcErrWindow == 0u) {
            escbusCrcErrRecent = 0u;
        }
    }
    if (escbusAppBadCrc() != escbusCrcErrSeen) {
        escbusCrcErrSeen = escbusAppBadCrc();
        escbusCrcErrRecent = 1u;
        escbusCrcErrWindow = LOOP_FREQUENCY_HZ;   /* 1 s */
    }

    /* 真失步 1 s 滑动窗口：AM32 的 desync_check 每 6 次换相置 1 请求检查，
     * 并非失步事件；desync_happened 自增才是真正发生了失步。 */
    if (escbusDesyncWindow > 0u) {
        escbusDesyncWindow--;
        if (escbusDesyncWindow == 0u) {
            escbusDesyncRecent = 0u;
        }
    }
    if (desync_happened != escbusDesyncSeen) {
        escbusDesyncSeen = desync_happened;
        escbusDesyncRecent = 1u;
        escbusDesyncWindow = LOOP_FREQUENCY_HZ;   /* 1 s */
    }
#endif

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

#if ESC_BUS_EXTERNAL_RX
/* UART ISR only enqueues bytes. Parse at most eight in foreground. */
void escbusAppProcess(void)
{
#if !ESC_BUS_COMPACT_CTRL
    escbus_frame_t frame;
#endif
#if !ESC_BUS_COMPACT_CTRL && ESC_BUS_BOOTAPP_MAINT
    escbus_status_t status;
#endif
#if ESC_BUS_COMPACT_CTRL
    escbus_compact_ctrl_t ctrl;
#endif
    uint8_t byte;
    uint8_t budget;
    uint8_t timer_enabled;
    if (!escbusAppReady) {
        return;
    }
    escbusUartTxPoll();
    escbus_foreground_passes++;
#if ESC_BUS_BOOTAPP_MAINT
    if ((escbus_foreground_passes & 0x3Ful) == 0ul) {
        uint32_t now_us;
        timer_enabled = ET4;
        ET4 = 0;
        now_us = escbusMaintClockUs;
        ET4 = timer_enabled;
        bootapp_runtime_maint_set_state(&escbusMaint,
                                        (uint8_t)(armed != 0 ? 1u : 0u),
                                        (uint8_t)(running != 0 ? 1u : 0u));
        bootapp_runtime_maint_tick(&escbusMaint, now_us);
    }
#endif
    /* Foreground 1 s fault windows for TEL status (BAD_CRC / DESYNC). */
    if (escbusAppBadCrc() != escbusCrcErrSeen) {
        escbusCrcErrSeen = escbusAppBadCrc();
        escbusCrcErrRecent = 1u;
        escbusCrcErrWindow = 1000u;
    } else if (escbusCrcErrWindow > 0u) {
        escbusCrcErrWindow--;
        if (escbusCrcErrWindow == 0u) {
            escbusCrcErrRecent = 0u;
        }
    }
    if (desync_happened != escbusDesyncSeen) {
        escbusDesyncSeen = desync_happened;
        escbusDesyncRecent = 1u;
        escbusDesyncWindow = 1000u;
    } else if (escbusDesyncWindow > 0u) {
        escbusDesyncWindow--;
        if (escbusDesyncWindow == 0u) {
            escbusDesyncRecent = 0u;
        }
    }
    if (escbusUartRxOverflow()) {
        escbus_rx_overflows++;
#if ESC_BUS_COMPACT_CTRL
        escbus_compact_rx_reset(&escbusCompactRx);
#else
        escbus_rx_reset(&escbusRx);
#endif
        return;
    }
    for (budget = 0u; budget < ESCBUS_FOREGROUND_BUDGET; budget++) {
        if (!escbusUartRxRead(&byte)) {
            break;
        }
#if ESC_BUS_COMPACT_CTRL
        if (escbus_compact_feed(&escbusCompactRx, byte, &ctrl)) {
            /* Exclude the 20 kHz arming/timeout task while changing its
             * shared values. UART RX interrupts remain enabled. */
            timer_enabled = ET4;
            ET4 = 0;
            escbusAppHandleCompact(&ctrl);
            ET4 = timer_enabled;
        }
#else
#if ESC_BUS_BOOTAPP_MAINT
        status = escbus_feed(&escbusRx, byte, &frame, escbusAppSelfAddress());
        /*
         * 配发帧先处理：它们没有会话、没有 token、也不写应用区，未配发的
         * 节点唯一能收到的就是这一类。PROV_ASSIGN 会擦写 0xFFFA00，所以它
         * 只能在前台跑（本函数），不能在 20 kHz 中断里跑。
         */
        if (status == ESCBUS_OK && escbus_prov_is_type(frame.type) != 0u) {
            timer_enabled = ET4;
            ET4 = 0;
            (void)bootapp_runtime_maint_handle_prov(&escbusMaint, &frame,
                                                    escbusMaintClockUs);
            ET4 = timer_enabled;
            continue;
        }
        if (status == ESCBUS_OK && frame.type == ESCBUS_TYPE_CTRL) {
#else
        if (escbus_feed(&escbusRx, byte, &frame, escbusAppAddress()) == ESCBUS_OK &&
            frame.type == ESCBUS_TYPE_CTRL) {
#endif
#if ESC_BUS_BOOTAPP_MAINT
            /* 锁定或未配发期间不处理 CTRL；维护帧走下面的分支单独分发。
             * 未配发就没有单播地址，也就不存在可信的油门来源。 */
            if (escbusMaintLocalNode == ESC_NODE_UNASSIGNED
                || bootapp_runtime_maint_is_locked(&escbusMaint) != 0u) {
                return;
            }
#endif
            /* Exclude the 20 kHz TMR4 loop while updating shared state AND
             * running setInput(): setInput() writes unclamped map() into
             * duty_cycle_setpoint before clamping to startup_max_duty_cycle at
             * the bottom, and starts commutation when running==0.  Masking only
             * ET4 keeps TMR0/CMP/UART1 active while preventing TMR4 from seeing
             * an unclamped intermediate duty spike. */
            timer_enabled = ET4;
            ET4 = 0;
            escbusAppHandleCtrl(&frame);
            ET4 = timer_enabled;

            /*
             * TEL 回传（文档 §9.3）：只有被 CTRL.poll 选中的节点才发。
             * UART 还在发上一帧就跳过，下一个超帧再试。
             * Keil C251 按 C90 编译，变量只能声明在块首，所以这里另起一块。
             */
            if (escbusCtrl.poll == escbusAppAddress() &&
                escbusUartTxBusy() == 0u) {
                escbus_tel_t tel;
                /* escbusAppBuildTel() uses MDU32/TFPU; exclude TMR4 while
                 * snapshotting so tenKhzRoutine() cannot clobber MDU32 SFRs. */
                timer_enabled = ET4;
                ET4 = 0;
                escbusAppBuildTel(&tel);
                ET4 = timer_enabled;
                if (escbus_build_tel(&escbusTx, &tel, escbusAppAddress(),
                                     escbusLastSeq) != 0u) {
                    if (escbusUartTxStart(escbusTx.buf, escbusTx.len) != 0u) {
                        escbusTx.seq++;
                    }
                    escbusTx.active = 0u;
                }
            }
        }
#if ESC_BUS_BOOTAPP_MAINT
        /*
         * 维护帧单独分发：解析器已经做过 CRC / 地址过滤，本分支只负责把
         * 属于本机的 MAINT 请求交给维护入口，并在需要时把输出拉回安全态。
         * ET4 在回调期间关闭，因为确认安全态会改 20 kHz 任务也在用的量。
         */
        if (status == ESCBUS_OK &&
            escbus_maint_request_for_me(frame.type, frame.src, frame.dst,
                                        escbusAppAddress()) != 0u) {
            timer_enabled = ET4;
            ET4 = 0;
            (void)bootapp_runtime_maint_handle(&escbusMaint, &frame);
            if (bootapp_runtime_maint_is_locked(&escbusMaint) != 0u) {
                (void)escbusMaintConfirmSafe(0);
            }
            ET4 = timer_enabled;
        }
#endif /* ESC_BUS_BOOTAPP_MAINT */
#endif /* ESC_BUS_COMPACT_CTRL */
    }
}
#endif

/* --------------------------------------------------------------------------
 * 查询
 * -------------------------------------------------------------------------- */
uint8_t escbusAppAddress(void)
{
#if ESC_BUS_BOOTAPP_MAINT
    /* 动态地址（文档 §6.5）：0 表示尚未配发。调用方拿到的 0 不匹配任何单播，
     * 所以“未配发”在地址匹配这一层就已经是 fail-closed 的。 */
    return escbusMaintLocalNode;
#else
    return (uint8_t)ESC_BUS_NODE_ADDRESS;
#endif
}

uint8_t escbusAppLinkAlive(void)
{
    return escbusLinkAlive;
}

uint16_t escbusAppFramesOk(void)
{
#if ESC_BUS_COMPACT_CTRL
    return escbusCompactRx.frames_ok;
#else
    return escbusRx.frames_ok;
#endif
}

uint16_t escbusAppFramesBadCrc(void)
{
#if ESC_BUS_COMPACT_CTRL
    return escbusCompactRx.frames_bad_crc;
#else
    return escbusRx.frames_bad_crc;
#endif
}

uint16_t escbusAppFramesSelf(void)
{
#if ESC_BUS_COMPACT_CTRL
    /* Compact frames carry no source address, so self-echo cannot be told
     * apart from a real frame by address.  A receive-only node never
     * transmits, so the counter is meaningless here rather than zero-by-luck. */
    return 0u;
#else
    return escbusRx.frames_self;
#endif
}
uint16_t escbusAppTimeoutCount(void) { return escbusTimeouts; }
uint8_t  escbusAppLastSeq(void)      { return escbusLastSeq; }

#endif /* ESC_BUS_ENABLED */
