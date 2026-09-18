#include "esc_protocol.h"
#include <string.h>

esc_u16 esc_crc(const esc_u8 *bytes, esc_u8 length)
{
    esc_u16 crc = 0xFFFF;
    esc_u8 i;
    while (length--) {
        crc ^= (esc_u16)((esc_u16)*bytes++ << 8);
        for (i = 0; i < 8; i++) {
            crc = (esc_u16)((crc & 0x8000) ? ((crc << 1) ^ 0x1021) : (crc << 1));
        }
    }
    return crc;
}

void esc_frame(esc_u8 *frame, esc_u8 address, esc_u8 command, esc_u16 value)
{
    esc_u16 crc;
    frame[0] = 0xA5;
    frame[1] = 0x5A;
    frame[2] = address;
    frame[3] = command;
    frame[4] = (esc_u8)(value >> 8);
    frame[5] = (esc_u8)value;
    crc = esc_crc(frame, 6);
    frame[6] = (esc_u8)(crc >> 8);
    frame[7] = (esc_u8)crc;
}

void esc_protocol_init(esc_protocol *state, esc_u8 address)
{
    memset(state, 0, sizeof(*state));
    state->address = address;
}

void esc_protocol_trip(esc_protocol *state, esc_u8 fault)
{
    state->faults |= fault;
    state->armed = 0;
    state->throttle = 0;
    state->zero_started = 0;
    state->lease_valid = 0;
    state->refreshed = 0;
}

void esc_protocol_tick(esc_protocol *state, esc_u16 now, esc_u8 driver_fault)
{
    state->driver_fault = driver_fault;
    if (driver_fault) {
        esc_protocol_trip(state, ESC_FAULT_DRIVER);
    }
    if (state->lease_valid && (esc_u16)(now - state->last_control) >= ESC_TIMEOUT_MS) {
        esc_protocol_trip(state, ESC_FAULT_TIMEOUT);
    }
    if (state->count && (esc_u16)(now - state->last_byte) >= ESC_FRAME_GAP_MS) {
        state->count = 0;
    }
}

static esc_u8 accept_frame(esc_protocol *state, esc_u16 now)
{
    esc_u16 value = (esc_u16)(((esc_u16)state->frame[4] << 8) | state->frame[5]);
    esc_u8 command = state->frame[3];
    esc_u8 address = state->frame[2];
    if (address == 0) {
        if (command == ESC_CMD_STOP && value == 0) {
            esc_protocol_trip(state, 0);
        }
        return 0;
    }
    if (address != state->address || address > 2) {
        return 0;
    }
    if (command == ESC_CMD_STOP && value == 0) {
        esc_protocol_trip(state, 0);
    } else if (command == ESC_CMD_POLL && value == 0) {
        return 1;
    } else if (command == ESC_CMD_CLEAR_FAULT && value == 0 && !state->driver_fault && !state->armed) {
        esc_protocol_trip(state, 0);
        state->faults = 0;
    } else if (command == ESC_CMD_THROTTLE && value <= 2000 && !state->faults) {
        if (!state->armed && value != 0) {
            state->zero_started = 0;
            return 0;
        }
        if (value == 0 && !state->zero_started) {
            state->zero_since = now;
            state->zero_started = 1;
        } else if (value != 0) {
            state->zero_started = 0;
        }
        state->throttle = value;
        state->last_control = now;
        state->lease_valid = 1;
        state->refreshed = 1;
    } else if (command == ESC_CMD_ARM && value == 0 && !state->faults &&
               state->zero_started && state->lease_valid &&
               (esc_u16)(now - state->zero_since) >= ESC_ARM_MS) {
        state->armed = 1;
        state->last_control = now;
        state->refreshed = 1;
    }
    return 0;
}

esc_u8 esc_protocol_feed(esc_protocol *state, esc_u8 byte, esc_u16 now)
{
    esc_u8 i;
    esc_u16 crc;
    state->refreshed = 0;
    esc_protocol_tick(state, now, state->driver_fault);
    state->last_byte = now;
    if (!state->count && byte != 0xA5) {
        return 0;
    }
    state->frame[state->count++] = byte;
    if (state->count < ESC_FRAME_SIZE) {
        return 0;
    }
    crc = esc_crc(state->frame, 6);
    if (state->frame[1] == 0x5A && state->frame[6] == (esc_u8)(crc >> 8) &&
        state->frame[7] == (esc_u8)crc) {
        state->count = 0;
        return accept_frame(state, now);
    }
    for (i = 1; i < ESC_FRAME_SIZE; i++) {
        state->frame[i - 1] = state->frame[i];
    }
    state->count = ESC_FRAME_SIZE - 1;
    return 0;
}
