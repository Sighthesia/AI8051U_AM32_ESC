/*
 * Host tests for the loader transaction.
 *
 * The transaction under test (tools/escupdate/loader_transaction.c) composes
 * the
 * real legacy ESC Bus parser (firmware/Src/escbus.c), the real typed
 * maintenance adapter and gate (firmware/Src/escupdate_maint_adapter.c,
 * escupdate_maint.c), the real startup window policy
 * (firmware/Bootloader/Src/boot_window.c) and the RAM IAP model
 * (tools/escupdate/iap_model.c).
 *
 * Every request below is built as wire bytes, fed one byte at a time through
 * escbus_feed(), and every reply is parsed back with a second real parser and
 * escbus_maint_decode_ack().  The peer encoder is the flight-controller side of
 * the documented frame layout: it uses the product CRC and the documented field
 * offsets, and it is a test fixture only.  No UART, flash register, reset, jump
 * or motor path is touched, and no port is opened.
 *
 * What is proven here: the ACK a node would send is produced only from the
 * gate's own decision, durable ERASE/DATA are acknowledged only after the model
 * reported the write and its readback, an idle-high deadline expires without a
 * byte and still leaves a servable loader while a committed-image decision is
 * final, a rejected or non-target request never holds the loader, and a reboot,
 * timeout, torn manifest or torn chunk never yields a success status or a boot
 * permission.
 *
 * Three things stay unproven and are deliberately not claimed by any check
 * below:
 *   1. Mixed streams.  A maintenance frame is only shown to be unreachable from
 *      the compact CTRL format; whether both formats can share one real byte
 *      stream is open (docs/ESC_BUS_PROTOCOL.md section 6.4.7).
 *   2. A lock that survives a reboot.  The gate lock here is volatile: a power
 *      cycle starts LOCKED again and needs a fresh LOCK+ENTER, but no
 *      persistent marker exists, so "reset and still locked" on silicon is a
 *      target semantic only.
 *   3. Physical safety.  Nothing here measures the diode return path, bus
 *      contention, erase/program behavior, the settings page on a real device,
 *      timing, endurance or the C251 pointer model.
 */

#include <stdio.h>

#include "loader_transaction.h"

#define LOCAL_NODE          3u
#define OTHER_NODE          4u
#define SESSION_NONCE       0x1234u
#define SECOND_NONCE        0x2345u
#define THIRD_NONCE         0x3456u
#define IMAGE_LENGTH        ((uint16_t)ESCUPDATE_IMAGE_MIN_BYTES)
#define FIRST_CHUNK         22u
#define SECOND_CHUNK        22u
#define THIRD_CHUNK         22u

#define BOOT_DEADLINE       ((uint32_t)BOOT_WINDOW_TIMEOUT_US)
#define APP_PAGES           ((uint32_t)((ESCUPDATE_APP_LIMIT \
                              - ESCUPDATE_APP_ORIGIN) / IAP_MODEL_PAGE_BYTES))

static const uint8_t local_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u
};

static const uint8_t other_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x78u
};

static uint8_t image_a[IMAGE_LENGTH];
static uint8_t image_b[IMAGE_LENGTH];

/* One decoded reply plus the raw frame it came from. */
typedef struct peer_reply {
    uint8_t count;
    uint8_t bad;
    uint8_t src;
    uint8_t frame_len;
    uint8_t frame[ESCBUS_MAX_FRAME];
    escbus_maint_ack_t ack;
} peer_reply_t;

static loader_transaction_t transaction;
static uint32_t clock_us;
static uint8_t request_seq;
static uint8_t request[ESCBUS_MAX_FRAME];
static uint8_t payload[ESCBUS_MAX_PAYLOAD];
static peer_reply_t reply;

static int checks;
static int failures;

/* ---- Assertions ---- */

static void check_impl(int condition, const char *text, int line)
{
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL line %d: %s\n", line, text);
    }
}

static void check_u8(uint8_t actual, uint8_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: %u, expected %u\n",
               line, (unsigned int)actual, (unsigned int)expected);
    }
}

static void check_u16(uint16_t actual, uint16_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%04X, expected 0x%04X\n",
               line, (unsigned int)actual, (unsigned int)expected);
    }
}

static void check_u32(uint32_t actual, uint32_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%08lX, expected 0x%08lX\n",
               line, (unsigned long)actual, (unsigned long)expected);
    }
}

static void check_int(int actual, int expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: %d, expected %d\n", line, actual, expected);
    }
}

static void check_bytes(const uint8_t *actual, const uint8_t *expected,
                        uint16_t length, int line)
{
    uint16_t index;

    checks++;
    for (index = 0u; index < length; index++) {
        if (actual[index] != expected[index]) {
            failures++;
            printf("FAIL line %d: byte %u is 0x%02X, expected 0x%02X\n",
                   line, (unsigned int)index, (unsigned int)actual[index],
                   (unsigned int)expected[index]);
            return;
        }
    }
}

#define CHECK(condition) check_impl((condition) != 0, #condition, __LINE__)
#define CHECK_U8(actual, expected) check_u8((actual), (expected), __LINE__)
#define CHECK_U16(actual, expected) check_u16((actual), (expected), __LINE__)
#define CHECK_U32(actual, expected) check_u32((actual), (expected), __LINE__)
#define CHECK_INT(actual, expected) check_int((actual), (expected), __LINE__)
#define CHECK_BYTES(actual, expected, length) \
    check_bytes((actual), (expected), (length), __LINE__)

/* ---- Flash helpers: the model array is the only byte source ---- */

static uint8_t *flash_at(uint32_t address)
{
    return &transaction.model.flash[(uint32_t)(address - IAP_MODEL_FLASH_BASE)];
}

static void check_tail_preserved(int line)
{
    uint32_t address;
    uint8_t value;

    checks++;
    for (address = IAP_MODEL_PROTECTED_ADDRESS;
         address < IAP_MODEL_FLASH_END;
         address++) {
        value = transaction.model.flash[
            (uint32_t)(address - IAP_MODEL_FLASH_BASE)];
        if (value != 0xFFu) {
            failures++;
            printf("FAIL line %d: protected tail byte 0x%06lX is 0x%02X\n",
                   line, (unsigned long)address, (unsigned int)value);
            return;
        }
    }
}

#define CHECK_TAIL_PRESERVED() check_tail_preserved(__LINE__)

static void flash_image(const uint8_t *image, uint16_t length)
{
    uint16_t index;

    for (index = 0u; index < length; index++) {
        flash_at(ESCUPDATE_APP_ORIGIN)[index] = image[index];
    }
}

static void flash_manifest(uint16_t length, uint32_t crc32, uint16_t generation,
                           uint8_t committed)
{
    escupdate_manifest_t manifest;
    uint8_t raw[ESCUPDATE_MANIFEST_LEN];
    uint8_t index;

    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = length;
    manifest.crc32 = crc32;
    manifest.generation = generation;
    manifest.target_origin = ESCUPDATE_APP_ORIGIN;
    manifest.image_abi = ESCUPDATE_IMAGE_ABI;

    if (committed != 0u) {
        CHECK(escupdate_manifest_encode_committed(&manifest, raw,
                                                 ESCUPDATE_MANIFEST_LEN)
              == ESCUPDATE_OK);
    } else {
        CHECK(escupdate_manifest_encode_pending(&manifest, raw,
                                               ESCUPDATE_MANIFEST_LEN)
              == ESCUPDATE_OK);
    }
    for (index = 0u; index < ESCUPDATE_MANIFEST_LEN; index++) {
        flash_at(ESCUPDATE_APP_LIMIT)[index] = raw[index];
    }
}

/* ---- Peer (flight-controller side) encoder ---- */

static uint32_t now_us(void)
{
    return clock_us;
}

static uint8_t next_seq(void)
{
    request_seq++;
    return request_seq;
}

static uint8_t peer_build_from(uint8_t *frame, uint8_t src, uint8_t dst,
                               uint8_t type, uint8_t seq,
                               const uint8_t *data, uint8_t len)
{
    uint16_t crc;
    uint8_t index;

    frame[0] = ESCBUS_SYNC0;
    frame[1] = ESCBUS_SYNC1;
    frame[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT) | type);
    frame[3] = (uint8_t)(((src & 0x0Fu) << 4) | (dst & 0x0Fu));
    frame[4] = seq;
    frame[5] = len;
    for (index = 0u; index < len; index++) {
        frame[ESCBUS_HEADER_LEN + index] = data[index];
    }
    crc = escbus_crc16(&frame[2], (uint8_t)(4u + len));
    frame[ESCBUS_HEADER_LEN + len] = (uint8_t)(crc >> 8);
    frame[ESCBUS_HEADER_LEN + len + 1u] = (uint8_t)(crc & 0xFFu);
    return (uint8_t)(ESCBUS_HEADER_LEN + len + ESCBUS_CRC_LEN);
}

static uint8_t payload_lock(uint8_t *out, uint8_t node)
{
    out[0] = node;
    return 1u;
}

static uint8_t payload_hello(uint8_t *out, uint8_t node, const uint8_t *uid)
{
    uint8_t index;

    out[0] = node;
    for (index = 0u; index < 7u; index++) {
        out[1u + index] = uid[index];
    }
    return 8u;
}

static uint8_t payload_enter(uint8_t *out, uint8_t node, const uint8_t *uid,
                             uint16_t nonce)
{
    (void)payload_hello(out, node, uid);
    out[8] = (uint8_t)(nonce & 0xFFu);
    out[9] = (uint8_t)(nonce >> 8);
    return 10u;
}

static uint8_t payload_erase(uint8_t *out, uint16_t token, uint16_t length,
                             uint32_t crc32)
{
    out[0] = (uint8_t)(token & 0xFFu);
    out[1] = (uint8_t)(token >> 8);
    out[2] = (uint8_t)(length & 0xFFu);
    out[3] = (uint8_t)(length >> 8);
    out[4] = (uint8_t)(crc32 & 0xFFul);
    out[5] = (uint8_t)((crc32 >> 8) & 0xFFul);
    out[6] = (uint8_t)((crc32 >> 16) & 0xFFul);
    out[7] = (uint8_t)((crc32 >> 24) & 0xFFul);
    out[8] = (uint8_t)(ESCUPDATE_APP_ORIGIN & 0xFFul);
    out[9] = (uint8_t)((ESCUPDATE_APP_ORIGIN >> 8) & 0xFFul);
    out[10] = (uint8_t)((ESCUPDATE_APP_ORIGIN >> 16) & 0xFFul);
    out[11] = (uint8_t)((ESCUPDATE_APP_ORIGIN >> 24) & 0xFFul);
    out[12] = (uint8_t)(ESCUPDATE_IMAGE_ABI & 0xFFu);
    out[13] = (uint8_t)(ESCUPDATE_IMAGE_ABI >> 8);
    return ESCBUS_MAINT_ERASE_LEN;
}

static uint8_t payload_data(uint8_t *out, uint16_t token, uint16_t sequence,
                            uint32_t offset, const uint8_t *chunk,
                            uint8_t chunk_len)
{
    uint8_t index;

    out[0] = (uint8_t)(token & 0xFFu);
    out[1] = (uint8_t)(token >> 8);
    out[2] = (uint8_t)(sequence & 0xFFu);
    out[3] = (uint8_t)(sequence >> 8);
    out[4] = (uint8_t)(offset & 0xFFul);
    out[5] = (uint8_t)((offset >> 8) & 0xFFul);
    out[6] = (uint8_t)((offset >> 16) & 0xFFul);
    out[7] = chunk_len;
    for (index = 0u; index < chunk_len; index++) {
        out[8u + index] = chunk[index];
    }
    return (uint8_t)(8u + chunk_len);
}

static uint8_t payload_token(uint8_t *out, uint16_t token)
{
    out[0] = (uint8_t)(token & 0xFFu);
    out[1] = (uint8_t)(token >> 8);
    return 2u;
}

/*
 * Feed a complete frame and decode the single reply with a second real parser.
 * The reply is only valid when exactly one MAINT_ACK frame came back.
 */
static void peer_send(const uint8_t *frame, uint8_t len, uint32_t now,
                      peer_reply_t *out)
{
    escbus_rx_t rx;
    escbus_frame_t parsed;
    uint8_t buffer[ESCBUS_MAX_FRAME];
    uint8_t scratch[ESCBUS_MAX_FRAME];
    uint8_t reply_len;
    uint8_t index;

    out->count = 0u;
    out->bad = 0u;
    out->src = 0u;
    out->frame_len = 0u;
    out->ack.request = 0u;
    out->ack.status = 0u;
    out->ack.node = 0u;
    out->ack.request_seq = 0u;
    out->ack.series = 0u;
    out->ack.token = 0u;
    for (index = 0u; index < 7u; index++) {
        out->ack.uid[index] = 0u;
    }

    for (index = 0u; index < len; index++) {
        (void)loader_transaction_feed(&transaction, frame[index], now);
    }
    reply_len = loader_transaction_take_reply(&transaction, buffer,
                                             (uint8_t)ESCBUS_MAX_FRAME);
    if (reply_len == 0u) {
        return;
    }
    /* One request produces one reply; a second pending frame is a bug. */
    check_impl(loader_transaction_take_reply(&transaction, scratch,
                                             (uint8_t)ESCBUS_MAX_FRAME) == 0u,
               "more than one reply queued for one request", __LINE__);
    out->frame_len = reply_len;
    for (index = 0u; index < reply_len; index++) {
        out->frame[index] = buffer[index];
    }
    check_impl(reply_len == (uint8_t)(ESCBUS_HEADER_LEN + ESCBUS_MAINT_ACK_LEN
                                      + ESCBUS_CRC_LEN),
               "reply length is not one ACK frame", __LINE__);

    escbus_rx_reset(&rx);
    for (index = 0u; index < reply_len; index++) {
        if (escbus_feed(&rx, buffer[index], &parsed, ESCBUS_ADDR_FC)
            == ESCBUS_OK) {
            out->count++;
            out->src = parsed.src;
            if (parsed.type != ESCBUS_TYPE_MAINT_ACK
                || parsed.dst != ESCBUS_ADDR_FC
                || parsed.len != ESCBUS_MAINT_ACK_LEN) {
                out->bad = 1u;
                return;
            }
            if (escbus_maint_decode_ack(parsed.payload, parsed.len, &out->ack)
                == 0u) {
                out->bad = 1u;
                return;
            }
        }
    }
    if (out->count != 1u) {
        out->bad = 1u;
        return;
    }
    /* The ACK must be matchable against the request it answers. */
    check_impl(out->ack.request_seq == frame[4],
               "ACK request_seq does not echo the request SEQ", __LINE__);
    check_impl(out->frame[4] == frame[4],
               "ACK frame SEQ does not echo the request SEQ", __LINE__);
    check_impl(out->ack.node == out->src,
               "ACK node field differs from the frame src", __LINE__);
    check_impl(out->ack.request == (uint8_t)(frame[2] & 0x3Fu),
               "ACK request TYPE differs from the request TYPE", __LINE__);
}

static void peer_exchange(uint8_t type, uint8_t dst, uint8_t payload_len,
                          uint32_t now, peer_reply_t *out)
{
    uint8_t len;

    len = peer_build_from(request, ESCBUS_ADDR_FC, dst, type, next_seq(),
                          payload, payload_len);
    peer_send(request, len, now, out);
}

/* ---- Scenario helpers ---- */

static void txn_start(void)
{
    clock_us = 0ul;
    request_seq = 0u;
    loader_transaction_init(&transaction, local_uid, LOCAL_NODE, clock_us);
}

static uint16_t open_session(uint16_t nonce, uint32_t now)
{
    uint8_t len;

    /* Documented flow: LOCK, then the HELLO identity probe, then ENTER. */
    len = payload_lock(payload, LOCAL_NODE);
    peer_exchange(ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, len, now, &reply);
    if (reply.count != 1u
        || reply.ack.status != ESCBUS_MAINT_STATUS_ACCEPTED) {
        return 0u;
    }
    len = payload_hello(payload, LOCAL_NODE, local_uid);
    peer_exchange(ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, len, now, &reply);
    if (reply.count != 1u
        || reply.ack.status != ESCBUS_MAINT_STATUS_ACCEPTED) {
        return 0u;
    }
    len = payload_enter(payload, LOCAL_NODE, local_uid, nonce);
    peer_exchange(ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, len, now, &reply);
    if (reply.count != 1u
        || reply.ack.status != ESCBUS_MAINT_STATUS_ACCEPTED) {
        return 0u;
    }
    return reply.ack.token;
}

static uint8_t peer_erase(uint16_t token, uint16_t length, uint32_t crc32,
                          uint32_t now, peer_reply_t *out)
{
    uint8_t len;

    len = payload_erase(payload, token, length, crc32);
    peer_exchange(ESCBUS_TYPE_MAINT_ERASE, LOCAL_NODE, len, now, out);
    return out->ack.status;
}

static uint8_t peer_data(uint16_t token, uint16_t sequence, uint32_t offset,
                         const uint8_t *chunk, uint8_t chunk_len, uint32_t now,
                         peer_reply_t *out)
{
    uint8_t len;

    len = payload_data(payload, token, sequence, offset, chunk, chunk_len);
    peer_exchange(ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, len, now, out);
    return out->ack.status;
}

static uint8_t peer_verify(uint16_t token, uint32_t now, peer_reply_t *out)
{
    uint8_t len;

    len = payload_token(payload, token);
    peer_exchange(ESCBUS_TYPE_MAINT_VERIFY, LOCAL_NODE, len, now, out);
    /* The gate answers VERIFY as progress and the poll loop drives the read and
     * the manifest commit, which answers the same request again. */
    if (out->ack.status == ESCBUS_MAINT_STATUS_ACCEPTED
        && escupdate_maint_adapter_verify_step(&out->ack)
            == ESCUPDATE_MAINT_ADAPTER_ACK) {
        return out->ack.status;
    }
    return out->ack.status;
}

static uint8_t peer_run(uint16_t token, uint32_t now, peer_reply_t *out)
{
    uint8_t len;

    len = payload_token(payload, token);
    peer_exchange(ESCBUS_TYPE_MAINT_RUN, LOCAL_NODE, len, now, out);
    return out->ack.status;
}

static uint8_t send_image_chunks(uint16_t token, const uint8_t *image,
                                 uint32_t now)
{
    uint16_t chunk;
    uint16_t offset;
    uint16_t sequence;
    uint8_t status;

    offset = 0u;
    sequence = 1u;
    while (offset < IMAGE_LENGTH) {
        chunk = (uint16_t)(IMAGE_LENGTH - offset);
        if (chunk > (uint16_t)ESCBUS_MAINT_DATA_MAX_CHUNK) {
            chunk = (uint16_t)ESCBUS_MAINT_DATA_MAX_CHUNK;
        }
        status = peer_data(token, sequence, (uint32_t)offset,
                           &image[offset], (uint8_t)chunk, now, &reply);
        if (status != ESCBUS_MAINT_STATUS_ACCEPTED) {
            return 0u;
        }
        offset = (uint16_t)(offset + chunk);
        sequence++;
    }
    return 1u;
}

/* LOCK+HELLO+ENTER+ERASE+DATA*all+VERIFY+RUN over wire bytes; 1 on success. */
static uint8_t send_remaining_chunks(uint16_t token, const uint8_t *image,
                                     uint16_t start_offset,
                                     uint16_t start_sequence, uint32_t now)
{
    uint16_t chunk;
    uint16_t offset;
    uint16_t sequence;
    uint8_t status;

    offset = start_offset;
    sequence = start_sequence;
    while (offset < IMAGE_LENGTH) {
        chunk = (uint16_t)(IMAGE_LENGTH - offset);
        if (chunk > (uint16_t)ESCBUS_MAINT_DATA_MAX_CHUNK) {
            chunk = (uint16_t)ESCBUS_MAINT_DATA_MAX_CHUNK;
        }
        status = peer_data(token, sequence, (uint32_t)offset,
                           &image[offset], (uint8_t)chunk, now, &reply);
        if (status != ESCBUS_MAINT_STATUS_ACCEPTED) {
            return 0u;
        }
        offset = (uint16_t)(offset + chunk);
        sequence++;
    }
    return 1u;
}

static uint8_t full_update(const uint8_t *image, uint16_t nonce, uint32_t now)
{
    uint16_t token;
    uint32_t crc32;

    crc32 = escupdate_crc32(image, IMAGE_LENGTH);
    token = open_session(nonce, now);
    if (token == 0u) {
        return 0u;
    }
    if (peer_erase(token, IMAGE_LENGTH, crc32, now, &reply)
        != ESCBUS_MAINT_STATUS_ACCEPTED) {
        return 0u;
    }
    if (send_image_chunks(token, image, now) == 0u) {
        return 0u;
    }
    if (peer_verify(token, now, &reply) != ESCBUS_MAINT_STATUS_VERIFIED) {
        return 0u;
    }
    if (peer_run(token, now, &reply) != ESCBUS_MAINT_STATUS_COMMITTED) {
        return 0u;
    }
    return 1u;
}

/* ---- Tests ---- */

static void test_idle_high_deadline(void)
{
    uint8_t len;

    /* No byte ever arrives: the scheduled poll must expire the window. */
    txn_start();
    CHECK_U8(loader_transaction_poll(&transaction, 0ul), BOOT_WINDOW_WAITING);
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE - 1ul),
             BOOT_WINDOW_WAITING);
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE + 5000ul),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);
    CHECK_U8(loader_transaction_telemetry_allowed(&transaction), 0u);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);

    /* BOOT_LOADER only means "stay in the loader": the maintenance stream is
     * still served there, and the window decision does not change. */
    len = payload_lock(payload, LOCAL_NODE);
    peer_exchange(ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, len,
                  BOOT_DEADLINE + 6000ul, &reply);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE + 6000ul),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);

    /* A committed image at the deadline is the only BOOT_APP case, and that
     * decision is final: no later frame is parsed or answered. */
    txn_start();
    flash_image(image_a, (uint16_t)IMAGE_LENGTH);
    flash_manifest((uint16_t)IMAGE_LENGTH,
                   escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH), 1u, 1u);
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_APP);
    len = payload_lock(payload, LOCAL_NODE);
    peer_exchange(ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, len,
                  BOOT_DEADLINE + 6000ul, &reply);
    CHECK_U8(reply.count, 0u);
    len = payload_hello(payload, LOCAL_NODE, local_uid);
    peer_exchange(ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, len,
                  BOOT_DEADLINE + 6000ul, &reply);
    CHECK_U8(reply.count, 0u);
    len = payload_enter(payload, LOCAL_NODE, local_uid, SESSION_NONCE);
    peer_exchange(ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, len,
                  BOOT_DEADLINE + 6000ul, &reply);
    CHECK_U8(reply.count, 0u);
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE + 6000ul),
             BOOT_WINDOW_BOOT_APP);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);

    /* A pending (torn) record is not bootable. */
    txn_start();
    flash_image(image_a, (uint16_t)IMAGE_LENGTH);
    flash_manifest((uint16_t)IMAGE_LENGTH,
                   escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH), 1u, 0u);
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);

    /* A committed record whose image no longer matches its CRC is not
     * bootable.  The read-status separation itself (failed/partial read is not
     * a boot permission) is covered by test_escupdate_boot_window.c, where the
     * read callback can fail deterministically. */
    txn_start();
    flash_image(image_a, (uint16_t)IMAGE_LENGTH);
    flash_manifest((uint16_t)IMAGE_LENGTH,
                   escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH), 1u, 1u);
    flash_at(ESCUPDATE_APP_ORIGIN)[7] = (uint8_t)(image_a[7] ^ 0x01u);
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);
}

/*
 * BOOT_LOADER means "stay in the loader", not "stop listening": with no
 * committed image the window expires, and the whole maintenance sequence must
 * still be possible afterwards.  RUN stays a model-level permission and never
 * turns the decision into BOOT_APP; a later reboot that finds the committed
 * image does, and that decision is final.
 */
static void test_loader_maintenance_after_deadline(void)
{
    uint16_t token;
    uint32_t crc32;
    uint32_t late;

    late = (uint32_t)(BOOT_DEADLINE + 5000ul);
    crc32 = escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH);

    txn_start();
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);

    /* LOCK, HELLO and ENTER are all sent past the deadline. */
    token = open_session(SESSION_NONCE, late);
    CHECK(token != 0u);
    CHECK_U8(loader_transaction_poll(&transaction, late),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);

    CHECK_U8(peer_erase(token, IMAGE_LENGTH, crc32, late, &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(send_image_chunks(token, image_a, late), 1u);
    CHECK_U8(peer_verify(token, late, &reply),
             ESCBUS_MAINT_STATUS_VERIFIED);
    /* VERIFIED is not a start permission; only the COMMITTED RUN reply is. */
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);
    CHECK_U8(peer_run(token, late, &reply), ESCBUS_MAINT_STATUS_COMMITTED);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 1u);

    /* RUN is a permission, not a jump: the decision stays BOOT_LOADER. */
    CHECK_U8(loader_transaction_poll(&transaction, late),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_BYTES(flash_at(ESCUPDATE_APP_ORIGIN), image_a,
                (uint16_t)IMAGE_LENGTH);
    CHECK_TAIL_PRESERVED();

    /* A reboot now finds the committed image, decides BOOT_APP, and that
     * decision is final: no maintenance frame is answered any more. */
    loader_transaction_power_cycle(&transaction, late);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);
    CHECK_U8(loader_transaction_poll(&transaction, late + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_APP);
    token = open_session(SECOND_NONCE, late + BOOT_DEADLINE);
    CHECK(token == 0u);
    CHECK_U8(loader_transaction_poll(&transaction, late + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_APP);
}

static void test_identity_and_frame_hygiene(void)
{
    uint8_t len;
    uint8_t index;
    uint16_t frames_before;

    txn_start();

    /* HELLO is answered before any lock and carries the UID, no token. */
    len = payload_hello(payload, LOCAL_NODE, local_uid);
    peer_exchange(ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.bad, 0u);
    CHECK_U8(reply.src, LOCAL_NODE);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_HELLO);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.node, LOCAL_NODE);
    CHECK_U8(reply.ack.series, 0u);
    CHECK_U16(reply.ack.token, 0u);
    CHECK_BYTES(reply.ack.uid, local_uid, 7u);
    CHECK_U8(reply.frame[0], ESCBUS_SYNC0);
    CHECK_U8(reply.frame[1], ESCBUS_SYNC1);
    CHECK_U8((uint8_t)(reply.frame[2] & 0x3Fu), ESCBUS_TYPE_MAINT_ACK);
    CHECK_U8(reply.frame[5], ESCBUS_MAINT_ACK_LEN);

    /* A wrong UID is refused and never echoed back. */
    len = payload_hello(payload, LOCAL_NODE, other_uid);
    peer_exchange(ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_UID);
    CHECK_U16(reply.ack.token, 0u);
    for (index = 0u; index < 7u; index++) {
        CHECK_U8(reply.ack.uid[index], 0u);
    }

    /* Payload node and header dst must agree. */
    len = payload_hello(payload, OTHER_NODE, local_uid);
    peer_exchange(ESCBUS_TYPE_MAINT_HELLO, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_NODE);
    CHECK_U16(reply.ack.token, 0u);

    /* Another node's traffic is not answered at all. */
    len = payload_lock(payload, OTHER_NODE);
    peer_exchange(ESCBUS_TYPE_MAINT_LOCK, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_WAITING);

    /* There is no broadcast maintenance request. */
    len = payload_lock(payload, LOCAL_NODE);
    peer_exchange(ESCBUS_TYPE_MAINT_LOCK, ESCBUS_ADDR_BROADCAST, len, now_us(),
                  &reply);
    CHECK_U8(reply.count, 0u);

    /* R30 loopback (src == local) is dropped silently and counted. */
    len = peer_build_from(request, LOCAL_NODE, LOCAL_NODE,
                          ESCBUS_TYPE_MAINT_LOCK, next_seq(), payload,
                          payload_lock(payload, LOCAL_NODE));
    peer_send(request, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);
    CHECK_U16(transaction.rx.frames_self, 1u);

    /* A bad CRC never reaches the gate. */
    len = peer_build_from(request, ESCBUS_ADDR_FC, LOCAL_NODE,
                          ESCBUS_TYPE_MAINT_HELLO, next_seq(), payload,
                          payload_hello(payload, LOCAL_NODE, local_uid));
    request[ESCBUS_HEADER_LEN] = (uint8_t)(request[ESCBUS_HEADER_LEN] ^ 0xFFu);
    peer_send(request, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);
    CHECK_U16(transaction.rx.frames_bad_crc, 1u);

    /* Compact CTRL bytes have no TYPE/dst/LEN and cannot reach this path.  A
     * compact-only node therefore cannot receive maintenance at all; whether
     * the two formats can share one byte stream stays open (protocol section
     * 6.4.7) and is not claimed here. */
    frames_before = transaction.rx.frames_ok;
    request[0] = ESCBUS_COMPACT_SYNC0;
    request[1] = ESCBUS_COMPACT_SYNC1;
    for (index = 2u; index < ESCBUS_COMPACT_FRAME_LEN; index++) {
        request[index] = (uint8_t)(index * 7u);
    }
    peer_send(request, ESCBUS_COMPACT_FRAME_LEN, now_us(), &reply);
    CHECK_U8(reply.count, 0u);
    CHECK_U16(transaction.rx.frames_ok, frames_before);

    /* A normal CTRL frame (ARM + throttle) is not a maintenance request: it is
     * ignored, no reply is produced and the maintenance gate is untouched. */
    payload[0] = 0x01u;      /* ARM */
    payload[1] = 0xFFu;      /* full-scale throttle for this node */
    for (index = 2u; index < ESCBUS_CTRL_PAYLOAD_LEN; index++) {
        payload[index] = 0xFFu;
    }
    peer_exchange(ESCBUS_TYPE_CTRL, LOCAL_NODE, ESCBUS_CTRL_PAYLOAD_LEN,
                  now_us(), &reply);
    CHECK_U8(reply.count, 0u);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_WAITING);

    /* A MAINT_ACK arriving from the flight controller is not a request. */
    len = peer_build_from(request, ESCBUS_ADDR_FC, LOCAL_NODE,
                          ESCBUS_TYPE_MAINT_ACK, next_seq(), payload,
                          ESCBUS_MAINT_ACK_LEN);
    peer_send(request, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_WAITING);
}

static void test_enter_gate_and_hold(void)
{
    uint8_t len;

    txn_start();

    /* ENTER before LOCK cannot hold the loader. */
    len = payload_enter(payload, LOCAL_NODE, local_uid, SESSION_NONCE);
    peer_exchange(ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_WAITING);

    /* LOCK is the barrier: acknowledged, but it does not hold the window. */
    len = payload_lock(payload, LOCAL_NODE);
    peer_exchange(ESCBUS_TYPE_MAINT_LOCK, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.node, LOCAL_NODE);
    CHECK_U16(reply.ack.token, 0u);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_WAITING);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);

    /* A wrong UID is refused and does not hold. */
    len = payload_enter(payload, LOCAL_NODE, other_uid, SESSION_NONCE);
    peer_exchange(ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_UID);
    CHECK_U16(reply.ack.token, 0u);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_WAITING);

    /* A zero nonce is refused. */
    len = payload_enter(payload, LOCAL_NODE, local_uid, 0u);
    peer_exchange(ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_NONCE);
    CHECK_U16(reply.ack.token, 0u);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_WAITING);

    /* The accepted ENTER holds the loader and issues a nonzero token. */
    len = payload_enter(payload, LOCAL_NODE, local_uid, SESSION_NONCE);
    peer_exchange(ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK(reply.ack.token != 0u);
    CHECK_BYTES(reply.ack.uid, local_uid, 7u);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_HELD);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);

    /* The same nonce again is refused by the session, not re-held. */
    len = payload_enter(payload, LOCAL_NODE, local_uid, SESSION_NONCE);
    peer_exchange(ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_HELD);

    /* EXIT without an update is the only route back to NORMAL control. */
    len = 0u;
    peer_exchange(ESCBUS_TYPE_MAINT_EXIT, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 1u);
    CHECK_U8(loader_transaction_telemetry_allowed(&transaction), 1u);
    CHECK_U8(loader_transaction_force_zero(&transaction), 0u);

    /* Normal control does not accept update commands. */
    CHECK_U8(peer_erase(0x1234u, (uint16_t)IMAGE_LENGTH,
                        escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH),
                        now_us(), &reply), ESCBUS_MAINT_ERR_STATE);

    /* Re-entering maintenance needs a new LOCK barrier first. */
    len = payload_enter(payload, LOCAL_NODE, local_uid, SECOND_NONCE);
    peer_exchange(ESCBUS_TYPE_MAINT_ENTER, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 1u);
}

static void test_non_target_silence(void)
{
    uint8_t len;

    txn_start();

    len = payload_lock(payload, OTHER_NODE);
    peer_exchange(ESCBUS_TYPE_MAINT_LOCK, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);

    len = payload_hello(payload, OTHER_NODE, local_uid);
    peer_exchange(ESCBUS_TYPE_MAINT_HELLO, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);

    len = payload_enter(payload, OTHER_NODE, local_uid, SESSION_NONCE);
    peer_exchange(ESCBUS_TYPE_MAINT_ENTER, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);

    len = payload_erase(payload, 0x1111u, (uint16_t)IMAGE_LENGTH, 0ul);
    peer_exchange(ESCBUS_TYPE_MAINT_ERASE, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);

    len = payload_data(payload, 0x1111u, 1u, 0ul, image_a, FIRST_CHUNK);
    peer_exchange(ESCBUS_TYPE_MAINT_DATA, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);

    len = payload_token(payload, 0x1111u);
    peer_exchange(ESCBUS_TYPE_MAINT_VERIFY, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);
    peer_exchange(ESCBUS_TYPE_MAINT_RUN, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);

    len = 0u;
    peer_exchange(ESCBUS_TYPE_MAINT_ABORT, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);
    peer_exchange(ESCBUS_TYPE_MAINT_EXIT, OTHER_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);

    /* None of it held the window, so the deadline still decides. */
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_WAITING);
    CHECK_U8(loader_transaction_poll(&transaction, BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
}

static void test_update_transaction(void)
{
    escupdate_manifest_t manifest;
    uint16_t token;
    uint32_t crc32;
    uint32_t written;
    uint8_t status;

    txn_start();
    crc32 = escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH);

    token = open_session(SESSION_NONCE, now_us());
    CHECK(token != 0u);

    status = peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32, now_us(), &reply);
    CHECK_U8(status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ERASE);
    CHECK_U16(reply.ack.token, token);
    CHECK_U8(reply.ack.series, 0u);
    /* The manifest page plus every application page were erased. */
    CHECK_U32(transaction.model.erase_pages_ok, APP_PAGES + 1ul);
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[ESCUPDATE_MANIFEST_COMMIT_OFFSET], 0xFFu);
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u], 0xFFu);
    /* The pending record is the only programmed data so far. */
    written = transaction.model.programmed_bytes;

    /* DATA sequence starts at 1 on the wire; series echoes it. */
    status = peer_data(token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply);
    CHECK_U8(status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.series, 1u);
    CHECK_U16(reply.ack.token, token);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_DATA);
    CHECK_U32(transaction.model.programmed_bytes,
              written + (uint32_t)FIRST_CHUNK);

    status = peer_data(token, 2u, (uint32_t)FIRST_CHUNK, image_a + FIRST_CHUNK,
                       SECOND_CHUNK, now_us(), &reply);
    CHECK_U8(status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.series, 2u);
    CHECK_U32(transaction.model.programmed_bytes,
              written + (uint32_t)(FIRST_CHUNK + SECOND_CHUNK));

    status = peer_data(token, 3u, (uint32_t)(FIRST_CHUNK + SECOND_CHUNK),
                       image_a + FIRST_CHUNK + SECOND_CHUNK, THIRD_CHUNK,
                       now_us(), &reply);
    CHECK_U8(status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.series, 3u);
    written = transaction.model.programmed_bytes;
    CHECK_U8(send_remaining_chunks(token, image_a,
                                   (uint16_t)(FIRST_CHUNK + SECOND_CHUNK
                                              + THIRD_CHUNK),
                                   4u, now_us()), 1u);
    CHECK_U32(transaction.model.programmed_bytes,
              written + (uint32_t)(IMAGE_LENGTH - FIRST_CHUNK
                                   - SECOND_CHUNK - THIRD_CHUNK));
    CHECK_BYTES(flash_at(ESCUPDATE_APP_ORIGIN), image_a,
                (uint16_t)IMAGE_LENGTH);

    /* VERIFY is the operation that commits, so it returns VERIFIED. */
    status = peer_verify(token, now_us(), &reply);
    CHECK_U8(status, ESCBUS_MAINT_STATUS_VERIFIED);
    CHECK_U16(reply.ack.token, token);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_VERIFY);
    /* VERIFIED alone is not a start permission. */
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);

    CHECK(escupdate_manifest_decode(flash_at(ESCUPDATE_APP_LIMIT),
                                    ESCUPDATE_MANIFEST_LEN,
                                    &manifest) == ESCUPDATE_OK);
    CHECK_U32(manifest.magic, ESCUPDATE_MANIFEST_MAGIC);
    CHECK_U16(manifest.abi, ESCUPDATE_MANIFEST_ABI);
    CHECK_U16(manifest.image_length, (uint16_t)IMAGE_LENGTH);
    CHECK_U32(manifest.crc32, crc32);
    CHECK_U16(manifest.generation, 1u);
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[ESCUPDATE_MANIFEST_COMMIT_OFFSET], 0x5Au);
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u], 0xA5u);

    /* RUN is a model-level permission only; nothing jumps. */
    status = peer_run(token, now_us(), &reply);
    CHECK_U8(status, ESCBUS_MAINT_STATUS_COMMITTED);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_RUN);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    /* A RUN reply does not turn into a boot decision: the window stays held. */
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_HELD);

    /* The tail is untouched and the model refuses to address it. */
    CHECK_TAIL_PRESERVED();
    CHECK_INT(iap_erase_page(&transaction.model, IAP_MODEL_PROTECTED_ADDRESS),
              IAP_ERR_PROTECTED);
    CHECK_INT(iap_write_chunk(&transaction.model, IAP_MODEL_PROTECTED_ADDRESS,
                              image_a, 8u), IAP_ERR_PROTECTED);
    CHECK_TAIL_PRESERVED();

    /* Reboot: the committed image is the only bootable outcome. */
    loader_transaction_power_cycle(&transaction, now_us());
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_APP);
}

/*
 * Commit-marker uncertainty: the marker program is durable, its readback
 * fails.  The live VERIFY reply must not be VERIFIED/COMMITTED, the same
 * session must not replay into any durable callback, and an independent boot
 * must decide from the bytes actually on flash.
 */
static void test_commit_readback_uncertainty(void)
{
    escupdate_manifest_t manifest;
    uint16_t token;
    uint32_t crc32;
    uint32_t programmed_after;
    uint32_t erased_after;

    txn_start();
    crc32 = escupdate_crc32(image_a, IMAGE_LENGTH);
    token = open_session(SESSION_NONCE, now_us());
    CHECK(token != 0u);
    CHECK_U8(peer_erase(token, IMAGE_LENGTH, crc32, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(send_image_chunks(token, image_a, now_us()), 1u);

    /* Four reads succeed (identity, reset, pending record, full-image CRC);
     * the marker program succeeds; its readback is the next read and fails. */
    iap_model_fail_reads_after(&transaction.model, 5ul);
    CHECK_U8(peer_verify(token, now_us(), &reply),
             ESCBUS_MAINT_ERR_MANIFEST);
    CHECK_U8(reply.ack.status != ESCBUS_MAINT_STATUS_VERIFIED, 1u);
    CHECK_U8(reply.ack.status != ESCBUS_MAINT_STATUS_COMMITTED, 1u);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);

    /* The marker itself did become durable; only the confirmation is unknown. */
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[ESCUPDATE_MANIFEST_COMMIT_OFFSET],
             0x5Au);
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[
                 ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u], 0xA5u);
    CHECK(escupdate_manifest_decode(flash_at(ESCUPDATE_APP_LIMIT),
                                    ESCUPDATE_MANIFEST_LEN,
                                    &manifest) == ESCUPDATE_OK);
    CHECK_U32(manifest.crc32, crc32);

    programmed_after = transaction.model.programmed_bytes;
    erased_after = transaction.model.erase_pages_ok;
    iap_model_faults_clear(&transaction.model);

    /* The session is locked: no RUN, VERIFY, ERASE or DATA replay reaches a
     * durable callback. */
    CHECK_U8(peer_run(token, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(peer_verify(token, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(peer_erase(token, IMAGE_LENGTH, crc32, now_us(), &reply),
             ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(peer_data(token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply),
             ESCBUS_MAINT_ERR_STATE);
    CHECK_U32(transaction.model.programmed_bytes, programmed_after);
    CHECK_U32(transaction.model.erase_pages_ok, erased_after);

    /* Independent boot: the durable marker plus the intact image boots; a
     * later corruption is judged only from flash and stays in the loader. */
    loader_transaction_power_cycle(&transaction, now_us());
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_APP);

    loader_transaction_power_cycle(&transaction, now_us());
    flash_at(ESCUPDATE_APP_ORIGIN)[4] =
        (uint8_t)(flash_at(ESCUPDATE_APP_ORIGIN)[4] ^ 0x01u);
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);
}

static void test_command_guards(void)
{
    uint16_t token;
    uint32_t crc32;
    uint8_t len;

    txn_start();
    crc32 = escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH);
    token = open_session(SESSION_NONCE, now_us());
    CHECK(token != 0u);

    /* VERIFY and RUN before anything was received are refused. */
    CHECK_U8(peer_verify(token, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(peer_run(token, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);

    /* ERASE admission: token, zero length and oversized length. */
    CHECK_U8(peer_erase((uint16_t)(token + 1u), (uint16_t)IMAGE_LENGTH, crc32,
                        now_us(), &reply), ESCBUS_MAINT_ERR_TOKEN);
    CHECK_U8(peer_erase(token, 0u, crc32, now_us(), &reply),
             ESCBUS_MAINT_ERR_LENGTH);
    CHECK_U8(peer_erase(token, (uint16_t)(ESCUPDATE_MAX_IMAGE_BYTES + 1u),
                        crc32, now_us(), &reply), ESCBUS_MAINT_ERR_LENGTH);
    CHECK_U8(peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);

    /* DATA admission: sequence, offset, token and length. */
    CHECK_U8(peer_data(token, 2u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply),
             ESCBUS_MAINT_ERR_SEQUENCE);
    CHECK_U8(peer_data(token, 1u, (uint32_t)FIRST_CHUNK, image_a, FIRST_CHUNK,
                       now_us(), &reply), ESCBUS_MAINT_ERR_OFFSET);
    CHECK_U8(peer_data((uint16_t)(token + 1u), 1u, 0ul, image_a, FIRST_CHUNK,
                       now_us(), &reply), ESCBUS_MAINT_ERR_TOKEN);

    /* A zero chunk length and a LEN/chunk_len mismatch are dropped silently. */
    len = payload_data(payload, token, 1u, 0ul, image_a, 0u);
    peer_exchange(ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);
    len = payload_data(payload, token, 1u, 0ul, image_a, FIRST_CHUNK);
    len = (uint8_t)(len - 1u);
    peer_exchange(ESCBUS_TYPE_MAINT_DATA, LOCAL_NODE, len, now_us(), &reply);
    CHECK_U8(reply.count, 0u);

    /* A partial image cannot be verified or run. */
    CHECK_U8(peer_data(token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(peer_verify(token, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(peer_run(token, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);
}

static void test_crc_mismatch_locks(void)
{
    uint16_t token;
    uint32_t crc32;
    uint32_t wrong_crc32;

    txn_start();
    crc32 = escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH);
    wrong_crc32 = (uint32_t)(crc32 ^ 0x00000001ul);

    token = open_session(SESSION_NONCE, now_us());
    CHECK(token != 0u);
    CHECK_U8(peer_erase(token, IMAGE_LENGTH, wrong_crc32, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(send_image_chunks(token, image_a, now_us()), 1u);

    /* The readback CRC does not match the declared CRC: fail closed. */
    CHECK_U8(peer_verify(token, now_us(), &reply), ESCBUS_MAINT_ERR_CRC);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);

    /* The old token cannot continue after the failure. */
    CHECK_U8(peer_data(token, 4u, (uint32_t)IMAGE_LENGTH, image_a, 4u, now_us(),
                       &reply), ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(peer_run(token, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);

    /* A pending record with the wrong CRC is not bootable. */
    loader_transaction_power_cycle(&transaction, now_us());
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_TAIL_PRESERVED();
}

static void test_durable_ack(void)
{
    uint16_t token;
    uint32_t crc32;
    uint32_t written;
    uint8_t status;

    crc32 = escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH);

    /* A refused erase is never acknowledged as accepted. */
    txn_start();
    token = open_session(SESSION_NONCE, now_us());
    CHECK(token != 0u);
    iap_model_cut_erases_after(&transaction.model, 0ul);
    status = peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32, now_us(), &reply);
    CHECK(status != ESCBUS_MAINT_STATUS_ACCEPTED);
    /* A torn erase is a failed durable operation, not a state violation. */
    CHECK_U8(status, ESCBUS_MAINT_ERR_IO);
    CHECK_U32(transaction.model.erase_pages_ok, 0ul);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);
    /* Nothing was invalidated, so no pending record was written. */
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[0], 0xFFu);
    CHECK_U8(peer_data(token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply),
             ESCBUS_MAINT_ERR_STATE);

    /* A torn chunk write is never acknowledged as accepted. */
    iap_model_faults_clear(&transaction.model);
    token = open_session(SECOND_NONCE, now_us());
    CHECK(token != 0u);
    CHECK_U8(peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);
    written = transaction.model.programmed_bytes;
    iap_model_cut_writes_after(&transaction.model, 3ul);
    status = peer_data(token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply);
    CHECK(status != ESCBUS_MAINT_STATUS_ACCEPTED);
    /* A torn chunk write is a failed durable operation, not a state error. */
    CHECK_U8(status, ESCBUS_MAINT_ERR_IO);
    CHECK_U32(transaction.model.programmed_bytes, written + 3ul);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(peer_data(token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply),
             ESCBUS_MAINT_ERR_STATE);

    /* A failed readback is a failed write even when the bytes landed. */
    iap_model_faults_clear(&transaction.model);
    token = open_session(THIRD_NONCE, now_us());
    CHECK(token != 0u);
    CHECK_U8(peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);
    written = transaction.model.programmed_bytes;
    iap_model_fail_reads_after(&transaction.model, 0ul);
    status = peer_data(token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply);
    CHECK(status != ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U32(transaction.model.programmed_bytes,
              written + (uint32_t)FIRST_CHUNK);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    iap_model_faults_clear(&transaction.model);
}

static void test_power_loss_and_timeout(void)
{
    uint16_t token;
    uint16_t second_token;
    uint32_t crc32;

    crc32 = escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH);

    /* Reboot in the middle of an update. */
    txn_start();
    token = open_session(SESSION_NONCE, now_us());
    CHECK(token != 0u);
    CHECK_U8(peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(peer_data(token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);

    loader_transaction_power_cycle(&transaction, now_us());
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);
    CHECK_U8(transaction.model.invalidation_confirmed, 0u);
    /* The RAM counters and the permission latch reset; flash bytes survive. */
    CHECK_U32(transaction.model.programmed_bytes, 0ul);
    CHECK_BYTES(flash_at(ESCUPDATE_APP_ORIGIN), image_a, (uint16_t)FIRST_CHUNK);
    CHECK_U8(peer_data(token, 2u, (uint32_t)FIRST_CHUNK, image_a + FIRST_CHUNK,
                       SECOND_CHUNK, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);
    CHECK_U32(transaction.model.programmed_bytes, 0ul);
    CHECK_U8(loader_transaction_poll(&transaction, now_us()),
             BOOT_WINDOW_WAITING);
    /* The half-written image is not bootable: no committed record exists. */
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_TAIL_PRESERVED();

    /* A link timeout keeps the lock and refuses the rest of the session. */
    txn_start();
    token = open_session(SESSION_NONCE, now_us());
    CHECK(token != 0u);
    CHECK_U8(peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(peer_data(token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(), &reply),
             ESCBUS_MAINT_STATUS_ACCEPTED);
    loader_transaction_link_lost(&transaction);
    CHECK_U8(loader_transaction_force_zero(&transaction), 1u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);
    CHECK_U8(peer_data(token, 2u, (uint32_t)FIRST_CHUNK, image_a + FIRST_CHUNK,
                       SECOND_CHUNK, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);
    CHECK_U8(peer_run(token, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);

    /* Only a fresh handshake restores the maintenance session. */
    second_token = open_session(SECOND_NONCE, now_us());
    CHECK(second_token != 0u);
    CHECK_U8(loader_transaction_normal_allowed(&transaction), 0u);
    CHECK_U8(peer_erase(second_token, (uint16_t)IMAGE_LENGTH, crc32, now_us(),
                        &reply), ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(peer_data(second_token, 1u, 0ul, image_a, FIRST_CHUNK, now_us(),
                       &reply), ESCBUS_MAINT_STATUS_ACCEPTED);
}

static void test_torn_manifest(void)
{
    uint16_t token;
    uint32_t crc32_a;
    uint32_t crc32_b;
    escupdate_manifest_t manifest;

    crc32_a = escupdate_crc32(image_a, (uint16_t)IMAGE_LENGTH);
    crc32_b = escupdate_crc32(image_b, (uint16_t)IMAGE_LENGTH);

    /* Scenario A: the failure happens before the manifest page is erased, so
     * the previous committed image survives. */
    txn_start();
    CHECK_U8(full_update(image_a, SESSION_NONCE, now_us()), 1u);
    loader_transaction_power_cycle(&transaction, now_us());
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_APP);

    /* A latched boot decision ends the window, so the next session needs a
     * reset first; then the failed erase must keep the old image bootable. */
    loader_transaction_power_cycle(&transaction, now_us());
    token = open_session(SECOND_NONCE, now_us());
    CHECK(token != 0u);
    iap_model_cut_erases_after(&transaction.model, 0ul);
    CHECK_U8(peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32_b, now_us(),
                        &reply), ESCBUS_MAINT_ERR_IO);
    iap_model_faults_clear(&transaction.model);
    loader_transaction_power_cycle(&transaction, now_us());
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_APP);
    CHECK(escupdate_manifest_decode(flash_at(ESCUPDATE_APP_LIMIT),
                                    ESCUPDATE_MANIFEST_LEN,
                                    &manifest) == ESCUPDATE_OK);
    CHECK_U32(manifest.crc32, crc32_a);
    CHECK_BYTES(flash_at(ESCUPDATE_APP_ORIGIN), image_a,
                (uint16_t)IMAGE_LENGTH);
    CHECK_TAIL_PRESERVED();

    /* Scenario B: the invalidation is durable but the app erase is torn, so no
     * committed record remains and the loader must stay in place. */
    txn_start();
    CHECK_U8(full_update(image_a, SESSION_NONCE, now_us()), 1u);
    loader_transaction_power_cycle(&transaction, now_us());
    token = open_session(SECOND_NONCE, now_us());
    CHECK(token != 0u);
    iap_model_cut_erases_after(&transaction.model, 1ul);
    CHECK_U8(peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32_b, now_us(),
                        &reply), ESCBUS_MAINT_ERR_IO);
    iap_model_faults_clear(&transaction.model);
    loader_transaction_power_cycle(&transaction, now_us());
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK(escupdate_manifest_decode(flash_at(ESCUPDATE_APP_LIMIT),
                                    ESCUPDATE_MANIFEST_LEN,
                                    &manifest) == ESCUPDATE_ERR_MANIFEST);
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[ESCUPDATE_MANIFEST_COMMIT_OFFSET], 0xFFu);
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u], 0xFFu);
    CHECK_TAIL_PRESERVED();

    /* Scenario C: the image is complete but the commit marker write is torn.
     * VERIFY must not report VERIFIED and RUN must stay refused. */
    txn_start();
    token = open_session(SESSION_NONCE, now_us());
    CHECK(token != 0u);
    CHECK_U8(peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32_a, now_us(),
                        &reply), ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(send_image_chunks(token, image_a, now_us()), 1u);
    iap_model_cut_writes_after(&transaction.model, 0ul);
    CHECK_U8(peer_verify(token, now_us(), &reply), ESCBUS_MAINT_ERR_MANIFEST);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);
    CHECK_U8(peer_run(token, now_us(), &reply), ESCBUS_MAINT_ERR_STATE);
    iap_model_faults_clear(&transaction.model);
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[ESCUPDATE_MANIFEST_COMMIT_OFFSET], 0xFFu);
    CHECK_U8(flash_at(ESCUPDATE_APP_LIMIT)[ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u], 0xFFu);
    CHECK_BYTES(flash_at(ESCUPDATE_APP_ORIGIN), image_a,
                (uint16_t)IMAGE_LENGTH);
    loader_transaction_power_cycle(&transaction, now_us());
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_LOADER);
    CHECK_TAIL_PRESERVED();
}

static void test_second_generation(void)
{
    escupdate_manifest_t manifest;
    uint16_t token;
    uint32_t crc32_b;

    txn_start();
    CHECK_U8(full_update(image_a, SESSION_NONCE, now_us()), 1u);

    /* A later update of the same node bumps the generation. */
    crc32_b = escupdate_crc32(image_b, (uint16_t)IMAGE_LENGTH);
    CHECK_U8(loader_transaction_run_permitted(&transaction), 1u);
    token = open_session(SECOND_NONCE, now_us());
    CHECK(token != 0u);
    CHECK_U8(peer_erase(token, (uint16_t)IMAGE_LENGTH, crc32_b, now_us(),
                        &reply), ESCBUS_MAINT_STATUS_ACCEPTED);
    /* Invalidating the old image revokes the earlier RUN permission. */
    CHECK_U8(loader_transaction_run_permitted(&transaction), 0u);
    CHECK_U8(send_image_chunks(token, image_b, now_us()), 1u);
    CHECK_U8(peer_verify(token, now_us(), &reply),
             ESCBUS_MAINT_STATUS_VERIFIED);
    CHECK_U8(peer_run(token, now_us(), &reply), ESCBUS_MAINT_STATUS_COMMITTED);

    CHECK(escupdate_manifest_decode(flash_at(ESCUPDATE_APP_LIMIT),
                                    ESCUPDATE_MANIFEST_LEN,
                                    &manifest) == ESCUPDATE_OK);
    CHECK_U16(manifest.generation, 2u);
    CHECK_U32(manifest.crc32, crc32_b);
    CHECK_BYTES(flash_at(ESCUPDATE_APP_ORIGIN), image_b,
                (uint16_t)IMAGE_LENGTH);
    CHECK_TAIL_PRESERVED();

    loader_transaction_power_cycle(&transaction, now_us());
    CHECK_U8(loader_transaction_poll(&transaction, now_us() + BOOT_DEADLINE),
             BOOT_WINDOW_BOOT_APP);
}

static void build_image(uint8_t *data, uint8_t seed)
{
    uint16_t index;

    for (index = 0u; index < IMAGE_LENGTH; index++) {
        data[index] = (uint8_t)(((uint16_t)index * 3u + seed) & 0xFFu);
    }
    data[0] = ESCUPDATE_RESET_OPCODE;
    data[1] = 0x50u;
    data[2] = 0x03u;
    CHECK(escupdate_identity_encode(ESCUPDATE_APP_ORIGIN,
                                    ESCUPDATE_IMAGE_ABI,
                                    &data[ESCUPDATE_IDENTITY_OFFSET],
                                    ESCUPDATE_IDENTITY_LEN) == ESCUPDATE_OK);
}

int main(void)
{
    build_image(image_a, 0x11u);
    build_image(image_b, 0x91u);

    test_idle_high_deadline();
    test_loader_maintenance_after_deadline();
    test_identity_and_frame_hygiene();
    test_enter_gate_and_hold();
    test_non_target_silence();
    test_update_transaction();
    test_commit_readback_uncertainty();
    test_command_guards();
    test_crc_mismatch_locks();
    test_durable_ack();
    test_power_loss_and_timeout();
    test_torn_manifest();
    test_second_generation();

    printf("%d checks, %d failure(s)\n", checks, failures);
    if (failures == 0) {
        printf("host-only loader transaction: real parser, typed gate, "
               "ACK bytes, boot window and RAM IAP model\n");
    }
    return failures == 0 ? 0 : 1;
}
