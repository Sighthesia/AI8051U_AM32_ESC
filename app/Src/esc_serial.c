#include "targets.h"
#if !ESC_MINIMAL_ENGINE
#include "esc_serial.h"
#include "common.h"
#include "functions.h"
#include "signal.h"
#include "targets.h"
#include "uart.h"
#include "peripherals.h"
#include <stdio.h>
#include <string.h>

#define ESC_SERIAL_LINE_MAX 64U

static uint8_t throttle_frame[ESC_SERIAL_THROTTLE_LEN];
static uint8_t throttle_pos=0U;
static uint8_t last_counter=0U;
static uint8_t counter_valid=0U;
static uint8_t line_buf[ESC_SERIAL_LINE_MAX];
static uint8_t line_len=0U;
static uint8_t line_overflow=0U;
static uint8_t overflow_abort=0U;
static volatile uint8_t stop_latched=0U;
volatile uint16_t esc_serial_frames_ok=0U;
volatile uint16_t esc_serial_frames_bad=0U;

typedef enum { CMD_NONE, CMD_STOP, CMD_RESUME, CMD_PING, CMD_STATUS, CMD_REPORT, CMD_HELP } command_kind_t;
typedef struct {
    command_kind_t kind;
    uint8_t reply;
    uint8_t armed_snapshot;
    uint8_t running_snapshot;
    uint8_t fault_snapshot;
    uint16_t input_snapshot;
    uint16_t voltage_snapshot;
} command_result_t;

static bit commitCommand(command_kind_t kind, uint8_t targeted, uint8_t address,
                         command_result_t *result);

/* Commands are self-delimiting: execute as soon as the complete command text
 * is present. CR/LF remains compatibility noise, not the command terminator. */
static bit commandBufferIsComplete(void)
{
    uint8_t i=0U;
    uint8_t targeted=0U;
    char *command=(char *)line_buf;

    if(command[0]=='@') {
        i=1U;
        if(command[i]>='1' && command[i]<='6') {
            targeted=1U;
            i++;
        } else if(command[i]=='0' || command[i]=='*') i++;
        else return 0;
        if(command[i]!=' ') return 0;
        i++;
        command+=i;
    }
    if(strcmp(command,"stop")==0) return 1;
    if(!targeted) return 0;
    if(strcmp(command,"resume")==0 || strcmp(command,"ping")==0 ||
       strcmp(command,"status")==0 || strcmp(command,"report")==0 ||
       strcmp(command,"?")==0) return 1;
#if ESC_POWER_BRINGUP_ENABLE
    if(strcmp(command,"alloff")==0 || strcmp(command,"pwm off")==0 ||
       strcmp(command,"gate off")==0 || strcmp(command,"gate on")==0 ||
       strcmp(command,"pwm test 5")==0 || strcmp(command,"cmp on")==0 ||
       strcmp(command,"cmp off")==0) return 1;
    if(command[0]=='s' && command[1]=='t' && command[2]=='e' &&
       command[3]=='p' && command[4]==' ' && command[5]>='1' &&
       command[5]<='6' && command[6]==0) return 1;
    /* Parameterised bench commands are **fixed width**, not free form.
     * The console has no CR/LF terminator (see the note above this function),
     * so a variable-length decimal tail cannot be told apart from a longer
     * one -- "drag 5 20 6" is a prefix of "drag 5 20 60".  Pinning the exact
     * line length makes the command self-delimiting again, and because a real
     * byte is never 0 the `==0` length probe can never be satisfied by stale
     * bytes left over from a previous, longer line.
     *     drag <d> <ss> <nn>   12 chars: duty 1..9 %, 01..50 ms/step, 01..60 steps
     *     bemf <sss> <p>       10 chars: 001..500 ms window, phase 0..2 (A/B/C) */
    if(command[12]==0 && command[4]==' ' && command[6]==' ' &&
       command[9]==' ' && command[5]>='1' && command[5]<='9' &&
       command[7]>='0' && command[7]<='9' && command[8]>='0' &&
       command[8]<='9' && command[10]>='0' && command[10]<='9' &&
       command[11]>='0' && command[11]<='9' &&
        command[0]=='d' && command[1]=='r' && command[2]=='a' &&
        command[3]=='g') return 1;
    if(command[16]==0 && command[10]==' ' && command[13]==' ' &&
       command[9]>='1' && command[9]<='9' &&
       command[11]>='0' && command[11]<='9' && command[12]>='0' &&
       command[12]<='9' && command[14]>='0' && command[14]<='9' &&
       command[15]>='0' && command[15]<='9' &&
       command[0]=='o' && command[1]=='p' && command[2]=='e' &&
       command[3]=='n' && command[4]=='l' && command[5]=='o' &&
       command[6]=='o' && command[7]=='p') return 1;
    if(command[10]==0 && command[4]==' ' && command[8]==' ' &&
       command[5]>='0' && command[5]<='9' && command[6]>='0' &&
       command[6]<='9' && command[7]>='0' && command[7]<='9' &&
       command[9]>='0' && command[9]<='2' &&
       command[0]=='b' && command[1]=='e' && command[2]=='m' &&
       command[3]=='f') return 1;
#endif
    return 0;
}

static uint8_t counterIsForward(uint8_t counter)
{
    uint8_t delta=(uint8_t)(counter-last_counter);
    return (uint8_t)(delta!=0U && delta<128U);
}

static void finishThrottleFrame(void)
{
    uint8_t irq_state;
    uint16_t input_us;
    /* ⚠ 9 字节广播帧，逐字节定义见设计书 §6.2（与 AGENTS.md「串口油门」一致）：
     *   [0]    = 0x0F 固定帧头
     *   [1..4] = erpm[0..3]，四个电机槽位，各节点取自己那一格
     *   [5]    = throttle，0..255 → 1000..2000 µs（**共享**，不是每节点一份）
     *   [6]    = counter
     *   [7]    = throttle ^ counter（字段校验）
     *   [8]    = CRC8，覆盖 [0..7]
     * 2026-10-14 修正：原实现按 11 字节、6 个"每节点油门槽"解析，并把油门读成
     * `throttle_frame[ESC_NODE_ADDRESS-1]` —— 对 node 1 即 frame[0] = 帧头 0x0F
     * = 15，于是输入恒为 1058、`adjusted_input` 恒为约 151 ≠ 0，解锁门永远打不开，
     * 电机永远不起转（真实飞控发的 9 字节帧更是完全解析不了）。 */
    if(throttle_frame[8]!=
       get_crc8(throttle_frame,8U) ||
       throttle_frame[7]!=(uint8_t)(throttle_frame[5]^throttle_frame[6]) ||
       (counter_valid && !counterIsForward(throttle_frame[6]))) {
        esc_serial_frames_bad++;
        return;
    }
    /* eRPM 按节点取槽位；throttle 是共享字节。 */
    input_us=(uint16_t)(1000UL+
        ((uint32_t)throttle_frame[5]*1000UL)/255UL);
    ESC_IRQ_SAVE(irq_state);
    if(uartRxOverflowTake()) {
        throttle_pos=0U; line_len=0U; line_overflow=0U; line_buf[0]=0U; overflow_abort=1U;
        ESC_IRQ_RESTORE(irq_state);
        return;
    }
    if(stop_latched) {
        ESC_IRQ_RESTORE(irq_state);
        return;
    }
    e_rpm=throttle_frame[ESC_NODE_ADDRESS];
    signalSetInput(input_us);
    last_counter=throttle_frame[6];
    counter_valid=1U;
    esc_serial_frames_ok++;
    ESC_IRQ_RESTORE(irq_state);
}

void escSerialOnRxByte(uint8_t byte)
{
    if(throttle_pos!=0U) {
        throttle_frame[throttle_pos++]=byte;
        if(throttle_pos==ESC_SERIAL_THROTTLE_LEN) {
            finishThrottleFrame();
            throttle_pos=0U;
            line_len=0U;
            line_buf[0]=0U;
        }
        return;
    }
    if(byte==0x0FU) {
        throttle_frame[0]=byte;
        throttle_pos=1U;
        line_len=0U;
        line_overflow=0U;
        line_buf[0]=0U;
        return;
    }
    if(byte=='\r' || byte=='\n') {
        if(line_overflow!=2U) {
            line_len=0U;
            line_overflow=0U;
            line_buf[0]=0U;
        }
        return;
    }
    if(byte>=0x20U && byte<=0x7EU && !line_overflow) {
        if(byte=='@' && line_len!=0U) {
            line_len=0U;
            line_buf[0]=0U;
        }
        if(line_len<ESC_SERIAL_LINE_MAX-1U) {
            line_buf[line_len++]=byte;
            line_buf[line_len]=0U;
            if(commandBufferIsComplete()) {
                /* Command evaluation occurs in escSerialPoll(), not in the RX ISR. */
                line_overflow=2U;
            }
        } else {
            line_overflow=1U;
            line_len=0U;
            line_buf[0]=0U;
        }
    }
}

bit escSerialStopLatched(void) { return (bit)stop_latched; }

bit escSerialCommandIsForNode(uint8_t address)
{
    return (bit)(address==0U || address==0xFFU || address==ESC_NODE_ADDRESS);
}

void escSerialReply(const char *text)
{
#if ESC_DEBUG_UART_ENABLE
    while(*text) uartTxPush((uint8_t)*text++);
    uartTxPush('\r'); uartTxPush('\n');
    uartTxKick();
#else
    if(text) { }
#endif
}

static void processCommand(void)
{
    uint8_t address=0U;
    uint8_t targeted=0U;
    uint8_t broadcast=1U;
    uint8_t i=0U;
    command_kind_t kind=CMD_NONE;
    command_result_t result;
#if ESC_DEBUG_UART_ENABLE
    char *command=(char *)line_buf;
    char response[ESC_SERIAL_LINE_MAX];
#else
    char *command=(char *)line_buf;
#endif
    memset(&result,0,sizeof(result));
    if(command[0]=='@') {
        i=1U;
        if(command[i]>='1' && command[i]<='6') {
            address=(uint8_t)(command[i]-'0'); targeted=1U; broadcast=0U; i++;
        } else if(command[i]=='0') { address=0U; i++; }
        else if(command[i]=='*') { address=0xFFU; i++; }
        else return;
        if(command[i]!=' ') return;
        i++;
        command+=i;
    }
#if ESC_POWER_BRINGUP_ENABLE
    if(targeted && address==ESC_NODE_ADDRESS &&
       powerBringupHandleCommand(command,response)) {
        escSerialReply(response);
        return;
    }
#endif
    if(strcmp(command,"stop")==0) kind=CMD_STOP;
    else if(targeted && strcmp(command,"resume")==0) kind=CMD_RESUME;
    else if(targeted && strcmp(command,"ping")==0) kind=CMD_PING;
    else if(targeted && strcmp(command,"status")==0) kind=CMD_STATUS;
    else if(targeted && strcmp(command,"report")==0) kind=CMD_REPORT;
    else if(targeted && strcmp(command,"?")==0) kind=CMD_HELP;
    if(kind==CMD_NONE || (broadcast && kind!=CMD_STOP) ||
       (targeted && address!=ESC_NODE_ADDRESS)) return;
    if(!commitCommand(kind,targeted,address,&result)) return;
    if(result.kind==CMD_STOP) {
        escSerialStopMotor();
#if ESC_DEBUG_UART_ENABLE
        if(result.reply) {
            sprintf(response,"OK node=%u stop",(unsigned int)ESC_NODE_ADDRESS);
            escSerialReply(response);
        }
#endif
    } else if(result.kind==CMD_RESUME) {
#if ESC_DEBUG_UART_ENABLE
        sprintf(response,"OK node=%u resume",(unsigned int)ESC_NODE_ADDRESS);
        escSerialReply(response);
#endif
    } else if(result.kind==CMD_PING) {
#if ESC_DEBUG_UART_ENABLE
        sprintf(response,"PONG node=%u fw=2.21",(unsigned int)ESC_NODE_ADDRESS);
        escSerialReply(response);
#endif
    } else if(result.kind==CMD_STATUS) {
#if ESC_DEBUG_UART_ENABLE
        sprintf(response,"STATUS node=%u a=%u r=%u i=%u v=%u",
                (unsigned int)ESC_NODE_ADDRESS,(unsigned int)result.armed_snapshot,(unsigned int)result.running_snapshot,
                (unsigned int)result.input_snapshot,(unsigned int)result.voltage_snapshot);
        escSerialReply(response);
#endif
    } else if(result.kind==CMD_REPORT) {
#if ESC_DEBUG_UART_ENABLE
        sprintf(response,"REPORT node=%u clk=%uM nf=%u",(unsigned int)ESC_NODE_ADDRESS,
                (unsigned int)CPU_FREQUENCY_MHZ,(unsigned int)result.fault_snapshot);
        escSerialReply(response);
#endif
    } else if(result.kind==CMD_HELP) {
#if ESC_DEBUG_UART_ENABLE
        sprintf(response,"HELP node=%u ping status report stop ?",
                (unsigned int)ESC_NODE_ADDRESS);
        escSerialReply(response);
#endif
    }
}

static void resetParserAfterRxOverflow(void)
{
    throttle_pos=0U; line_len=0U; line_overflow=0U; line_buf[0]=0U;
    overflow_abort=0U;
    uartRxFlush();
}

static bit commitCommand(command_kind_t kind, uint8_t targeted, uint8_t address,
                         command_result_t *result)
{
    uint8_t irq_state;
    ESC_IRQ_SAVE(irq_state);
    if(uartRxOverflowTake()) {
        throttle_pos=0U; line_len=0U; line_overflow=0U; line_buf[0]=0U; overflow_abort=1U;
        ESC_IRQ_RESTORE(irq_state);
        return 0;
    }
    if(targeted && address!=ESC_NODE_ADDRESS) { ESC_IRQ_RESTORE(irq_state); return 0; }
    if(kind==CMD_RESUME) {
        if(!stop_latched || signalGetInput()!=0U) {
            ESC_IRQ_RESTORE(irq_state); return 0;
        }
        stop_latched=0U;
        counter_valid=0U;
    } else if(kind==CMD_STOP) {
        stop_latched=1U;
        signalSetInput(0U);
    }
    result->kind=kind;
    result->reply=(uint8_t)(targeted && kind!=CMD_NONE);
    if(kind==CMD_STATUS) {
        result->armed_snapshot=(uint8_t)armed;
        result->running_snapshot=(uint8_t)running;
        result->input_snapshot=signalGetInput();
        result->voltage_snapshot=battery_voltage;
    } else if(kind==CMD_REPORT) result->fault_snapshot=(uint8_t)driverFaultPresent();
    ESC_IRQ_RESTORE(irq_state);
    return 1;
}

void escSerialInit(void)
{
    throttle_pos=0U; counter_valid=0U; line_len=0U; line_buf[0]=0U;
    line_overflow=0U; stop_latched=0U;
    (void)uartRxOverflowTake();
}

void escSerialPoll(void)
{
    uint8_t byte;
    if(uartRxOverflowTake()) {
        resetParserAfterRxOverflow();
        return;
    }
    while(uartRxPop(&byte)) {
        /* A loss invalidates every byte already queued for this drain. */
        if(overflow_abort || uartRxOverflowTake()) {
            resetParserAfterRxOverflow();
            return;
        }
        escSerialOnRxByte(byte);
        if(uartRxOverflowTake()) {
            resetParserAfterRxOverflow();
            return;
        }
        if(line_overflow==2U) {
            if(overflow_abort || uartRxOverflowTake()) {
                resetParserAfterRxOverflow();
                return;
            }
            processCommand();
            line_overflow=0U; line_len=0U;
        }
    }
    if(uartRxOverflowTake()) {
        resetParserAfterRxOverflow();
    }
}
#endif /* !ESC_MINIMAL_ENGINE */
