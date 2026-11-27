/*
 * bootloader_handoff_mailbox.c
 *
 * Warm-hand-off mailbox: pure byte codec plus the fixed C251 XDATA slot.
 * See bootloader_handoff.h for the layout, the validation rules and why this is
 * a hint rather than an authorisation.
 *
 * The codec is compiled for the strict host tests as well, so the byte layout
 * and the CRC rule are proven without a device.  The slot, the reset and the
 * jump exist only in the C251 target.
 */

#include "bootloader_handoff.h"

/* ---- Little-endian helpers ---- */

static void bootloader_handoff_write_le16(uint8_t *raw, uint8_t offset,
                                          uint16_t value)
{
    raw[offset] = (uint8_t)(value & 0xFFu);
    raw[offset + 1u] = (uint8_t)(value >> 8);
}

static uint16_t bootloader_handoff_read_le16(const uint8_t *raw,
                                             uint8_t offset)
{
    return (uint16_t)(((uint16_t)raw[offset])
                      | ((uint16_t)raw[offset + 1u] << 8));
}

static void bootloader_handoff_write_le32(uint8_t *raw, uint8_t offset,
                                          uint32_t value)
{
    raw[offset] = (uint8_t)(value & 0xFFul);
    raw[offset + 1u] = (uint8_t)((value >> 8) & 0xFFul);
    raw[offset + 2u] = (uint8_t)((value >> 16) & 0xFFul);
    raw[offset + 3u] = (uint8_t)((value >> 24) & 0xFFul);
}

static uint32_t bootloader_handoff_read_le32(const uint8_t *raw,
                                             uint8_t offset)
{
    return ((uint32_t)raw[offset])
           | ((uint32_t)raw[offset + 1u] << 8)
           | ((uint32_t)raw[offset + 2u] << 16)
           | ((uint32_t)raw[offset + 3u] << 24);
}

/* The mailbox's node field is an ESC Bus unicast address, so it reuses the
 * bus's own first/last node constants instead of repeating 1 and 6. */
static uint8_t bootloader_handoff_node_ok(uint8_t node)
{
    return (uint8_t)(node >= ESCBUS_ADDR_FIRST_NODE
                     && node <= ESCBUS_ADDR_LAST_NODE);
}

/* ---- Codec ---- */

uint8_t bootloader_handoff_mailbox_encode(
    const bootloader_handoff_mailbox_t *mailbox, uint8_t *raw,
    uint8_t capacity)
{
    uint16_t crc;
    uint8_t index;

    if (mailbox == 0 || raw == 0) {
        return 0u;
    }
    if (capacity < BOOTLOADER_HANDOFF_MAILBOX_LEN) {
        return 0u;
    }
    if (bootloader_handoff_node_ok(mailbox->node) == 0u) {
        return 0u;
    }
    if (mailbox->nonce == 0u) {
        return 0u;
    }

    bootloader_handoff_write_le32(raw, BOOTLOADER_HANDOFF_MAGIC_OFFSET,
                                  BOOTLOADER_HANDOFF_MAGIC);
    raw[BOOTLOADER_HANDOFF_NODE_OFFSET] = mailbox->node;
    for (index = 0u; index < BOOTLOADER_HANDOFF_UID_LEN; index++) {
        raw[BOOTLOADER_HANDOFF_UID_OFFSET + index] = mailbox->uid[index];
    }
    bootloader_handoff_write_le16(raw, BOOTLOADER_HANDOFF_NONCE_OFFSET,
                                  mailbox->nonce);
    raw[BOOTLOADER_HANDOFF_FRAME_SEQ_OFFSET] = mailbox->frame_seq;
    /* Reserved byte: a reader refuses a nonzero value, so it is always
     * written as zero here. */
    raw[BOOTLOADER_HANDOFF_RESERVED_OFFSET] = 0u;

    crc = escbus_crc16(raw, (uint8_t)BOOTLOADER_HANDOFF_CRC_SPAN);
    bootloader_handoff_write_le16(raw, BOOTLOADER_HANDOFF_CRC_OFFSET, crc);
    return 1u;
}

uint8_t bootloader_handoff_mailbox_decode(
    const uint8_t *raw, uint8_t length, bootloader_handoff_mailbox_t *mailbox)
{
    uint16_t expected_crc;
    uint16_t actual_crc;
    uint16_t nonce;
    uint8_t index;

    if (raw == 0 || mailbox == 0) {
        return 0u;
    }
    /* Exact length only: a shorter buffer would decode a truncated record as
     * one with a matching CRC, and a longer one has no defined meaning. */
    if (length != BOOTLOADER_HANDOFF_MAILBOX_LEN) {
        return 0u;
    }
    if (bootloader_handoff_read_le32(raw, BOOTLOADER_HANDOFF_MAGIC_OFFSET)
        != BOOTLOADER_HANDOFF_MAGIC) {
        return 0u;
    }
    if (raw[BOOTLOADER_HANDOFF_RESERVED_OFFSET] != 0u) {
        return 0u;
    }

    expected_crc = bootloader_handoff_read_le16(raw,
                                               BOOTLOADER_HANDOFF_CRC_OFFSET);
    actual_crc = escbus_crc16(raw, (uint8_t)BOOTLOADER_HANDOFF_CRC_SPAN);
    if (actual_crc != expected_crc) {
        return 0u;
    }

    if (bootloader_handoff_node_ok(raw[BOOTLOADER_HANDOFF_NODE_OFFSET]) == 0u) {
        return 0u;
    }
    nonce = bootloader_handoff_read_le16(raw,
                                         BOOTLOADER_HANDOFF_NONCE_OFFSET);
    if (nonce == 0u) {
        return 0u;
    }

    mailbox->node = raw[BOOTLOADER_HANDOFF_NODE_OFFSET];
    for (index = 0u; index < BOOTLOADER_HANDOFF_UID_LEN; index++) {
        mailbox->uid[index] = raw[BOOTLOADER_HANDOFF_UID_OFFSET + index];
    }
    mailbox->nonce = nonce;
    mailbox->frame_seq = raw[BOOTLOADER_HANDOFF_FRAME_SEQ_OFFSET];
    return 1u;
}

uint8_t bootloader_handoff_mailbox_clear(uint8_t *raw, uint8_t length)
{
    uint8_t index;

    if (raw == 0 || length < BOOTLOADER_HANDOFF_MAILBOX_LEN) {
        return 0u;
    }
    for (index = 0u; index < length; index++) {
        raw[index] = 0u;
    }
    return 1u;
}

#ifndef BOOTLOADER_HOST_TEST

#include "mcu.h"

/*
 * The warm-hand-off slot.  XDATA rather than EDATA because the loader's
 * EDATA/stack area is reused by the next power cycle's startup, and an
 * `_at_` absolute address keeps the position fixed across loader builds
 * instead of moving with the linker's allocation order.
 */
static uint8_t volatile xdata
    bootloader_handoff_slot[BOOTLOADER_HANDOFF_MAILBOX_LEN]
        _at_ BOOTLOADER_HANDOFF_SLOT_ADDRESS;

uint8_t bootloader_handoff_mailbox_take(bootloader_handoff_mailbox_t *mailbox)
{
    uint8_t staging[BOOTLOADER_HANDOFF_MAILBOX_LEN];
    uint8_t index;

    if (mailbox == 0) {
        return 0u;
    }
    for (index = 0u; index < BOOTLOADER_HANDOFF_MAILBOX_LEN; index++) {
        staging[index] = bootloader_handoff_slot[index];
    }
    /* Consume before decoding: a reset loop must not see the hint twice, and
     * an unreadable mailbox must not be left behind for the next cycle. */
    for (index = 0u; index < BOOTLOADER_HANDOFF_MAILBOX_LEN; index++) {
        bootloader_handoff_slot[index] = 0u;
    }
    return bootloader_handoff_mailbox_decode(
        staging, (uint8_t)BOOTLOADER_HANDOFF_MAILBOX_LEN, mailbox);
}

uint8_t bootloader_handoff_mailbox_write(
    const bootloader_handoff_mailbox_t *mailbox)
{
    uint8_t staging[BOOTLOADER_HANDOFF_MAILBOX_LEN];
    uint8_t index;

    if (bootloader_handoff_mailbox_encode(
            mailbox, staging, (uint8_t)BOOTLOADER_HANDOFF_MAILBOX_LEN)
        == 0u) {
        return 0u;
    }
    for (index = 0u; index < BOOTLOADER_HANDOFF_MAILBOX_LEN; index++) {
        bootloader_handoff_slot[index] = staging[index];
    }
    return 1u;
}

void bootloader_soft_reset(void)
{
    /* SWRST with the boot area unchanged: the loader restarts at its own reset
     * vector, and a warm mailbox written before this call is still in XDATA. */
    EA = 0;
    IAP_CONTR = 0x20;
    for (;;) {
    }
}

#endif /* BOOTLOADER_HOST_TEST */
