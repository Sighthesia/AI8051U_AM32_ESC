/*
 * dshot.c
 *
 * AM32 2.21 扩展遥测（EDT）调度器。
 * 蓝本：docs/ref/AM32/Src/dshot.c @ v2.21
 *
 * 本移植为「纯串口控制」：网表上没有任何 DShot/PWM 输入引脚，
 * 因此没有 GCR/RLL 编码输出与回读通道。保留 2.21 的 EDT 调度逻辑；
 * 由于驱动它的 DShot 命令在本目标上不可达，这里实际是死代码，
 * dshot_telem_frame 无人读取。
 */
#include "dshot.h"
#include "common.h"
#include "signal.h"

typedef struct {
    uint16_t temp_count;
    uint16_t voltage_count;
    uint16_t current_count;
    uint8_t last_sent_extended;
} dshot_telem_scheduler_t;

static dshot_telem_scheduler_t telem_scheduler = {0};

/* 分频比与输入帧率无关：
 * - 温度   每 200 次（800Hz 输入下 4Hz）
 * - 电压   每 200 次
 * - 电流   每 40 次（20Hz）
 * - eRPM   占满其余空位 */
#define TEMP_EDT_RATE_DIVISOR    200
#define VOLTAGE_EDT_RATE_DIVISOR 200
#define CURRENT_EDT_RATE_DIVISOR 40

char send_EDT_init;
char send_EDT_deinit;
char EDT_ARM_ENABLE = 0;
char EDT_ARMED = 0;
uint8_t dshot_extended_telemetry = 0;
uint16_t dshot_telem_frame = 0;

void make_dshot_package(uint16_t com_time)
{
    uint16_t extended_frame_to_send = 0;

    if (dshot_extended_telemetry) {
        /* 只在上一个帧不是扩展帧时才发扩展帧，保证 eRPM 有空位 */
        if (telem_scheduler.last_sent_extended) {
            telem_scheduler.last_sent_extended = 0;
        } else {
            telem_scheduler.current_count++;
            telem_scheduler.voltage_count++;
            telem_scheduler.temp_count++;

            if (telem_scheduler.current_count >= CURRENT_EDT_RATE_DIVISOR) {
                extended_frame_to_send = 0x06 << 8 | (uint8_t)(actual_current / 100);
                telem_scheduler.current_count = 0;
            } else if (telem_scheduler.voltage_count >= VOLTAGE_EDT_RATE_DIVISOR) {
                extended_frame_to_send = 0x04 << 8 | (uint8_t)(battery_voltage / 25);
                telem_scheduler.voltage_count = 0;
            } else if (telem_scheduler.temp_count >= TEMP_EDT_RATE_DIVISOR) {
                extended_frame_to_send = 0x02 << 8 | (uint8_t)degrees_celsius;
                telem_scheduler.temp_count = 0;
            }
        }
    }

    if (send_EDT_init) {
        extended_frame_to_send = 0x1C00;
        send_EDT_init = 0;
    }
    if (send_EDT_deinit) {
        extended_frame_to_send = 0x1DFF;
        send_EDT_deinit = 0;
    }

    if (extended_frame_to_send > 0) {
        dshot_telem_frame = extended_frame_to_send;
        telem_scheduler.last_sent_extended = 1;
        return;
    }

    if (!running) {
        com_time = 65535;
    }

    dshot_telem_frame = com_time;
}
