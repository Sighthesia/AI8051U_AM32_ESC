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
#if ESC_BUS_TEL_RAW_ADC
#include "adc.h"         /* raw samples, diagnostic builds only */
/* Defined in main.c and not exported by main.h; the diagnostic payload reports
 * it to tell "the sampling callback never ran" from "it ran and read zero". */
extern uint8_t PROCESS_ADC_FLAG;
#endif
#if ESC_BUS_EXTERNAL_RX
#include "escbus_tone.h"
#include "sounds.h"
#include "peripherals.h"
#endif

#if ESC_BUS_ENABLED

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
/*
 * TEL 发送缓冲必须是 **xdata**（手册 10.2.12 的存储器映射：DMA 读的是
 * 内部扩展数据区 01:0000-01:FFFF，也就是 C251 的 xdata 段；CPU 自己的
 * edata 在 00:0xxx，DMA 够不到）。UR1T_TXA 只有 16 位，取的是 xdata 段内
 * 的 **偏移**，即 (uint16_t)&buf 的低 16 位。
 *
 * 实测教训：把它放成 edata 静态变量时，DMA 照样发满 22 字节，但读的是
 * 01:02CC 那块没用过的 xdata —— 飞控侧表现为“六个节点里只有本节点收不到，
 * 且 CRC 错为 0”（字节里根本没有 0xB5 0xEB）。
 */
static escbus_tx_t  xdata escbusTx;
static uint8_t      escbusHaveCtrl;      /* 是否曾经收到过合法 CTRL */
static uint16_t     escbusIdleTicks;     /* 距离上一帧合法 CTRL 的 tick 数 */
static uint16_t     escbusTimeouts;      /* 超时发生次数（诊断） */
static uint8_t      escbusLinkAlive;
static uint8_t      escbusLastSeq;
#if DIRECT_APP_RELEASE_DEFAULTS
static uint8_t      escbusNodeAddress;
static uint8_t      escbusStallLatched;
#endif
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
/* 自有输入状态机的状态（语义见 targets.h 的 ESC_BUS_OWN_MOTOR_SM）。 */
#define MOTORSM_IDLE   0u
#define MOTORSM_ARMED  1u
#define MOTORSM_START  2u
#define MOTORSM_RUN    3u
#define MOTORSM_FAULT  4u
static uint8_t  motorSmState;
static uint8_t  motorSmHalted;
static uint8_t  motorSmArmCmd;
static uint8_t  motorSmDivider;
static uint16_t motorSmZeroTicks;
static uint16_t motorSmSettleTicks;
static int16_t  motorSmTarget;
static int16_t  motorSmPublished;
static uint8_t  motorSmThrottleByte;
static uint8_t  motorSmArmCmdSeen;
static uint16_t motorSmDuty;
static uint8_t  motorSmApplyCtrlRan;
#endif

/*
 * 遥测发送门：起转阶段（还在轮询路径里、过零计数不足）一律不回 TEL。
 * 见 targets.h 的 ESC_BUS_TEL_GATE_COUNTS：实测 TEL 的 UART1 TX DMA
 * 会把换相时序打乱到抖动。
 */
static uint8_t escbusAppTelAllowed(void)
{
#if ESC_BUS_TEL_GATE_COUNTS > 0
    /*
     * 起转期间默认完全不回 TEL（实测一帧/6 ms 就足以打乱换相），但那样
     * 现场就没有任何观测手段。折中：被门挡住时按 tick 计数放行，
     * 每 ESC_BUS_TEL_GATE_SLOW_TICKS 次尝试回一帧，约 1 帧/秒。
     */
    static uint16_t gated_ticks;

    if (!running) {
        return 1u;
    }
    if (old_routine || zero_crosses < (uint16_t)ESC_BUS_TEL_GATE_COUNTS) {
        gated_ticks++;
        if (gated_ticks >= (uint16_t)ESC_BUS_TEL_GATE_SLOW_TICKS) {
            gated_ticks = 0u;
            return 1u;
        }
        return 0u;
    }
    gated_ticks = 0u;
    return 1u;
#else
    return 1u;
#endif
}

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
#if ESC_BUS_EXTERNAL_RX
static uint8_t escbusAppReady;
static escbus_tone_t escbusTone;
static uint8_t escbusToneApplied;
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
#if DIRECT_APP_RELEASE_DEFAULTS
#if ESC_BUS_FORCE_NODE_ADDRESS
    escbusNodeAddress = ESC_BUS_FORCE_NODE_ADDRESS;
#else
    escbusNodeAddress = eepromBuffer.buffer[RELEASE_ADDRESS_OFFSET];
#endif
#endif
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
    /*
     * 与 bench_run 对齐：台架镜像在 arm 时把这几项强制写进 RAM（不落盘），
     * 而 release 镜像靠 EEPROM 默认值。实测同占空比下 ss15hold 能转、本模块
     * 不转，这是两侧已知差异之一，先按台架值统一。
     */
    eepromBuffer.eeppack.stuck_rotor_protection = 0;
    eepromBuffer.eeppack.stall_protection = 0;
    eepromBuffer.eeppack.brake_on_stop = 0;
    eepromBuffer.eeppack.bi_direction = 0;
#endif

#if ESC_BUS_STARTUP_DUTY_CAP
    {
        /* Defined in eeprom.c as int32_t; raised here because a bus-armed bench
         * never reaches directAppBenchArm(), which is where the bench build
         * normally lifts it.
         *
         * 这段以前写在 escbusAppProcess() 的「接收环形缓冲溢出」分支里，于是
         * 只有链路出问题时才生效，健康链路上永远抬不起来：实测 10% 油门时
         * duty_setpoint 被钉在 startup_max_duty_cycle=200（10%），起转段正好
         * 落在会抖的区间，old_routine 永远是 1。 */
        extern int32_t startup_max_duty_cycle;

        if (startup_max_duty_cycle < ESC_BUS_STARTUP_DUTY_CAP) {
            startup_max_duty_cycle = ESC_BUS_STARTUP_DUTY_CAP;
        }
    }
#endif

    escbus_rx_reset(&escbusRx);
    escbus_tx_reset(&escbusTx);
#if ESC_BUS_TEL
    /* UART1 已在 initCorePeripherals() 里初始化，这里接上 TX DMA。 */
    escbus_tx_dma_init(&escbusTx);
#endif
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

    /* REN = 1：允许接收。UART1_Init 里 SCON = 0xD0 已含 REN，这里再置一次
     * 是为了在 ESC_BUS_ENABLED 打开但 UART1_Init 的帧格式被改动后仍然明确。 */
    REN = 1;

    /* 清掉可能残留的接收标志，否则第一次 poll 会立刻读到垃圾。 */
    RI = 0;
#if ESC_BUS_EXTERNAL_RX
    escbusAppReady = 1u;
    escbusUartRxStart();
#endif
}

/* --------------------------------------------------------------------------
 * 失联处理
 *
 * 与既有 signaltimeout 的行为保持一致（main.c:2101 起）：超时关输出、
 * 停换相、要求重新解锁。**不复位**——NVIC_SystemReset 在 AI8051U 上是
 * while(1)（targets.h），复位会永久停在原地，飞控看到的 TEL 就断了。
 *
 * 注意：绝不能在 CTRL 收帧路径里直接调用 ENABLE_COM_TIMER_INT()（ET0 = 1）。
 * AM32 的 TMR0 是单次过零延时定时器，PeriodElapsedCallback() 换相后关 ET0，
 * 但硬件计数器仍自由溢出（TF0=1）；每 1 ms 强行置 ET0=1 会触发无过零盲换相，
 * 导致电机全油门原地剧烈抖动。ET0 只能由 SET_AND_ENABLE_COM_INT() 开启。
 * -------------------------------------------------------------------------- */
static void escbusAppStop(void)
{
    /* Mask the interrupt that can re-arm the commutation timer first. */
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
#if DIRECT_APP_RELEASE_DEFAULTS
    stepper_sine = 0;
    prop_brake_active = 0;
    last_duty_cycle = 0;
    use_current_limit_adjust = 2000;
    currentPid.integral = 0;
    currentPid.last_error = 0;
#endif
}

static void escbusAppEnterTimeout(void)
{
    escbusTimeouts++;
    escbusLinkAlive = 0u;
    escbusHaveCtrl = 0u;
    escbusAppStop();
    /* Bus mode excludes the legacy main-loop pseudo-reset path. */
    signaltimeout = ESC_BUS_TIMEOUT_TICKS;
}

#if DIRECT_APP_RELEASE_DEFAULTS
void escbusAppInhibitOutput(void)
{
    uint8_t timer_enabled = ET4;
    ET4 = 0;
    escbusAppStop();
    ET4 = timer_enabled;
}
#endif

#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
/*
 * 自有输入状态机（见 targets.h 的 ESC_BUS_OWN_MOTOR_SM）。
 *
 * 输入：motorSmArmCmd / motorSmTarget，由收帧路径每帧记下。
 * 输出：每 20 kHz tick 把 newinput/adjusted_input/input/armed/inputSet 钉成
 *       状态机判决的值，并按 5 kHz 调一次 setInput() 跑 AM32 的斜坡与
 *       duty_setpoint 计算。换相内核不参与。
 */
static int32_t motorSmStartThrottle(void)
{
    /* 反解 setInput() 里的 map(input, 47, 2047, minimum_duty_cycle, 2000)，
     * 把「占空比」量纲的 ESC_BUS_START_DUTY 换成 AM32 的 input 量纲。 */
    int32_t low = (int32_t)minimum_duty_cycle;

    if (ESC_BUS_START_DUTY <= low) {
        return 47;
    }
    if (ESC_BUS_START_DUTY >= 2000) {
        return 2047;
    }
    return 47 + ((int32_t)(ESC_BUS_START_DUTY - low) * 2000) / (2000 - low);
}

/*
 * 油门请求 -> 占空比。这段以前由 AM32 的 map(input, 47, 2047, minimum_duty_cycle,
 * 2000) 负责，总线直灌输入时它算出来的值不可靠（实测 request 223 只在少数帧
 * 得到 299，其余被按在 200）。本模块既然拥有输入层，就把这条换算也拿过来，
 * 只把「斜坡」和「保护」留给 AM32。
 */
static uint16_t motorSmThrottleToDuty(int16_t throttle)
{
    if (throttle < 47) {
        return 0u;
    }
    if (throttle > 2047) {
        throttle = 2047;
    }
    return (uint16_t)(200L + ((int32_t)(throttle - 47) * 1800L) / 2000L);
}

static void motorSmPublish(int16_t value)
{
    /*
     * 起转段用 ESC_BUS_START_DUTY，闭环后按油门线性映射。这个值必须真的算出
     * 来：tick 末尾的 escbusAppMotorPostTick() 会用它覆盖 duty_cycle /
     * last_duty_cycle，motorSmDuty 若恒为 0，那个 hook 就会每 tick 把占空比
     * 写回 0（实测 duty 卡在 2-4，正是这个原因）。
     */
    const uint16_t want = (value < 47)
                          ? 0u
                          : ((motorSmState == MOTORSM_RUN)
                             ? motorSmThrottleToDuty(value)
                             : (uint16_t)ESC_BUS_START_DUTY);

    if (want > motorSmDuty) {
        motorSmDuty = (uint16_t)(((want - motorSmDuty) > ESC_BUS_DUTY_SLEW)
                                 ? (motorSmDuty + ESC_BUS_DUTY_SLEW) : want);
    } else if (want < motorSmDuty) {
        motorSmDuty = (uint16_t)(((motorSmDuty - want) > ESC_BUS_DUTY_SLEW)
                                 ? (motorSmDuty - ESC_BUS_DUTY_SLEW) : want);
    }

    motorSmPublished = value;
    newinput = value;
    adjusted_input = value;
    input = value;
    inputSet = 1;
    signaltimeout = 0;
    armed = 1;
    /* 只写 setpoint，斜坡仍由 AM32 负责。r9 试过连 duty_cycle/last_duty_cycle
     * 一起持有，结果和 AM32 的失步分支互抢，实测 duty 在 2 与 300 之间跳、
     * 电机完全不转，退回这一版。 */
    /*
     * 到这里为止与 bench_run 的做法完全一致：只钉输入变量，占空比与斜坡交给
     * AM32 的 setInput()。之前本模块自己持有 duty_cycle/last_duty_cycle，
     * 走的是另一条路径（而且总线 25 % 只映射到 newinput=243 -> duty 223，
     * 正好落在「必抖」的 11 % 边缘；bench_run 的 newinput=319 才给出 298）。
     * 这里只保留一个硬上限，避免本模块算错时把占空比放大。
     */
    duty_cycle_setpoint = (int32_t)motorSmDuty;
    last_duty_cycle = motorSmDuty;
    if (duty_cycle_setpoint > (int32_t)ESC_BUS_DUTY_CEILING) {
        duty_cycle_setpoint = (int32_t)ESC_BUS_DUTY_CEILING;
    }
    /* bench_run 同样清零这两个计数，避免 AM32 的解锁计数残留。 */
    zero_input_count = 0;
    armed_timeout_count = 0;
    motorSmHalted = 0u;
}

static void motorSmHalt(void)
{
    /* escbusAppStop() 会重写 PWM 寄存器，每 tick 重复调没必要。 */
    if (motorSmHalted) {
        return;
    }
    escbusAppStop();
    motorSmDuty = 0u;
    motorSmHalted = 1u;
}

/*
 * tick 末尾的二次确认：AM32 的失步分支（tenKhzRoutine 后半段的 1 kHz 块）
 * 会在每次失步时把 running 清零、把 last_duty_cycle 打回 min_startup_duty，
 * 于是 input.c 的启动分支每 tick 重新把 duty 钉在 min_startup_duty(200)，
 * 实测 setpoint 759 时 duty 仍是 200，电机永远停在「10% 必抖」区间。
 *
 * 这一段在失步判断之后执行，把本模块算出的占空比重新写回去。只写值，
 * 不碰 running/armed/换相，AM32 的保护判断仍然照原样跑。
 */
void escbusAppMotorPostTick(void)
{
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
    if (motorSmHalted || motorSmState < MOTORSM_START) {
        return;
    }
    if (duty_cycle_setpoint < (int32_t)motorSmDuty) {
        return;                       /* AM32 主动降档，尊重它 */
    }
    duty_cycle = (int32_t)motorSmDuty;
    last_duty_cycle = motorSmDuty;
#endif
}

void escbusAppMotorTick(void)
{
    const uint16_t arm_ticks =
        (uint16_t)(((uint32_t)ESC_BUS_ARM_ZERO_MS * (uint32_t)LOOP_FREQUENCY_HZ) / 1000u);
    const uint16_t settle_ticks =
        (uint16_t)(((uint32_t)ESC_BUS_START_SETTLE_MS * (uint32_t)LOOP_FREQUENCY_HZ) / 1000u);
    int16_t publish;

    /*
     * 0. 钳位接管：AM32 在总线直灌输入的路径下没有任何一处会抬这三道限幅
     * （实测 startup_max_duty_cycle=376、duty_cycle_maximum=1000、
     * minimum_duty_cycle=135），起转段于是被按在 10%。输入层是本工程里唯一
     * 确定每 tick 都会执行的路径，由它保证上限；低速限幅按上游对 KV<300 的
     * 同一判据直接关掉（直灌输入没有 PWM 捕获帧来驱动那套渐变）。
     */
    low_rpm_throttle_limit = 0;
    if (startup_max_duty_cycle < (int32_t)ESC_BUS_DUTY_CEILING) {
        startup_max_duty_cycle = (int32_t)ESC_BUS_DUTY_CEILING;
    }

    /* 1. 硬停：失联或低压。堵转另走锁存，需要 ARM=0 才能清。 */
    if (escbusLinkAlive == 0u || LOW_VOLTAGE_CUTOFF) {
        motorSmState = MOTORSM_IDLE;
        motorSmZeroTicks = 0u;
        motorSmSettleTicks = 0u;
        motorSmHalt();
        return;
    }
    if (escbusStallLatched) {
        motorSmState = MOTORSM_FAULT;
        motorSmSettleTicks = 0u;
    }

    /* 2. 没有解锁意图：回到 IDLE，故障锁存同时清掉。 */
    if (motorSmArmCmd == 0u) {
        escbusStallLatched = 0u;
        motorSmState = MOTORSM_IDLE;
        motorSmZeroTicks = 0u;
        motorSmSettleTicks = 0u;
        motorSmHalt();
        return;
    }

    if (motorSmState == MOTORSM_FAULT) {
        motorSmHalt();
        return;
    }

    /* 3. 状态推进 */
    switch (motorSmState) {
    case MOTORSM_IDLE:
        /* 先停：escbusAppStop() 会取消解锁音，不能盖掉刚起的音。 */
        motorSmHalt();
        /* 零油门握手只是「上电后第一次解锁」的安全措施；飞控的测试窗一开
         * 就带着油门请求，若坚持先零油门 800 ms，状态机永远出不了 IDLE
         * （实测：ARM=1、throttle=64 到了电调，flags 仍是 IDLE+halted）。
         * 因此：有油门请求时直接认为握手满足，仍要求安全闸门放行。 */
        if (!directAppMotorEnablePermitted()) {
            motorSmZeroTicks = 0u;
        } else if (motorSmTarget >= 47) {
            motorSmZeroTicks = (uint16_t)((uint32_t)ESC_BUS_ARM_ZERO_MS *
                                          (uint32_t)LOOP_FREQUENCY_HZ / 1000u);
        } else if (motorSmZeroTicks < 0xFFFFu) {
            motorSmZeroTicks++;
        } else {
            motorSmZeroTicks = motorSmZeroTicks;
        }
        if (motorSmZeroTicks >= arm_ticks) {
            motorSmState = MOTORSM_ARMED;
            motorSmSettleTicks = 0u;
            if (eepromBuffer.eeppack.beep_volume != 0u) {
                escbusAppArmingToneStart();
            }
        }
        return;
    case MOTORSM_ARMED:
        if (motorSmTarget < 47) {
            /* 解锁后零油门：保持 armed，油门发 0，让解锁音跑完。 */
            newinput = 0;
            adjusted_input = 0;
            input = 0;
            inputSet = 1;
            signaltimeout = 0;
            armed = 1;
            duty_cycle_setpoint = 0;
            motorSmHalted = 0u;
            return;
        }
        escbusAppArmingToneCancel();
        motorSmState = MOTORSM_START;
        motorSmSettleTicks = 0u;
        /* 照 input.c 启动分支的做法给斜坡一个起点，否则 duty_cycle 会停在
         * 上一次停机留下的 0 附近，每 tick 只被斜坡推 +2。 */
        last_duty_cycle = min_startup_duty;
        duty_cycle = min_startup_duty;
        break;
    case MOTORSM_START:
        /* 闭环判据与 bench_run 一致：离开轮询路径且过零计数已过 30。 */
        if (running && !old_routine && zero_crosses > 30u) {
            if (motorSmSettleTicks < 0xFFFFu) {
                motorSmSettleTicks++;
            }
        } else {
            motorSmSettleTicks = 0u;
        }
        if (motorSmSettleTicks >= settle_ticks) {
            motorSmState = MOTORSM_RUN;
        }
        break;
    case MOTORSM_RUN:
        /* 退回轮询路径（失步重试）就回到起转段，避免大占空比压在堵转上。 */
        if (!running || old_routine) {
            motorSmState = MOTORSM_START;
            motorSmSettleTicks = 0u;
        }
        break;
    default:
        motorSmState = MOTORSM_IDLE;
        motorSmHalt();
        return;
    }

    /* 4. 发布：起转段用实测能起转的占空比，闭环稳定后再给目标。 */
    if (motorSmTarget < 47) {
        /* 油门收回：回到 ARMED，占空比随之降到 0。以前这里只发 0 油门、
         * 却仍让占空比滑向起转值，等于「零油门带 30% 占空比」。 */
        motorSmState = MOTORSM_ARMED;
        motorSmSettleTicks = 0u;
        motorSmPublish(0);
        return;
    }
    /* bench_run 在起转段直接发布目标值；以前这里发 startThrottle()（223），
     * 经 AM32 的 map() 只得到 duty 203，比台架镜像低 95 个单位。 */
    publish = motorSmTarget;
    motorSmPublish(publish);

    /* 5. 跑 AM32 的入口（斜坡与 duty_setpoint 计算）。
     *
     * 2 kHz，不是每 tick：setInput() 是上游 807 行的大函数，bench_run 里
     * 明确写着「不能放进 20 kHz 环的 50 us 预算」。第一版按 5 kHz 调它，
     * 结果 tick 超预算把主循环饿死，UART 环形缓冲溢出 → 帧丢失 → 链路超时
     * 反复触发，表现为「反复解锁、解锁音被打断、遥测与参数通道一起静默」。 */
    motorSmDivider++;
    if (motorSmDivider >= 10u) {
        motorSmDivider = 0u;
        setInput();
        /* setInput() 会把 adjusted_input 按它自己的逻辑重算；本模块拥有这几个
         * 变量，所以发布值必须在它之后重新钉一次。 */
        motorSmPublish(publish);
    }
}
#endif /* ESC_BUS_OWN_MOTOR_SM */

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
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
    motorSmThrottleByte = throttle;
    motorSmArmCmdSeen = armed_cmd;
#endif

#if ESC_BUS_BENCH_PIN
    /* 诊断镜像：链路/遥测照常，但油门与解锁由 bench_run 的固定钉值负责，
     * 这里绝不覆盖，否则两套写入又互相抢。 */
    (void)armed_cmd;
    (void)brake;
    (void)throttle;
    return;
#endif

#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
    motorSmApplyCtrlRan = 1u;
    /* 自有输入状态机：收帧路径只记录意图，不碰 armed / newinput / setInput()。
     * 安全语义全部集中在 escbusAppMotorTick() 一处，避免两条路径互相拔河。 */
    motorSmArmCmd = (armed_cmd != 0u && brake == 0u) ? 1u : 0u;
    if (brake != 0u) {
        motorSmTarget = 0;
    } else {
        motorSmTarget = throttle == 0u ? 0 :
            (int16_t)(47u + ((uint32_t)throttle * 2000u) / 255u);
    }
    if (armed_cmd == 0u) {
        escbusStallLatched = 0u;
        bemf_timeout_happened = 0;
    }
    return;
#endif

    /* 解锁意图。注意：ARM=1 只表示“允许解锁”，真正的 armed 仍由既有的
     * 握手（零油门持续 1 秒 + directAppMotorEnablePermitted）决定。
     * 这里只在 ARM=0 时强制收回，绝不主动置 armed=1——那条路径必须经过
     * direct_app.c 的安全闸门。 */
#if DIRECT_APP_RELEASE_DEFAULTS
    if (armed_cmd == 0u) {
        escbusStallLatched = 0u;
        bemf_timeout_happened = 0;
    } else if (armed && eepromBuffer.eeppack.stuck_rotor_protection &&
               bemf_timeout_happened > bemf_timeout) {
        escbusStallLatched = 1u;
    }
    if (armed_cmd == 0u || LOW_VOLTAGE_CUTOFF || escbusStallLatched) {
#else
    if (armed_cmd == 0u) {
#endif
#if ESC_BUS_EXTERNAL_RX
        escbusAppStop();
#else
        armed = 0;
        inputSet = 0;
        newinput = 0;
        adjusted_input = 0;
#endif
        signaltimeout = 0;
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

    /* 反转。既有的 setInput() 通过 forward 变量处理方向，这里只记录意图，
     * 真正的换相方向由 setInput() 的 bi_direction 分支决定。 */

    /* 信号超时计数清零：链路活着，不该被 PWM 捕获的超时逻辑误判。 */
    signaltimeout = 0;

    /* inputSet 表示“已确定输入类型”。收到合法 CTRL 就说明是 SERIAL_IN。 */
    inputSet = 1;
#if ESC_BUS_EXTERNAL_RX
    if (newinput != 0) {
        escbusAppArmingToneCancel();
    }
    if (!escbusTone.stage) {
        setInput();
    }
    if (!armed) {
#if DIRECT_APP_RELEASE_DEFAULTS
        if (throttle == 0u && newinput == 0) {
#else
        if (newinput == 0) {
#endif
            if (zero_input_count < 65535u) {
                zero_input_count++;
            }
        } else {
            zero_input_count = armed_timeout_count = 0;
        }
    }
#endif
}

/* --------------------------------------------------------------------------
 * 处理一帧 CTRL
 * -------------------------------------------------------------------------- */
#if !ESC_BUS_COMPACT_CTRL
static void escbusAppHandleCtrl(const escbus_frame_t *frame)
{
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
 * 两条接收路径共用同一个快照构造：TEL 是否发出去由 CTRL.poll 在运行时
 * 决定（飞控按需打开），不再由构建期裁剪，所以镜像功能是完整的。
 *
 * 未标定的量：MILLIVOLT_PER_AMP / CURRENT_OFFSET 都未实测
 * （firmware/DirectApp/README.md §6 B4），所以 current 只能当参考。
 * 但协议不负责标定，把原值发出去比不发有用。
 * -------------------------------------------------------------------------- */
#if ESC_BUS_TEL
static void escbusAppBuildTel(escbus_tel_t *tel)
{
    uint16_t status = 0u;

    /* 位图。与文档 §4.3 的表一一对应。 */
    if (degrees_celsius > eepromBuffer.eeppack.limits.temperature) {
        status |= ESCBUS_ST_OVER_TEMP;
    }
    if (LOW_VOLTAGE_CUTOFF) {
        status |= ESCBUS_ST_LOW_VOLTAGE;
    }
#if DIRECT_APP_RELEASE_DEFAULTS
    if (escbusStallLatched) {
#else
    if (bemf_timeout_happened > bemf_timeout) {
#endif
        status |= ESCBUS_ST_STALL;
    }
    if (desync_check) {
        status |= ESCBUS_ST_DESYNC;
    }
    if (use_current_limit && actual_current > (int32_t)eepromBuffer.eeppack.limits.current *
#if DIRECT_APP_RELEASE_DEFAULTS
        100
#else
        200
#endif
        ) {
        status |= ESCBUS_ST_OVERCURRENT;
    }
    if (direct_app_nfault_asserted) {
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
    if (stepper_sine) {
        tel->erpm = e_rpm;
    } else {
        /* eRPM/10 to the protocol's eRPM/100 is a division. This read *10 for
         * months: at 20 % throttle the field saturated at 65535 (a uint16) and
         * the flight controller reported 936000 rpm for a motor turning about
         * 9000, so every point above a few thousand rpm was unusable. */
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

    /* Self-identify in the reserved status bits (see ESC_BUS_FINGERPRINT). */
    tel->status |= (uint16_t)(((ESC_BUS_FINGERPRINT / 100u) & 0x7Fu) << 9);

    tel->last_seq = escbusLastSeq;

#if ESC_BUS_TEL_DIAG
    /*
     * 诊断镜像：把 AM32 的内部状态塞进载荷（字段含义见 targets.h 的
     * ESC_BUS_TEL_DIAG）。这些值不是工程单位：飞控会把 input 当电流、
     * setpoint 当电压显示，读数据的人必须知道自己在读什么。
     *
     * 位图放进 temp 字段是因为 MAVLink 的 ESC_TELEMETRY 会把它原样带回来
     * （temperature_cdeg = 值 * 100），而 status 在本工程里根本传不到飞控。
     */
    tel->temp = (int8_t)(uint8_t)((armed ? 0x01u : 0u) |
                                  (running ? 0x02u : 0u) |
                                  (old_routine ? 0x04u : 0u) |
                                  (desync_check ? 0x08u : 0u) |
                                  (low_rpm_throttle_limit ? 0x20u : 0u) |
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
                                  (motorSmApplyCtrlRan ? 0x40u : 0u) |
                                  (motorSmHalted ? 0x80u : 0u));
#else
                                  0u);
#endif
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
    /* current = 状态机状态 + 发布值，voltage = setpoint，rpm = duty 与 zc 交替。
     * 这一组是「谁在写 newinput」这个问题的直接答案。 */
    tel->current = (uint16_t)((uint16_t)motorSmState * 1000u +
                              (uint16_t)(motorSmPublished < 0 ? 0 : motorSmPublished));
#else
    tel->current = (uint16_t)(input < 0 ? 0 : input);
#endif
    tel->voltage = (uint16_t)(duty_cycle_setpoint < 0 ? 0 :
                              (duty_cycle_setpoint > 2000 ? 2000 : duty_cycle_setpoint));
#if ESC_BUS_OWN_MOTOR_SM && DIRECT_APP_RELEASE_DEFAULTS
    /*
     * 无歧义映射（每个字段只有一个含义）：
     *   state    : 状态机
     *   erpm     : 真实 erpm/100
     *   current  : 状态机状态 × 1000 + 发布的油门
     *   voltage  : duty_cycle（实际输出的占空比，0..2000）
     *   temp     : 位图 armed|running<<1|old_routine<<2|desync<<3|applyCtrl<<6|halted<<7
     *   duty     : duty_cycle 压缩到 0..255
     *   consumed : zero_crosses
     */
    tel->erpm = (uint16_t)(e_rpm / 10u);
    tel->current = (uint16_t)((uint16_t)motorSmState * 1000u +
                              (uint16_t)(motorSmPublished < 0 ? 0 : motorSmPublished));
    tel->voltage = (uint16_t)(duty_cycle < 0 ? 0 :
                              (duty_cycle > 2000 ? 2000 : duty_cycle));
    {
        /* 四帧一轮，确认「桥臂到底有没有被使能」：
         *   zc / PWMA_ENO / PWMA->BKR(MOE) / CMPCR1(比较器使能)
         * PWM 释放门在 directAppReleasePwm()，没过则 ENO/MOE 全是 0，
         * 那种情况下 duty 再怎么变电机都不会转。 */
        static uint8_t diagPhase;
        /* 过零检测链路的四个内部量轮转上报：
         *   zero_crosses          累计过零次数（不涨 = 一次都没检出）
         *   commutation_interval  换相间隔（0.5 us 单位；很大 = 还在开环踢）
         *   bemfcounter           20 kHz 采样下连续同极性的计数
         *   min_bemf_counts_up    判定过零所需的阈值 */
        {
            register PWM_TypeDef *pwm = PWMA_ADDRESS;

            switch (diagPhase) {
            case 0u: tel->consumed = (uint16_t)pwm->CR1; break;
            case 1u: tel->consumed = (uint16_t)pwm->BKR; break;
            case 2u: tel->consumed = zero_crosses; break;
            default: tel->consumed = (uint16_t)bemfcounter; break;
            }
            diagPhase = (uint8_t)((diagPhase + 1u) & 3u);
        }
    }
#endif
    return;
#endif

#if ESC_BUS_TEL_RAW_ADC >= 2
    /*
     * Buffer dump mode: the payload carries a sliding window of the ADC DMA
     * buffer plus the DMA's own completion counter, so the real layout can be
     * read out instead of assumed.  33 blocks of 8 bytes cover the 264 byte
     * buffer (2 channels x 132).
     *
     *   status = byte offset   state = STA | (AMTH==0xFF ? 0x80 : 0)
     *   erpm   = DMA_ADC_DONE  (completed scan cycles)
     *   current/voltage/temp/duty/consumed = the 8 buffer bytes at that offset
     */
    {
        static uint8_t dump_block;
        const uint16_t offset = (uint16_t)((dump_block % 33u) * 8u);
        /* Index the uint16_t array rather than casting a pointer to it: the
         * buffer lives in xdata and a byte pointer would drag the memory space
         * into the question.  Offsets are multiples of eight, so this is
         * aligned and byte order inside each word is the storage order. */
        const uint16_t word = (uint16_t)(offset >> 1);
        const uint16_t w0 = adc_dma_buffer[word];
        const uint16_t w1 = adc_dma_buffer[word + 1u];
        const uint16_t w2 = adc_dma_buffer[word + 2u];
        const uint16_t w3 = adc_dma_buffer[word + 3u];

        dump_block++;
        tel->status = offset;
        tel->state = (uint8_t)((DMA_ADC_STA & 0x0Fu) | (DMA_ADC_AMTH == 0xFFu ? 0x80u : 0u));
        tel->erpm = (uint16_t)(((uint16_t)DMA_ADC_DONEH << 8) | (uint16_t)DMA_ADC_DONE);
        tel->current = w0;
        tel->voltage = w1;
        tel->temp = (int8_t)(uint8_t)(w2 & 0xFFu);
        tel->duty = (uint8_t)(w2 >> 8);
        tel->consumed = w3;
        /* Self-identify in the reserved status bits (see ESC_BUS_FINGERPRINT). */
    tel->status |= (uint16_t)(((ESC_BUS_FINGERPRINT / 100u) & 0x7Fu) << 9);

    tel->last_seq = escbusLastSeq;
        return;
    }
#elif ESC_BUS_TEL_RAW_ADC
    /*
     * Context comparison: the value the main-loop sampler derived, next to a
     * fresh conversion taken here in the telemetry builder. If the two disagree
     * for the same pin, the sampling context is the fault, not the pin.
     *
     *   status  = ADC_raw_volts        (production sampler)
     *   state   = ADC_timeouts
     *   erpm    = ADC_readChannel(VBUS) now
     *   current = adc_callback_runs
     *   voltage = battery_voltage      (main.c derivation)
     *   temp    = ADC_CONTR | duty = PROCESS_ADC_FLAG
     *   consumed= ADC_readChannel(CURRENT) now
     */
    tel->status = ADC_raw_volts;
    tel->state = ADC_timeouts;
    tel->erpm = ADC_readChannel(ADC_VBUS_CHANNEL_NUM);
    tel->current = adc_callback_runs;
    tel->voltage = battery_voltage;
    tel->temp = (int8_t)ADC_CONTR;
    tel->duty = PROCESS_ADC_FLAG;
    tel->consumed = ADC_readChannel(ADC_CURRENT_CHANNEL_NUM);
#endif
}
#endif

/* --------------------------------------------------------------------------
 * 主环 tick
 * -------------------------------------------------------------------------- */
void escbusAppTick(void)
{
#if ESC_BUS_TEL
    /* TEL 由 UR1T_DMA 整帧移出（484 us，CPU 零参与）；这里只收尾，
     * 并给没跑起来的传输计时。两条接收路径共用这一处。 */
    (void)escbus_tx_service(&escbusTx);
#endif
#if !ESC_BUS_EXTERNAL_RX
    escbus_frame_t frame;
    escbus_tel_t tel;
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
                    escbus_tx_busy(&escbusTx) == 0u && escbusAppTelAllowed()) {
                    escbusAppBuildTel(&tel);
                    if (escbus_build_tel(&escbusTx, &tel, escbusAppAddress(),
                                         escbusLastSeq) != 0u) {
                        (void)escbus_tx_start(&escbusTx);
                    }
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
#endif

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
#if DIRECT_APP_RELEASE_DEFAULTS
static void escbusAppHandleParam(const escbus_frame_t *frame)
{
    uint8_t *payload;
    uint16_t value;
    uint16_t crc;

    if (frame->src != ESCBUS_ADDR_FC || frame->dst != escbusAppAddress() ||
        frame->len != 5u || frame->payload[2] != 0u || escbus_tx_busy(&escbusTx)) {
        return;
    }
    value = (uint16_t)((uint16_t)frame->payload[3] | ((uint16_t)frame->payload[4] << 8));
    payload = &escbusTx.buf[ESCBUS_HEADER_LEN];
    payload[0] = frame->payload[0];
    payload[1] = frame->payload[1];
    payload[2] = directAppReleaseParam(payload[0], payload[1], &value);
    payload[3] = (uint8_t)value;
    payload[4] = (uint8_t)(value >> 8);
    payload[5] = 0u;
    escbusTx.buf[0] = ESCBUS_SYNC0;
    escbusTx.buf[1] = ESCBUS_SYNC1;
    escbusTx.buf[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT) | ESCBUS_TYPE_PARAM_RSP);
    escbusTx.buf[3] = (uint8_t)(escbusAppAddress() << 4);
    escbusTx.buf[4] = frame->seq;
    escbusTx.buf[5] = 6u;
    crc = escbus_crc16(&escbusTx.buf[2], 10u);
    escbusTx.buf[12] = (uint8_t)(crc >> 8);
    escbusTx.buf[13] = (uint8_t)crc;
    escbusTx.len = 14u;
    escbusTx.active = 1u;
    (void)escbus_tx_start(&escbusTx);
}
#endif

/* UART ISR only enqueues bytes. Parse at most eight in foreground. */
void escbusAppProcess(void)
{
#if !ESC_BUS_COMPACT_CTRL
    escbus_frame_t frame;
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
    escbus_foreground_passes++;
    if (escbusUartRxOverflow()) {
        escbus_rx_overflows++;
#if ESC_BUS_COMPACT_CTRL
        escbus_compact_rx_reset(&escbusCompactRx);
#else
    escbus_rx_reset(&escbusRx);
#endif
        return;
    }
    for (budget = 0u; budget < ESCBUS_POLL_BUDGET; budget++) {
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
        if (escbus_feed(&escbusRx, byte, &frame, escbusAppAddress()) != ESCBUS_OK) {
            continue;
        }
#if DIRECT_APP_RELEASE_DEFAULTS
        if (frame.type == ESCBUS_TYPE_PARAM_REQ) {
            escbusAppHandleParam(&frame);
            continue;
        }
        if (frame.src != ESCBUS_ADDR_FC) {
            continue;
        }
#endif
        if (frame.type == ESCBUS_TYPE_CTRL) {
            /* Exclude the 20 kHz arming/timeout task while changing its
             * shared values. UART RX interrupts remain enabled. */
            timer_enabled = ET4;
            ET4 = 0;
            escbusAppHandleCtrl(&frame);
            ET4 = timer_enabled;
#if ESC_BUS_TEL
            /* 被 poll 选中且上一帧 TEL 已发完才回：与内部接收路径同一条件。
             * 帧装好后立即交给 DMA，一帧 484 us。 */
            if (escbusCtrl.poll == escbusAppAddress() &&
                escbus_tx_busy(&escbusTx) == 0u && escbusAppTelAllowed()) {
                escbus_tel_t tel;
                escbusAppBuildTel(&tel);
                if (escbus_build_tel(&escbusTx, &tel, escbusAppAddress(),
                                     escbusLastSeq) != 0u) {
                    (void)escbus_tx_start(&escbusTx);
                }
            }
#endif
        }
#endif /* ESC_BUS_COMPACT_CTRL */
    }
}
#endif

/* --------------------------------------------------------------------------
 * 查询
 * -------------------------------------------------------------------------- */
uint8_t escbusAppAddress(void){
#if DIRECT_APP_RELEASE_DEFAULTS
    return escbusNodeAddress;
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
