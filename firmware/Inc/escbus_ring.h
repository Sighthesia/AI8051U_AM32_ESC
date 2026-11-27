/* Bounded SPSC receive queue. UART interrupt produces; foreground consumes.
 * Pattern reference: https://github.com/zephyrproject-rtos/zephyr
 * Header-only so the C251 and host tests exercise the same implementation.
 */
#ifndef ESCBUS_RING_H
#define ESCBUS_RING_H
#ifdef ESCBUS_HOST_TEST
#include <stdint.h>
#endif
#define ESCBUS_RING_SIZE 64u
#define ESCBUS_RING_MASK 63u
typedef struct {
    volatile uint8_t head;
    volatile uint8_t tail;
    volatile uint8_t overflow;
    volatile uint8_t bytes[ESCBUS_RING_SIZE];
} escbus_ring_t;

static void escbus_ring_reset(escbus_ring_t *ring)
{
    ring->head = ring->tail = ring->overflow = 0u;
}

static void escbus_ring_push(escbus_ring_t *ring, uint8_t byte)
{
    uint8_t next;
    next = (uint8_t)((ring->head + 1u) & ESCBUS_RING_MASK);
    if (ring->overflow || next == ring->tail) {
        ring->overflow = 1u;
        return;
    }
    ring->bytes[ring->head] = byte;
    ring->head = next;
}

static uint8_t escbus_ring_pop(escbus_ring_t *ring, uint8_t *byte)
{
    if (ring->tail == ring->head || ring->overflow) {
        return 0u;
    }
    *byte = ring->bytes[ring->tail];
    ring->tail = (uint8_t)((ring->tail + 1u) & ESCBUS_RING_MASK);
    return 1u;
}
#endif
