#include "esc_protocol.h"
#include <assert.h>
#include <stdio.h>

static esc_u8 send_command(esc_protocol *state, esc_u8 address, esc_u8 command, esc_u16 value, esc_u16 now)
{
    esc_u8 frame[ESC_FRAME_SIZE];
    esc_u8 i;
    esc_u8 reply = 0;
    esc_frame(frame, address, command, value);
    for (i = 0; i < ESC_FRAME_SIZE; i++) {
        reply |= esc_protocol_feed(state, frame[i], now);
    }
    return reply;
}

static void arm_motor(esc_protocol *state, esc_u16 start)
{
    unsigned int i;
    for (i = 0; i <= ESC_ARM_MS; i += 50) {
        send_command(state, state->address, ESC_CMD_THROTTLE, 0, (esc_u16)(start + i));
    }
    send_command(state, state->address, ESC_CMD_ARM, 0, (esc_u16)(start + ESC_ARM_MS));
    assert(state->armed);
}

int main(void)
{
    esc_protocol one;
    esc_protocol two;
    esc_u8 frame[ESC_FRAME_SIZE];
    esc_u8 i;
    assert(sizeof(esc_u16) == 2);
    assert(esc_crc((const esc_u8 *)"123456789", 9) == 0x29B1);
    esc_protocol_init(&one, 1);
    esc_protocol_init(&two, 2);
    send_command(&one, 1, ESC_CMD_THROTTLE, 1000, 0);
    send_command(&one, 1, ESC_CMD_ARM, 0, 0);
    assert(!one.armed && !one.throttle);
    send_command(&two, 1, ESC_CMD_THROTTLE, 0, 0);
    assert(!two.lease_valid);
    arm_motor(&one, 0);
    send_command(&one, 1, ESC_CMD_THROTTLE, 2000, 1050);
    assert(one.throttle == 2000);
    send_command(&one, 2, ESC_CMD_STOP, 0, 1051);
    assert(one.armed);
    send_command(&one, 1, ESC_CMD_THROTTLE, 2001, 1060);
    assert(one.throttle == 2000 && one.last_control == 1050);
    assert(send_command(&one, 1, ESC_CMD_POLL, 0, 1100));
    assert(one.last_control == 1050);
    esc_protocol_tick(&one, 1150, 0);
    assert(!one.armed && !one.throttle && one.faults == ESC_FAULT_TIMEOUT);
    send_command(&one, 1, ESC_CMD_THROTTLE, 100, 1151);
    assert(!one.throttle);
    send_command(&one, 1, ESC_CMD_CLEAR_FAULT, 0, 1152);
    assert(!one.faults);
    arm_motor(&one, 1200);
    assert(!send_command(&one, 0, ESC_CMD_POLL, 0, 2201));
    send_command(&one, 0, ESC_CMD_THROTTLE, 999, 2202);
    assert(one.armed && !one.throttle);
    send_command(&one, 0, ESC_CMD_STOP, 0, 2203);
    assert(!one.armed && !one.throttle);
    arm_motor(&one, 2300);
    esc_protocol_tick(&one, 3301, 1);
    assert(one.faults & ESC_FAULT_DRIVER);
    send_command(&one, 1, ESC_CMD_CLEAR_FAULT, 0, 3302);
    assert(one.faults);
    esc_protocol_tick(&one, 3303, 0);
    send_command(&one, 1, ESC_CMD_CLEAR_FAULT, 0, 3304);
    assert(!one.faults && !one.armed);
    esc_protocol_init(&one, 1);
    arm_motor(&one, 65000);
    assert(one.armed);
    esc_protocol_tick(&one, 564, 0);
    assert(one.faults == ESC_FAULT_TIMEOUT);
    esc_protocol_init(&one, 1);
    esc_frame(frame, 1, ESC_CMD_THROTTLE, 0);
    frame[7] ^= 1;
    for (i = 0; i < ESC_FRAME_SIZE; i++) {
        esc_protocol_feed(&one, frame[i], 0);
    }
    assert(!one.lease_valid);
    send_command(&one, 1, ESC_CMD_THROTTLE, 0, 1);
    assert(one.lease_valid);
    esc_protocol_init(&one, 1);
    esc_frame(frame, 1, ESC_CMD_THROTTLE, 0);
    for (i = 0; i < 4; i++) {
        esc_protocol_feed(&one, frame[i], 0);
    }
    for (i = 4; i < ESC_FRAME_SIZE; i++) {
        esc_protocol_feed(&one, frame[i], ESC_FRAME_GAP_MS);
    }
    assert(!one.lease_valid);
    send_command(&one, 1, ESC_CMD_THROTTLE, 0, 20);
    send_command(&one, 1, ESC_CMD_THROTTLE, 1000, 30);
    send_command(&one, 1, ESC_CMD_ARM, 0, 31);
    assert(!one.armed && !one.zero_started);
    esc_protocol_trip(&one, ESC_FAULT_RX);
    assert(one.faults == ESC_FAULT_RX);
    puts("esc_protocol: all tests passed");
    return 0;
}
