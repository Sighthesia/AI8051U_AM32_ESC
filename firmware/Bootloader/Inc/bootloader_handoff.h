/*
 * bootloader_handoff.h
 *
 * The two halves of "the loader decided to start the application":
 *
 *   1. a fixed XDATA mailbox that survives a software reset, so a maintenance
 *      ENTER that was accepted in one power cycle can be resumed in the next
 *      one without a second LOCK+ENTER round trip;
 *   2. the single assembly transfer into the application at APP_ORIGIN.
 *
 * Why a mailbox at all: the RUN request authorises a jump, and a jump is a
 * reset of the loader's own state.  Without a mailbox the only way to reach the
 * application after a session is to end that session, and the flight controller
 * would have to re-handshake to find out what happened.  The mailbox lets the
 * loader record "this node, this UID, this ENTER nonce, this request SEQ" in
 * RAM, reset itself, and re-establish exactly that session in the new cycle so
 * the queued MAINT_ACK(ENTER, ACCEPTED, token) still lands on the request the
 * flight controller sent.
 *
 * It is a hint, never an authorisation:
 *
 *   - It carries no flash state and no run permission.  A warm entry still has
 *     to ERASE, DATA, VERIFY and RUN through the ordinary gate, and the gate
 *     still requires the committed manifest and a whole-image CRC before RUN.
 *   - It is validated against the local identity.  Node, the seven CHIPID
 *     bytes, a nonzero nonce and a CRC-16/CCITT-FALSE over the first 16 bytes
 *     must all match, so a torn or unrelated 18-byte pattern is refused.
 *   - It is consumed once.  bootloader_handoff_mailbox_take() zeroes the slot
 *     before it decodes anything, so a reset loop cannot replay it.
 *   - All-zero RAM after a power cycle (and after a power cycle only, not a
 *     reset) fails the magic check, so a cold boot is never a warm entry.
 *
 * Mailbox byte layout (18 bytes, all multi-byte fields little-endian):
 *
 *   0..3   magic 0x424C484F ("BLHO" as a value; wire order OH.. as LE)
 *   4      node, 1..6
 *   5..11  uid[7], the device CHIPID bytes
 *   12..13 nonce, the accepted ENTER nonce, nonzero
 *   14     frame_seq, the SEQ of the MAINT_ENTER request being acknowledged
 *   15     reserved, must be zero
 *   16..17 CRC-16/CCITT-FALSE over bytes 0..15
 *
 * The CRC is the ESC Bus CRC (escbus_crc16), not a second algorithm: the
 * mailbox is a RAM image of one wire handshake, so it uses the wire's own
 * integrity rule.
 */

#ifndef BOOTLOADER_HANDOFF_H
#define BOOTLOADER_HANDOFF_H

#include "escbus.h"

/* Value of the four magic bytes.  Spelled as a value so the byte order is the
 * same little-endian rule as every other multi-byte field. */
#define BOOTLOADER_HANDOFF_MAGIC            0x424C484Ful

#define BOOTLOADER_HANDOFF_MAILBOX_LEN      18u
#define BOOTLOADER_HANDOFF_MAGIC_OFFSET     0u
#define BOOTLOADER_HANDOFF_NODE_OFFSET      4u
#define BOOTLOADER_HANDOFF_UID_OFFSET       5u
#define BOOTLOADER_HANDOFF_UID_LEN          7u
#define BOOTLOADER_HANDOFF_NONCE_OFFSET     12u
#define BOOTLOADER_HANDOFF_FRAME_SEQ_OFFSET 14u
#define BOOTLOADER_HANDOFF_RESERVED_OFFSET  15u
#define BOOTLOADER_HANDOFF_CRC_OFFSET       16u

/* CRC covers the fixed header only, so the field positions cannot drift apart
 * from the covered span. */
#define BOOTLOADER_HANDOFF_CRC_SPAN         16u

/*
 * XDATA address of the slot in the C251 target.  It sits above the loader's
 * own EDATA/stack area, so a loader reset does not overwrite it, and it is not
 * a flash address: nothing here is durable across a power cycle.
 */
#define BOOTLOADER_HANDOFF_SLOT_ADDRESS     0x7FE0u

typedef struct bootloader_handoff_mailbox {
    uint8_t node;                                   /* 1..6 */
    uint8_t uid[BOOTLOADER_HANDOFF_UID_LEN];
    uint16_t nonce;                                 /* nonzero */
    uint8_t frame_seq;                              /* MAINT_ENTER request SEQ */
} bootloader_handoff_mailbox_t;

/*
 * Encode one mailbox image.  `capacity` must be at least
 * BOOTLOADER_HANDOFF_MAILBOX_LEN; the reserved byte is written as zero and the
 * CRC-16 is appended.  Returns 1 on success, 0 for a null buffer, a short
 * capacity, a node outside 1..6 or a zero nonce -- the same fields the decoder
 * refuses, so an image can never be written that the reader would reject.
 */
uint8_t bootloader_handoff_mailbox_encode(
    const bootloader_handoff_mailbox_t *mailbox, uint8_t *raw,
    uint8_t capacity);

/*
 * Decode and validate one mailbox image.  `length` must be exactly
 * BOOTLOADER_HANDOFF_MAILBOX_LEN.  Returns 1 only when the magic, the reserved
 * byte, the CRC-16, the node range and the nonzero nonce all agree; `mailbox`
 * is written only on success.
 *
 * The UID is copied as data.  Whether it is *this* device's UID is a runtime
 * decision (bootloader_runtime_init), not a property of the byte layout, so a
 * mailbox for another node still decodes here and is refused there.
 */
uint8_t bootloader_handoff_mailbox_decode(
    const uint8_t *raw, uint8_t length, bootloader_handoff_mailbox_t *mailbox);

/*
 * Zero every byte of a mailbox image.  Returns 1 when the request was well
 * formed, 0 for a null buffer or a short length.  Used by the consumer before
 * it looks at the contents, and by a caller that wants to cancel a hand-off.
 */
uint8_t bootloader_handoff_mailbox_clear(uint8_t *raw, uint8_t length);

#ifndef BOOTLOADER_HOST_TEST
/*
 * Read the fixed XDATA slot, zero it, and decode what was there.  Returns 1
 * only when the slot held a valid mailbox; an invalid or blank slot leaves
 * `mailbox` untouched and is reported as 0.  The zeroing happens first, so a
 * reset loop consumes the hint exactly once.
 */
uint8_t bootloader_handoff_mailbox_take(bootloader_handoff_mailbox_t *mailbox);

/* Encode one mailbox into the fixed XDATA slot.  Returns 1 on success. */
uint8_t bootloader_handoff_mailbox_write(
    const bootloader_handoff_mailbox_t *mailbox);

/*
 * Software reset through IAP_CONTR.SWRST with the boot source kept in the
 * user-AP area.  Returns only on the impossible path (the reset is not
 * maskable), so it is not usable as a "reset failed" signal.
 */
void bootloader_soft_reset(void);

/*
 * The C251-callable label exported by bootloader_handoff.a51 as
 * `bootloader_handoff_jump?_`.  Clears EA and LJMPs to the application reset
 * entry at APP_ORIGIN.  It never returns.
 */
void bootloader_handoff_jump(void);
#endif

#endif /* BOOTLOADER_HANDOFF_H */
