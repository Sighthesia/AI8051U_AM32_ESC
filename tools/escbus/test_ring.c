/* Tests the production SPSC queue used by the UART ISR. */
#include <assert.h>
#include <stdio.h>
#include "escbus_ring.h"

int main(void)
{
    escbus_ring_t ring;
    uint8_t byte;
    unsigned i;
    unsigned round;
    escbus_ring_reset(&ring);
    assert(!escbus_ring_pop(&ring, &byte));
    for (round = 0; round < 300; round++) {
        for (i = 0; i < 63; i++) {
            escbus_ring_push(&ring, (uint8_t)(i + round));
        }
        assert(!ring.overflow);
        for (i = 0; i < 63; i++) {
            assert(escbus_ring_pop(&ring, &byte));
            assert(byte == (uint8_t)(i + round));
        }
        assert(!escbus_ring_pop(&ring, &byte));
    }
    for (i = 0; i < 64; i++) {
        escbus_ring_push(&ring, (uint8_t)i);
    }
    assert(ring.overflow);
    assert(!escbus_ring_pop(&ring, &byte));
    escbus_ring_push(&ring, 77);
    assert(ring.overflow);
    escbus_ring_reset(&ring);
    escbus_ring_push(&ring, 42);
    assert(escbus_ring_pop(&ring, &byte) && byte == 42);
    assert(!ring.overflow);
    puts("UART ring: wrap, ordering, full/overflow and recovery passed");
    return 0;
}
