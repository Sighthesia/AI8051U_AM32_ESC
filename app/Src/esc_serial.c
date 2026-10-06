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
static uint8_t swallow_lf=0U;
static uint8_t binary_candidate=0U;
static uint16_t pending_input=0U;
static uint8_t input_pending=0U;
static uint8_t rx_drop_seen=0U;
volatile uint16_t esc_serial_frames_ok=0U;
volatile uint16_t esc_serial_frames_bad=0U;

static uint8_t counterIsForward(uint8_t counter)
{
    uint8_t delta=(uint8_t)(counter-last_counter);
    return (uint8_t)(delta!=0U && delta<128U);
}

static void finishThrottleFrame(void)
{
    uint8_t crc;
    uint8_t slot;
    uint8_t counter;
    uint16_t input_us;
    crc=get_crc8(throttle_frame,8U);
    counter=throttle_frame[6];
    slot=(uint8_t)(ESC_NODE_ADDRESS-1U);
    if(throttle_frame[7]!=(uint8_t)(throttle_frame[5]^counter) ||
       crc!=throttle_frame[8] ||
       (counter_valid && !counterIsForward(counter))) {
        esc_serial_frames_bad++;
        return;
    }
    /* All four eRPM slots are present in the fixed frame; node 1/2 select 0/1. */
    e_rpm=throttle_frame[1U+slot];
    input_us=(uint16_t)(1000UL+((uint32_t)throttle_frame[5]*1000UL)/255UL);
    pending_input=input_us;
    input_pending=1U;
    last_counter=counter;
    counter_valid=1U;
    esc_serial_frames_ok++;
}

void escSerialOnRxByte(uint8_t byte)
{
    if(swallow_lf && byte=='\n') { swallow_lf=0U; return; }
    swallow_lf=0U;
    if(throttle_pos!=0U) {
        if(byte=='\r' || byte=='\n') {
            swallow_lf=(uint8_t)(byte=='\r');
            throttle_pos=0U;
            binary_candidate=0U;
            return;
        }
        if(byte==0x0FU) {
            throttle_frame[0]=byte;
            throttle_pos=1U;
            line_len=0U;
            binary_candidate=1U;
            return;
        }
        throttle_frame[throttle_pos++]=byte;
        if(throttle_pos==ESC_SERIAL_THROTTLE_LEN) {
            finishThrottleFrame();
            throttle_pos=0U;
            binary_candidate=0U;
            line_len=0U;
        }
        return;
    }
    if(byte==0x0FU) {
        throttle_frame[0]=byte;
        throttle_pos=1U;
        line_len=0U;
        line_overflow=0U;
        binary_candidate=1U;
        return;
    }
    if(byte=='\r' || byte=='\n') {
        swallow_lf=(uint8_t)(byte=='\r');
        if(!line_overflow && line_len!=0U) {
            line_buf[line_len]=0U;
            /* Command evaluation occurs in escSerialPoll(), not in the RX ISR. */
            line_overflow=2U;
        }
        return;
    }
    if(byte>=0x20U && byte<=0x7EU && !line_overflow) {
        if(line_len<ESC_SERIAL_LINE_MAX-1U) line_buf[line_len++]=byte;
        else { line_overflow=1U; line_len=0U; }
    }
}

bit escSerialTakeThrottle(uint16_t *input_us)
{
    if(!input_pending) return 0;
    *input_us=pending_input;
    input_pending=0U;
    return 1;
}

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
    (void)text;
#endif
}

static void processCommand(void)
{
    uint8_t address=0U;
    uint8_t targeted=0U;
    uint8_t broadcast=1U;
    uint8_t i=0U;
    char *command=(char *)line_buf;
    char response[ESC_SERIAL_LINE_MAX];
    if(command[0]=='@') {
        i=1U;
        if(command[i]=='1' || command[i]=='2') {
            address=(uint8_t)(command[i]-'0'); targeted=1U; broadcast=0U; i++;
        } else if(command[i]=='0') { address=0U; i++; }
        else if(command[i]=='*') { address=0xFFU; i++; }
        else return;
        if(command[i]!=' ') return;
        i++;
        command+=i;
    }
    if(targeted && address!=ESC_NODE_ADDRESS) return;
    if(broadcast && strcmp(command,"stop")!=0) return;
    if(strcmp(command,"stop")==0) {
        escSerialStopMotor();
        if(targeted) {
            sprintf(response,"OK node=%u stop",(unsigned int)ESC_NODE_ADDRESS);
            escSerialReply(response);
        }
    } else if(strcmp(command,"ping")==0 && targeted) {
        sprintf(response,"PONG node=%u fw=2.21",(unsigned int)ESC_NODE_ADDRESS);
        escSerialReply(response);
    } else if(strcmp(command,"status")==0 && targeted) {
        sprintf(response,"STATUS node=%u a=%u r=%u i=%u v=%u",
                (unsigned int)ESC_NODE_ADDRESS,(unsigned int)armed,(unsigned int)running,
                (unsigned int)signalGetInput(),(unsigned int)battery_voltage);
        escSerialReply(response);
    } else if(strcmp(command,"report")==0 && targeted) {
        sprintf(response,"REPORT node=%u clk=%uM nf=%u",(unsigned int)ESC_NODE_ADDRESS,
                (unsigned int)CPU_FREQUENCY_MHZ,(unsigned int)driverFaultPresent());
        escSerialReply(response);
    } else if(strcmp(command,"?")==0 && targeted) {
        sprintf(response,"HELP node=%u ping status report stop ?",
                (unsigned int)ESC_NODE_ADDRESS);
        escSerialReply(response);
    }
}

void escSerialInit(void)
{
    throttle_pos=0U; counter_valid=0U; line_len=0U;
    line_overflow=0U; binary_candidate=0U; input_pending=0U; swallow_lf=0U;
    rx_drop_seen=uartRxOverflowCount();
}

void escSerialPoll(void)
{
    uint8_t byte;
    uint16_t input_us;
    if(rx_drop_seen!=uartRxOverflowCount()) {
        rx_drop_seen=uartRxOverflowCount();
        throttle_pos=0U; line_len=0U; line_overflow=0U; binary_candidate=0U;
        uartRxFlush();
        return;
    }
    while(uartRxPop(&byte)) {
        escSerialOnRxByte(byte);
        if(line_overflow==2U) {
            processCommand();
            line_overflow=0U; line_len=0U;
        }
    }
    if(escSerialTakeThrottle(&input_us)) signalSetInput(input_us);
}
