#ifndef ESC_PROTOCOL_H
#define ESC_PROTOCOL_H

#define ESC_FRAME_SIZE 8
#define ESC_CMD_STOP 1
#define ESC_CMD_THROTTLE 2
#define ESC_CMD_POLL 3
#define ESC_CMD_ARM 4
#define ESC_CMD_CLEAR_FAULT 5
#define ESC_CMD_STATUS 0x83
#define ESC_TIMEOUT_MS 100
#define ESC_ARM_MS 1000
#define ESC_FRAME_GAP_MS 10
#define ESC_FAULT_DRIVER 1
#define ESC_FAULT_TIMEOUT 2
#define ESC_FAULT_RX 4

typedef unsigned char esc_u8;
typedef unsigned short esc_u16;

typedef struct {
    esc_u8 address;
    esc_u8 armed;
    esc_u8 faults;
    esc_u8 driver_fault;
    esc_u8 zero_started;
    esc_u8 lease_valid;
    esc_u8 refreshed;
    esc_u8 count;
    esc_u8 frame[ESC_FRAME_SIZE];
    esc_u16 throttle;
    esc_u16 zero_since;
    esc_u16 last_control;
    esc_u16 last_byte;
} esc_protocol;

esc_u16 esc_crc(const esc_u8 *bytes, esc_u8 length);
void esc_frame(esc_u8 *frame, esc_u8 address, esc_u8 command, esc_u16 value);
void esc_protocol_init(esc_protocol *state, esc_u8 address);
void esc_protocol_trip(esc_protocol *state, esc_u8 fault);
void esc_protocol_tick(esc_protocol *state, esc_u16 now, esc_u8 driver_fault);
esc_u8 esc_protocol_feed(esc_protocol *state, esc_u8 byte, esc_u16 now);

#endif
