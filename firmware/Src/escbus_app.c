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
    escbusNodeAddress = eepromBuffer.buffer[RELEASE_ADDRESS_OFFSET];
#endif
#if ESC_BUS_STARTUP_DUTY_CAP
    {
        /* Defined in eeprom.c as int32_t; raised here because a bus-armed bench
         * never reaches directAppBenchArm(), which is where the bench build
         * normally lifts it. */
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
 * -------------------------------------------------------------------------- */
#if DIRECT_APP_RELEASE_DEFAULTS
static void escbusAppResumeCommutationForInput(void)
{
    if (armed && newinput != 0 && directAppMotorEnablePermitted()) {
        ENABLE_COM_TIMER_INT();
    }
}
#endif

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
#if DIRECT_APP_RELEASE_DEFAULTS
        escbusAppResumeCommutationForInput();
#endif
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
                    escbus_tx_busy(&escbusTx) == 0u) {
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
    #if ESC_BUS_STARTUP_DUTY_CAP
    {
        /* Defined in eeprom.c as int32_t; raised here because a bus-armed bench
         * never reaches directAppBenchArm(), which is where the bench build
         * normally lifts it. */
        extern int32_t startup_max_duty_cycle;

        if (startup_max_duty_cycle < ESC_BUS_STARTUP_DUTY_CAP) {
            startup_max_duty_cycle = ESC_BUS_STARTUP_DUTY_CAP;
        }
    }
#endif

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
                escbus_tx_busy(&escbusTx) == 0u) {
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
