/* Bounded arming notification state; no peripheral calls or delays.
 * Cooperative state-machine pattern: https://github.com/QuantumLeaps/qpc
 */
#ifndef ESCBUS_TONE_H
#define ESCBUS_TONE_H
#ifdef ESCBUS_HOST_TEST
#include <stdint.h>
#endif
typedef struct {
    uint16_t ticks;
    uint8_t stage;
} escbus_tone_t;

static void escbus_tone_start(escbus_tone_t *tone)
{
    tone->ticks = 0u;
    tone->stage = 1u;
}

static void escbus_tone_cancel(escbus_tone_t *tone)
{
    tone->ticks = 0u;
    tone->stage = 0u;
}

/* Return 1..3 while sounding, 0 after completion or inhibition. */
static uint8_t escbus_tone_tick(escbus_tone_t *tone, uint8_t permitted, uint16_t ticks_per_note)
{
    if (!permitted || ticks_per_note == 0u) {
        escbus_tone_cancel(tone);
    } else if (tone->stage) {
        tone->ticks++;
        if (tone->ticks >= ticks_per_note) {
            tone->ticks = 0u;
            tone->stage++;
            if (tone->stage > 3u) {
                escbus_tone_cancel(tone);
            }
        }
    }
    return tone->stage;
}
#endif
