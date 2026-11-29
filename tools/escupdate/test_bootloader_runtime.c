/*
 * Host tests for the C251 loader runtime.
 *
 * The product sources are compiled directly, not copied:
 *
 *   firmware/Bootloader/Src/bootloader_runtime.c
 *   firmware/Bootloader/Src/bootloader_iap.c
 *   firmware/Bootloader/Src/bootloader_iap_c251.c   (range policy half)
 *   firmware/Bootloader/Src/bootloader_handoff_mailbox.c
 *   firmware/Bootloader/Src/bootloader_validation.c (read-range policy half)
 *   firmware/Bootloader/Src/boot_window.c
 *   firmware/Src/escbus.c, escupdate_protocol.c, escupdate_maint.c,
 *   escupdate_maint_adapter.c
 *
 * Every hardware action the runtime needs is injected, so no register, port,
 * timer, UART, reset or jump is touched: the flash surface is a RAM array, the
 * frame sink is a buffer, and the hand-off is a callback counter.
 *
 * Requests are built as wire bytes by a peer encoder (the flight-controller
 * side of docs/ESC_BUS_PROTOCOL.md section 6.4) and fed one byte at a time
 * through the real escbus_feed(); every answer is parsed back with a second
 * real parser and escbus_maint_decode_ack(), so the ACK bytes are proven end to
 * end rather than inferred from the adapter's struct.
 *
 * What is proven: the write-range policy refuses the loader window, the
 * protected tail and a wrapped request; the mailbox byte layout round-trips and
 * rejects every corruption; the startup deadline hands off only for a fully
 * verified committed image; a full LOCK..RUN transfer erases and programs only
 * the application window plus the manifest record, and the COMMITTED answer is
 * transmitted before the transfer; a warm mailbox entry re-establishes the
 * handshake and echoes the original request SEQ; a pre-erase declaration
 * refusal costs no flash call and no session state; a post-commit readback
 * failure produces no VERIFIED answer and no transfer; ABORT leaves the outputs
 * safe and never transfers; an own-echo frame is dropped silently; a node that
 * was pinned at build time answers maintenance for that node from the first
 * frame, with no PROV exchange and no identity-page write.
 *
 * What is NOT proven and is not claimed: anything about silicon.  Page-erase
 * atomicity, program timing, endurance, retention, the diode-OR bus behaviour,
 * the 500 000 baud 8-O-1 link, the XDATA mailbox surviving a real reset and the
 * C251 pointer model are bench items, not results of this file.
 */

#include <stdio.h>

#include "bootloader_handoff.h"
#include "bootloader_iap_c251.h"
#include "bootloader_runtime.h"

#define LOCAL_NODE          3u
#define OTHER_NODE          4u
#define SESSION_NONCE       0x1234u
#define WARM_FRAME_SEQ      0x5Au

#define IMAGE_LENGTH        ((uint16_t)ESCUPDATE_IMAGE_MIN_BYTES)
#define CHUNK_BYTES         22u
#define CHUNK_COUNT         ((uint16_t)((IMAGE_LENGTH + CHUNK_BYTES - 1u) \
                                        / CHUNK_BYTES))
/* One byte past the boot deadline, so a poll is guaranteed to decide. */
#define AFTER_DEADLINE      ((uint32_t)(BOOT_WINDOW_TIMEOUT_US + 1ul))
/* One byte past the active-session idle limit. */
#define AFTER_MAINT_IDLE    ((uint32_t)(BOOTLOADER_MAINT_TIMEOUT_US + 1ul))

#define FLASH_BYTES         ((uint32_t)(BOOTLOADER_IAP_FLASH_END \
                                        - BOOTLOADER_IAP_FLASH_BASE))

static const uint8_t local_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u
};

static const uint8_t other_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x78u
};

/* ---- Assertions ---- */

static int checks;
static int failures;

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

#define CHECK(condition) check_impl((condition) != 0, #condition, __LINE__)
#define CHECK_U8(actual, expected) check_u8((actual), (expected), __LINE__)
#define CHECK_U16(actual, expected) check_u16((actual), (expected), __LINE__)
#define CHECK_U32(actual, expected) check_u32((actual), (expected), __LINE__)

/* ---- RAM flash fixture ---- */

static uint8_t flash_mem[FLASH_BYTES];
static bootloader_iap_flash_t flash_ops;

static uint32_t erase_calls;
static uint32_t program_calls;
static uint32_t read_calls;
static uint32_t erase_fail_next;
static uint32_t erase_readback_fail_next;
/* Fail the Nth application page erase, counting from 1: the staged erase has to
 * be provable at a page inside the window, not only on its first page. */
static uint32_t erase_fail_at_page;
static uint32_t erase_app_page_calls;
static uint32_t program_fail_next;
static uint32_t read_fail_next;
static uint32_t read_fail_after_commit_marker;
static uint32_t illegal_write_calls;

static uint8_t *flash_at(uint32_t address)
{
    return &flash_mem[(uint32_t)(address - BOOTLOADER_IAP_FLASH_BASE)];
}

/*
 * Two regions may ever be erased or programmed: the application window and the
 * manifest page.  Everything else -- the loader window and the protected tail --
 * is a policy failure, so a call there is counted and named.
 *
 * The manifest page is separated further: an erase may cover the whole 512-byte
 * page because that is the only erase granularity the device has, but a program
 * may only touch the 24-byte record at its start.  Programming anywhere else in
 * that page would be a second, unowned writable region.
 */
static uint8_t range_allowed(uint32_t address, uint32_t length, uint8_t erase)
{
    uint32_t end;

    end = address + length;
    if (end < address) {
        return 0u;
    }
    if (address >= ESCUPDATE_APP_ORIGIN && end <= ESCUPDATE_APP_LIMIT) {
        return 1u;
    }
    if (address < BOOTLOADER_IAP_MANIFEST_ADDRESS) {
        return 0u;
    }
    if (erase != 0u) {
        return (uint8_t)(end <= BOOTLOADER_IAP_PROTECTED_START ? 1u : 0u);
    }
    return (uint8_t)(end <= (BOOTLOADER_IAP_MANIFEST_ADDRESS
                             + ESCUPDATE_MANIFEST_LEN) ? 1u : 0u);
}

static uint8_t flash_erase_page(void *context, uint32_t page_address)
{
    uint32_t index;

    (void)context;
    erase_calls++;
    if (range_allowed(page_address, BOOTLOADER_IAP_PAGE_BYTES, 1u) == 0u) {
        illegal_write_calls++;
        return BOOTLOADER_IAP_STEP_GUARD;
    }
    if (page_address != BOOTLOADER_IAP_MANIFEST_ADDRESS) {
        erase_app_page_calls++;
        if (erase_fail_at_page != 0ul
            && erase_app_page_calls == erase_fail_at_page) {
            return BOOTLOADER_IAP_STEP_ERASE_REJECTED;
        }
        if (erase_fail_next != 0ul) {
            erase_fail_next--;
            return BOOTLOADER_IAP_STEP_ERASE_REJECTED;
        }
    }
    for (index = 0ul; index < BOOTLOADER_IAP_PAGE_BYTES; index++) {
        flash_at(page_address)[index] = 0xFFu;
    }
    if (page_address != BOOTLOADER_IAP_MANIFEST_ADDRESS
        && erase_readback_fail_next != 0ul) {
        erase_readback_fail_next--;
        return BOOTLOADER_IAP_STEP_ERASE_READBACK;
    }
    return BOOTLOADER_IAP_STEP_OK;
}

static uint8_t flash_program(void *context, uint32_t address,
                             const uint8_t *bytes, uint16_t length)
{
    uint16_t index;

    (void)context;
    program_calls++;
    if (bytes == 0 || length == 0u) {
        illegal_write_calls++;
        return BOOTLOADER_IAP_STEP_GUARD;
    }
    if (range_allowed(address, (uint32_t)length, 0u) == 0u) {
        illegal_write_calls++;
        return BOOTLOADER_IAP_STEP_GUARD;
    }
    if (program_fail_next != 0ul) {
        program_fail_next--;
        return BOOTLOADER_IAP_STEP_PROGRAM_FAILED;
    }
    for (index = 0u; index < length; index++) {
        flash_at(address)[index] = bytes[index];
    }
    /*
     * Self-arming readback failure: once the commit marker reaches the manifest
     * record, the very next read of the record fails.  That models a device on
     * which the marker programmed but the readback did not complete, which is
     * the one case that must never be reported as a durable commit.
     */
    if (read_fail_after_commit_marker != 0ul
        && address == BOOTLOADER_IAP_MANIFEST_ADDRESS
        && length == (uint16_t)ESCUPDATE_MANIFEST_LEN) {
        read_fail_after_commit_marker = 0ul;
        read_fail_next = 1ul;
    }
    return BOOTLOADER_IAP_STEP_OK;
}

static uint8_t flash_read(void *context, uint32_t address, uint8_t *bytes,
                          uint16_t length)
{
    uint16_t index;

    (void)context;
    read_calls++;
    if (bytes == 0 || length == 0u) {
        return 0u;
    }
    if (address < BOOTLOADER_IAP_FLASH_BASE
        || (address + (uint32_t)length) > BOOTLOADER_IAP_FLASH_END) {
        return 0u;
    }
    if (read_fail_next != 0ul) {
        read_fail_next--;
        return 0u;
    }
    for (index = 0u; index < length; index++) {
        bytes[index] = flash_at(address)[index];
    }
    return 1u;
}

/* ---- Hand-off / transport fixture ---- */

typedef struct io_fixture {
    uint32_t tx_calls;
    uint32_t handoff_calls;
    uint32_t safe_calls;
    uint32_t handoff_at_tx;   /* handoff_calls when the last frame was sent */
    uint8_t tx_fail;
    uint8_t tx_len;
    uint8_t safe_result;      /* what confirm_outputs_safe reports */
    uint8_t tx_frame[ESCBUS_MAX_FRAME];
} io_fixture_t;

static io_fixture_t fixture;
static bootloader_runtime_t runtime;
static bootloader_runtime_io_t runtime_io;
static uint32_t clock_us;

/*
 * PROV fixtures.  The identification LED is a counter and a level (P4.1 on the
 * target).  The identity page is its own 512-byte array rather than part of
 * flash_mem: [0x00FFFA00, 0x00FFFC00) is written by esc_node_config alone, and
 * range_allowed() below refuses it, so routing it through the loader's flash
 * fixture would prove nothing.
 */
static uint8_t identity_page[ESC_NODE_CONFIG_PAGE_BYTES];
static uint32_t identity_save_calls;
static uint8_t identity_save_result;
static uint32_t led_calls;
static uint8_t led_state;

static uint8_t fixture_confirm_outputs_safe(void *context)
{
    (void)context;
    fixture.safe_calls++;
    return fixture.safe_result;
}

static uint8_t fixture_tx_frame(void *context, const uint8_t *bytes,
                                uint8_t length)
{
    uint8_t index;

    (void)context;
    fixture.tx_calls++;
    fixture.handoff_at_tx = fixture.handoff_calls;
    fixture.tx_len = 0u;
    if (fixture.tx_fail != 0u || length == 0u
        || length > (uint8_t)ESCBUS_MAX_FRAME) {
        return 0u;
    }
    for (index = 0u; index < length; index++) {
        fixture.tx_frame[index] = bytes[index];
    }
    fixture.tx_len = length;
    return 1u;
}

static void fixture_handoff_app(void *context)
{
    (void)context;
    fixture.handoff_calls++;
}

/*
 * PROV_ASSIGN: what esc_node_config_save() does on the target, minus the IAP
 * registers.  The record is encoded with the real codec, written at the
 * contract address, and read back through the real decoder: a return value of
 * 1 is therefore a claim about the 16 bytes at 0x00FFFA00, not about a flag.
 */
static uint8_t fixture_save_node_id(void *context, uint8_t node_id)
{
    uint8_t record[ESC_NODE_CONFIG_RECORD_LEN];
    uint16_t page_index;
    uint8_t index;
    uint8_t readback;

    (void)context;
    identity_save_calls++;
    if (identity_save_result == 0u) {
        return 0u;
    }
    if (esc_node_config_page_range_ok(ESC_NODE_CONFIG_ADDRESS,
                                      ESC_NODE_CONFIG_RECORD_LEN) == 0u) {
        return 0u;
    }
    if (esc_node_config_encode(node_id, record, (uint8_t)sizeof(record)) == 0u) {
        return 0u;
    }
    for (page_index = 0u; page_index < (uint16_t)ESC_NODE_CONFIG_PAGE_BYTES;
         page_index++) {
        identity_page[page_index] = 0xFFu;
    }
    for (index = 0u; index < (uint8_t)ESC_NODE_CONFIG_RECORD_LEN; index++) {
        identity_page[index] = record[index];
    }
    readback = ESC_NODE_UNASSIGNED;
    if (esc_node_config_decode(identity_page,
                               (uint8_t)ESC_NODE_CONFIG_RECORD_LEN,
                               &readback) == 0u) {
        return 0u;
    }
    return (uint8_t)(readback == node_id ? 1u : 0u);
}

static void fixture_led_set(void *context, uint8_t on)
{
    (void)context;
    led_calls++;
    led_state = on;
}

/* ---- One decoded reply from the peer's point of view ---- */

typedef struct peer_reply {
    uint8_t count;      /* ACK frames seen */
    uint8_t bad;        /* a frame decoded but was not a well-formed ACK */
    uint8_t frame_len;
    uint8_t frame[ESCBUS_MAX_FRAME];
    escbus_maint_ack_t ack;
} peer_reply_t;

static peer_reply_t reply;
static uint8_t request_seq;

/* One decoded PROV answer (ANNOUNCE or ACK) from the peer's point of view. */
typedef struct peer_prov {
    uint8_t count;      /* PROV frames seen */
    uint8_t bad;        /* a frame decoded but was not a well-formed answer */
    uint8_t type;
    uint8_t src;
    uint8_t dst;
    escbus_prov_announce_t announce;
    escbus_prov_ack_t ack;
} peer_prov_t;

static peer_prov_t prov;

/* ---- Flash and image helpers ---- */

static void flash_reset(void)
{
    uint32_t index;

    for (index = 0ul; index < FLASH_BYTES; index++) {
        flash_mem[index] = 0xFFu;
    }
    erase_calls = 0ul;
    program_calls = 0ul;
    read_calls = 0ul;
    erase_fail_next = 0ul;
    erase_readback_fail_next = 0ul;
    erase_fail_at_page = 0ul;
    erase_app_page_calls = 0ul;
    program_fail_next = 0ul;
    read_fail_after_commit_marker = 0ul;
    illegal_write_calls = 0ul;
}

static uint8_t image[IMAGE_LENGTH];

static void image_build(uint32_t identity_origin, uint8_t identity_valid)
{
    uint16_t index;
    uint32_t entry;

    for (index = 0u; index < IMAGE_LENGTH; index++) {
        image[index] = 0x00u;
    }
    /* The reset LJMP at APP_ORIGIN carries a 16-bit in-bank address; the check
     * requires it to land inside the declared image. */
    entry = ESCUPDATE_APP_ORIGIN + 0x40ul;
    image[0] = (uint8_t)ESCUPDATE_RESET_OPCODE;
    image[1] = (uint8_t)((entry >> 8) & 0xFFul);
    image[2] = (uint8_t)(entry & 0xFFul);

    if (identity_valid != 0u) {
        CHECK(escupdate_identity_encode(identity_origin, ESCUPDATE_IMAGE_ABI,
                                        &image[ESCUPDATE_IDENTITY_OFFSET],
                                        ESCUPDATE_IDENTITY_LEN)
              == ESCUPDATE_OK);
    }
}

static uint32_t image_crc(void)
{
    return escupdate_crc32(image, IMAGE_LENGTH);
}

static void flash_image(void)
{
    uint16_t index;

    for (index = 0u; index < IMAGE_LENGTH; index++) {
        flash_at(ESCUPDATE_APP_ORIGIN)[index] = image[index];
    }
}

static escupdate_manifest_t manifest_of(uint16_t length, uint32_t crc32,
                                        uint16_t generation)
{
    escupdate_manifest_t manifest;

    manifest.magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest.abi = ESCUPDATE_MANIFEST_ABI;
    manifest.image_length = length;
    manifest.crc32 = crc32;
    manifest.generation = generation;
    manifest.target_origin = ESCUPDATE_APP_ORIGIN;
    manifest.image_abi = ESCUPDATE_IMAGE_ABI;
    return manifest;
}

static void flash_manifest(uint16_t length, uint32_t crc32, uint16_t generation,
                           uint8_t committed)
{
    escupdate_manifest_t manifest;
    uint8_t raw[ESCUPDATE_MANIFEST_LEN];
    uint8_t index;

    manifest = manifest_of(length, crc32, generation);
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
        flash_at(BOOTLOADER_IAP_MANIFEST_ADDRESS)[index] = raw[index];
    }
}

/* Prove the loader window and the protected tail are still erased. */
static void check_forbidden_regions_erased(int line)
{
    uint32_t address;

    checks++;
    for (address = BOOTLOADER_IAP_FLASH_BASE;
         address < ESCUPDATE_APP_ORIGIN; address++) {
        if (*flash_at(address) != 0xFFu) {
            failures++;
            printf("FAIL line %d: loader byte 0x%06lX is 0x%02X\n", line,
                   (unsigned long)address, (unsigned int)*flash_at(address));
            return;
        }
    }
    for (address = BOOTLOADER_IAP_PROTECTED_START;
         address < BOOTLOADER_IAP_FLASH_END; address++) {
        if (*flash_at(address) != 0xFFu) {
            failures++;
            printf("FAIL line %d: protected byte 0x%06lX is 0x%02X\n", line,
                   (unsigned long)address, (unsigned int)*flash_at(address));
            return;
        }
    }
}

#define CHECK_FORBIDDEN_ERASED() check_forbidden_regions_erased(__LINE__)

/* ---- Peer (flight-controller side) encoder ---- */

static uint8_t peer_build(uint8_t *frame, uint8_t src, uint8_t dst,
                          uint8_t type, uint8_t seq, const uint8_t *data,
                          uint8_t len)
{
    uint16_t crc;
    uint8_t index;

    frame[0] = ESCBUS_SYNC0;
    frame[1] = ESCBUS_SYNC1;
    frame[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT) | type);
    frame[3] = (uint8_t)(((src & 0x0Fu) << 4) | (dst & 0x0Fu));
    frame[4] = seq;
    frame[5] = len;
    for (index = 0u; index < len && index < (uint8_t)ESCBUS_MAX_PAYLOAD;
         index++) {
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
    return (uint8_t)ESCBUS_MAINT_LOCK_LEN;
}

static uint8_t payload_hello(uint8_t *out, uint8_t node, const uint8_t *uid)
{
    uint8_t index;

    out[0] = node;
    for (index = 0u; index < 7u; index++) {
        out[1u + index] = uid[index];
    }
    return (uint8_t)ESCBUS_MAINT_HELLO_LEN;
}

static uint8_t payload_enter(uint8_t *out, uint8_t node, const uint8_t *uid,
                             uint16_t nonce)
{
    (void)payload_hello(out, node, uid);
    out[8] = (uint8_t)(nonce & 0xFFu);
    out[9] = (uint8_t)(nonce >> 8);
    return (uint8_t)ESCBUS_MAINT_ENTER_LEN;
}

static uint8_t payload_erase(uint8_t *out, uint16_t token, uint16_t length,
                             uint32_t crc32, uint32_t origin, uint16_t abi)
{
    out[0] = (uint8_t)(token & 0xFFu);
    out[1] = (uint8_t)(token >> 8);
    out[2] = (uint8_t)(length & 0xFFu);
    out[3] = (uint8_t)(length >> 8);
    out[4] = (uint8_t)(crc32 & 0xFFul);
    out[5] = (uint8_t)((crc32 >> 8) & 0xFFul);
    out[6] = (uint8_t)((crc32 >> 16) & 0xFFul);
    out[7] = (uint8_t)((crc32 >> 24) & 0xFFul);
    out[8] = (uint8_t)(origin & 0xFFul);
    out[9] = (uint8_t)((origin >> 8) & 0xFFul);
    out[10] = (uint8_t)((origin >> 16) & 0xFFul);
    out[11] = (uint8_t)((origin >> 24) & 0xFFul);
    out[12] = (uint8_t)(abi & 0xFFu);
    out[13] = (uint8_t)(abi >> 8);
    return (uint8_t)ESCBUS_MAINT_ERASE_LEN;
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
    return (uint8_t)ESCBUS_MAINT_TOKEN_LEN;
}

/* PROV_DISCOVER: seed, slot count and per-slot milliseconds. */
static uint8_t payload_prov_discover(uint8_t *out, uint16_t seed,
                                     uint8_t slot_count, uint8_t slot_ms)
{
    out[0] = (uint8_t)(seed & 0xFFu);
    out[1] = (uint8_t)(seed >> 8);
    out[2] = slot_count;
    out[3] = slot_ms;
    return (uint8_t)ESCBUS_PROV_DISCOVER_LEN;
}

/* PROV_IDENTIFY / PROV_ASSIGN: target UID plus one trailing byte (the duration
 * in 100 ms units, or the new node address) and the reserved zero. */
static uint8_t payload_prov_uid(uint8_t *out, const uint8_t *uid, uint8_t tail)
{
    uint8_t index;

    for (index = 0u; index < ESCBUS_PROV_UID_LEN; index++) {
        out[index] = uid[index];
    }
    out[7] = tail;
    out[8] = 0u;
    return (uint8_t)ESCBUS_PROV_IDENTIFY_LEN;
}

/* ---- Runtime lifecycle ---- */

static void fixture_reset(void)
{
    uint8_t index;

    fixture.tx_calls = 0ul;
    fixture.handoff_calls = 0ul;
    fixture.safe_calls = 0ul;
    fixture.handoff_at_tx = 0ul;
    fixture.tx_fail = 0u;
    fixture.tx_len = 0u;
    fixture.safe_result = 1u;
    for (index = 0u; index < ESCBUS_MAX_FRAME; index++) {
        fixture.tx_frame[index] = 0u;
    }
    reply.count = 0u;
    reply.bad = 0u;
    reply.frame_len = 0u;
    reply.ack.request = 0u;
    reply.ack.status = 0u;
    reply.ack.node = 0u;
    reply.ack.request_seq = 0u;
    reply.ack.series = 0u;
    reply.ack.token = 0u;
    for (index = 0u; index < 7u; index++) {
        reply.ack.uid[index] = 0u;
    }
    prov.count = 0u;
    prov.bad = 0u;
    prov.type = 0u;
    prov.src = 0u;
    prov.dst = 0u;
}

static void runtime_start_full(uint8_t local_node, const uint8_t uid[7],
                               const bootloader_handoff_mailbox_t *warm_entry)
{
    uint16_t page_index;

    flash_ops.context = 0;
    flash_ops.erase_page = flash_erase_page;
    flash_ops.program = flash_program;
    flash_ops.read = flash_read;

    fixture_reset();
    clock_us = 0ul;

    /* The identity page starts blank, exactly as it does on an unprovisioned
     * part: erase is 0xFF on this device, so a blank page decodes to
     * "unassigned". */
    for (page_index = 0u; page_index < (uint16_t)ESC_NODE_CONFIG_PAGE_BYTES;
         page_index++) {
        identity_page[page_index] = 0xFFu;
    }
    identity_save_calls = 0ul;
    identity_save_result = 1u;
    led_calls = 0ul;
    led_state = 0u;

    runtime_io.context = 0;
    runtime_io.flash = &flash_ops;
    runtime_io.confirm_outputs_safe = fixture_confirm_outputs_safe;
    runtime_io.tx_frame = fixture_tx_frame;
    runtime_io.handoff_app = fixture_handoff_app;
    runtime_io.save_node_id = fixture_save_node_id;
    runtime_io.led_set = fixture_led_set;

    bootloader_runtime_init(&runtime, local_node, uid, clock_us, &runtime_io,
                            warm_entry);
}

static void runtime_start_node(uint8_t local_node,
                              const bootloader_handoff_mailbox_t *warm_entry)
{
    runtime_start_full(local_node, local_uid, warm_entry);
}

static void runtime_start(const bootloader_handoff_mailbox_t *warm_entry)
{
    runtime_start_node(LOCAL_NODE, warm_entry);
}

/* Decode the frame the fixture captured with a second real parser. */
static void reply_decode(void)
{
    escbus_rx_t rx;
    escbus_frame_t parsed;
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t index;

    reply.count = 0u;
    reply.bad = 0u;
    reply.frame_len = fixture.tx_len;
    if (fixture.tx_len == 0u) {
        return;
    }
    for (index = 0u; index < fixture.tx_len; index++) {
        frame[index] = fixture.tx_frame[index];
    }
    escbus_rx_reset(&rx);
    for (index = 0u; index < fixture.tx_len; index++) {
        if (escbus_feed(&rx, frame[index], &parsed, ESCBUS_ADDR_FC)
            != ESCBUS_OK) {
            continue;
        }
        reply.count++;
        if (parsed.type != ESCBUS_TYPE_MAINT_ACK
            || parsed.dst != ESCBUS_ADDR_FC
            || parsed.len != ESCBUS_MAINT_ACK_LEN) {
            reply.bad = 1u;
            return;
        }
        if (escbus_maint_decode_ack(parsed.payload, parsed.len, &reply.ack)
            == 0u) {
            reply.bad = 1u;
            return;
        }
    }
}

/*
 * Decode the captured frame as the flight controller would: it is either a
 * PROV_ANNOUNCE or a PROV_ACK, and either must parse with the shipped decoder.
 */
static void reply_decode_prov(void)
{
    escbus_rx_t rx;
    escbus_frame_t parsed;
    uint8_t index;

    prov.count = 0u;
    prov.bad = 0u;
    prov.type = 0u;
    prov.src = 0u;
    prov.dst = 0u;
    if (fixture.tx_len == 0u) {
        return;
    }
    escbus_rx_reset(&rx);
    for (index = 0u; index < fixture.tx_len; index++) {
        if (escbus_feed(&rx, fixture.tx_frame[index], &parsed,
                        ESCBUS_ADDR_FC) != ESCBUS_OK) {
            continue;
        }
        prov.count++;
        prov.type = parsed.type;
        prov.src = parsed.src;
        prov.dst = parsed.dst;
        if (parsed.dst != ESCBUS_ADDR_FC) {
            prov.bad = 1u;
            return;
        }
        if (parsed.type == ESCBUS_TYPE_PROV_ANNOUNCE) {
            if (escbus_prov_decode_announce(parsed.payload, parsed.len,
                                            &prov.announce) == 0u) {
                prov.bad = 1u;
                return;
            }
        } else if (parsed.type == ESCBUS_TYPE_PROV_ACK) {
            if (escbus_prov_decode_ack(parsed.payload, parsed.len, &prov.ack)
                == 0u) {
                prov.bad = 1u;
                return;
            }
        } else {
            prov.bad = 1u;
            return;
        }
    }
}

/* Feed one complete frame through the receive path, without decoding the
 * answer: the caller decides what a valid answer looks like. */
static void peer_feed(const uint8_t *frame, uint8_t len)
{
    uint8_t index;

    /*
     * Drop the previous capture first: a request that produces no answer must
     * decode as zero ACK frames, not as a re-read of the frame before it.
     */
    fixture.tx_len = 0u;
    reply.count = 0u;
    reply.bad = 0u;
    prov.count = 0u;
    prov.bad = 0u;
    (void)bootloader_runtime_poll(&runtime, clock_us);
    for (index = 0u; index < len && index < (uint8_t)ESCBUS_MAX_FRAME;
         index++) {
        (void)bootloader_runtime_feed_byte(&runtime, frame[index], clock_us);
    }
}

/* Feed one complete request and decode the single expected MAINT_ACK. */
static void peer_send(const uint8_t *frame, uint8_t len)
{
    peer_feed(frame, len);
    reply_decode();
}

static uint8_t next_seq(void)
{
    request_seq++;
    return request_seq;
}

/* Build and send one request; returns the decoded ACK in `reply`. */
static void peer_request_to(uint8_t dst, uint8_t type, const uint8_t *data,
                            uint8_t len)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t frame_len;

    frame_len = peer_build(frame, ESCBUS_ADDR_FC, dst, type, next_seq(), data,
                           len);
    peer_send(frame, frame_len);
}

static void peer_request(uint8_t type, const uint8_t *data, uint8_t len)
{
    peer_request_to(LOCAL_NODE, type, data, len);
}

/*
 * Drive LOCK + ENTER and return the issued token, or 0 when the handshake did
 * not produce one.  Both answers are checked here so a broken handshake cannot
 * be mistaken for a broken later step.
 */
static uint16_t peer_handshake(uint16_t nonce)
{
    uint8_t payload[ESCBUS_MAINT_ENTER_LEN];
    uint16_t token;

    (void)payload_lock(payload, LOCAL_NODE);
    peer_request(ESCBUS_TYPE_MAINT_LOCK, payload, (uint8_t)ESCBUS_MAINT_LOCK_LEN);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_LOCK);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);

    (void)payload_enter(payload, LOCAL_NODE, local_uid, nonce);
    peer_request(ESCBUS_TYPE_MAINT_ENTER, payload,
                 (uint8_t)ESCBUS_MAINT_ENTER_LEN);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ENTER);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    token = reply.ack.token;
    CHECK(token != 0u);
    return token;
}

/*
 * Drive the staged erase the way the loader's poll loop does: one page and one
 * ACK per poll, until the terminal answer (ACCEPTED with series 0) arrives.
 *
 * Returns the number of progress answers seen after the ERASE answer itself,
 * and leaves the last decoded answer in `reply`.  A refused page stops the loop
 * with the MAINT_ERR_IO answer already decoded, so the caller can assert its
 * step code.
 */
static uint16_t peer_erase_drain(void)
{
    uint16_t progress;
    uint8_t guard;

    progress = 0u;
    guard = 0u;
    while (guard < 200u) {
        guard++;
        fixture.tx_len = 0u;
        reply.count = 0u;
        reply.bad = 0u;
        (void)bootloader_runtime_poll(&runtime, clock_us);
        if (fixture.tx_len == 0u) {
            return progress;    /* the window is fully erased */
        }
        reply_decode();
        if (reply.count != 1u || reply.bad != 0u) {
            failures++;
            printf("FAIL line %d: a progress poll sent %u answer(s)\n",
                   __LINE__, (unsigned int)reply.count);
            return progress;
        }
        if (reply.ack.request != ESCBUS_TYPE_MAINT_ERASE) {
            failures++;
            printf("FAIL line %d: a progress answer is not an ERASE ACK\n",
                   __LINE__);
            return progress;
        }
        if (reply.ack.status != ESCBUS_MAINT_STATUS_ACCEPTED) {
            return progress;    /* a refused page: the caller checks `reply` */
        }
        if (reply.ack.series == 0u) {
            return progress;    /* terminal answer */
        }
        progress++;
    }
    failures++;
    printf("FAIL line %d: the staged erase did not terminate\n", __LINE__);
    return progress;
}

/* Send ERASE with a full declaration and run the staged erase to completion. */
static void peer_erase(uint16_t token, uint16_t length, uint32_t crc32,
                       uint32_t origin, uint16_t abi)
{
    uint8_t payload[ESCBUS_MAINT_ERASE_LEN];

    (void)payload_erase(payload, token, length, crc32, origin, abi);
    peer_request(ESCBUS_TYPE_MAINT_ERASE, payload,
                 (uint8_t)ESCBUS_MAINT_ERASE_LEN);
    if (reply.count == 1u && reply.ack.status == ESCBUS_MAINT_STATUS_ACCEPTED
        && reply.ack.series != 0u) {
        (void)peer_erase_drain();
    }
}

/* Send every DATA chunk of the test image.  Bounded by CHUNK_COUNT. */
static void peer_send_image(uint16_t token)
{
    uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];
    uint16_t sequence;
    uint16_t offset;
    uint16_t remaining;
    uint8_t chunk_len;

    sequence = 1u;
    offset = 0u;
    while (sequence <= CHUNK_COUNT) {
        remaining = (uint16_t)(IMAGE_LENGTH - offset);
        chunk_len = (uint8_t)(remaining > (uint16_t)CHUNK_BYTES
                              ? (uint16_t)CHUNK_BYTES : remaining);
        (void)payload_data(payload, token, sequence, (uint32_t)offset,
                           &image[offset], chunk_len);
        peer_request(ESCBUS_TYPE_MAINT_DATA, payload,
                     (uint8_t)(ESCBUS_MAINT_DATA_HEADER_LEN + chunk_len));
        CHECK_U8(reply.count, 1u);
        CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_DATA);
        if (reply.ack.status != ESCBUS_MAINT_STATUS_ACCEPTED) {
            failures++;
            printf("FAIL line %d: DATA %u answered 0x%02X\n", __LINE__,
                   (unsigned int)sequence, (unsigned int)reply.ack.status);
        }
        offset = (uint16_t)(offset + chunk_len);
        sequence++;
    }
}

static void peer_verify(uint16_t token)
{
    uint8_t payload[ESCBUS_MAINT_TOKEN_LEN];

    (void)payload_token(payload, token);
    peer_request(ESCBUS_TYPE_MAINT_VERIFY, payload,
                 (uint8_t)ESCBUS_MAINT_TOKEN_LEN);
}

static void peer_run(uint16_t token)
{
    uint8_t payload[ESCBUS_MAINT_TOKEN_LEN];

    (void)payload_token(payload, token);
    peer_request(ESCBUS_TYPE_MAINT_RUN, payload,
                 (uint8_t)ESCBUS_MAINT_TOKEN_LEN);
}

/* ---- 1. Write-range policy ---- */

static void test_write_range_policy(void)
{
    printf("-- write-range policy\n");

    /* The loader window itself is reachable only through a full-chip ISP. */
    CHECK_U8(bootloader_iap_c251_write_range_ok(BOOTLOADER_IAP_FLASH_BASE, 1ul),
             0u);
    CHECK_U8(bootloader_iap_c251_write_range_ok(ESCUPDATE_APP_ORIGIN - 1ul,
                                                1ul), 0u);
    CHECK_U8(bootloader_iap_c251_write_range_ok(0ul, 1ul), 0u);

    /* The application window is the accepted range. */
    CHECK_U8(bootloader_iap_c251_write_range_ok(ESCUPDATE_APP_ORIGIN, 1ul), 1u);
    CHECK_U8(bootloader_iap_c251_write_range_ok(ESCUPDATE_APP_ORIGIN,
                                                BOOTLOADER_IAP_PAGE_BYTES), 1u);
    CHECK_U8(bootloader_iap_c251_write_range_ok(
                 ESCUPDATE_APP_LIMIT - BOOTLOADER_IAP_PAGE_BYTES,
                 BOOTLOADER_IAP_PAGE_BYTES), 1u);
    /* The manifest page is writable by design; its last accepted byte is the
     * one just below the protected tail. */
    CHECK_U8(bootloader_iap_c251_write_range_ok(BOOTLOADER_IAP_MANIFEST_ADDRESS,
                                                BOOTLOADER_IAP_PAGE_BYTES), 1u);
    CHECK_U8(bootloader_iap_c251_write_range_ok(
                 BOOTLOADER_IAP_PROTECTED_START - 1ul, 1ul), 1u);

    /* The protected tail and the settings page are never writable. */
    CHECK_U8(bootloader_iap_c251_write_range_ok(BOOTLOADER_IAP_PROTECTED_START,
                                                1ul), 1u);
    /* A range that starts in the manifest page and crosses the protected
     * start is refused rather than clamped. */
    CHECK_U8(bootloader_iap_c251_write_range_ok(
                 BOOTLOADER_IAP_PROTECTED_START - BOOTLOADER_IAP_PAGE_BYTES,
                 BOOTLOADER_IAP_PAGE_BYTES + 1ul), 1u);
    CHECK_U8(bootloader_iap_c251_write_range_ok(0x00FFFFFFul, 2ul), 0u);
    CHECK_U8(bootloader_iap_c251_write_range_ok(BOOTLOADER_IAP_FLASH_END, 1ul),
             0u);

    /* A 32-bit wrap must be refused, not truncated to 24 bits. */
    CHECK_U8(bootloader_iap_c251_write_range_ok(0xFFFFFFF0ul, 0x20ul), 0u);
    CHECK_U8(bootloader_iap_c251_write_range_ok(0xFFFFFFFFul, 2ul), 0u);

    /* A zero length is never a valid range. */
    CHECK_U8(bootloader_iap_c251_write_range_ok(ESCUPDATE_APP_ORIGIN, 0ul), 0u);
}

/* ---- 2. Mailbox codec ---- */

static void test_mailbox_codec(void)
{
    bootloader_handoff_mailbox_t entry;
    bootloader_handoff_mailbox_t decoded;
    uint8_t raw[BOOTLOADER_HANDOFF_MAILBOX_LEN];
    uint8_t wide[BOOTLOADER_HANDOFF_MAILBOX_LEN + 2u];
    uint8_t index;

    printf("-- hand-off mailbox codec\n");

    entry.node = LOCAL_NODE;
    for (index = 0u; index < BOOTLOADER_HANDOFF_UID_LEN; index++) {
        entry.uid[index] = local_uid[index];
    }
    entry.nonce = SESSION_NONCE;
    entry.frame_seq = WARM_FRAME_SEQ;

    /* Round trip, and the exact field offsets the header documents. */
    CHECK_U8(bootloader_handoff_mailbox_encode(&entry, raw,
                                              (uint8_t)sizeof(raw)), 1u);
    CHECK_U8(raw[BOOTLOADER_HANDOFF_NODE_OFFSET], LOCAL_NODE);
    CHECK_U8(raw[BOOTLOADER_HANDOFF_UID_OFFSET + 3u], local_uid[3]);
    CHECK_U8(raw[BOOTLOADER_HANDOFF_NONCE_OFFSET],
             (uint8_t)(SESSION_NONCE & 0xFFu));
    CHECK_U8(raw[BOOTLOADER_HANDOFF_NONCE_OFFSET + 1u],
             (uint8_t)(SESSION_NONCE >> 8));
    CHECK_U8(raw[BOOTLOADER_HANDOFF_FRAME_SEQ_OFFSET], WARM_FRAME_SEQ);
    CHECK_U8(raw[BOOTLOADER_HANDOFF_RESERVED_OFFSET], 0u);
    CHECK_U8(raw[BOOTLOADER_HANDOFF_MAGIC_OFFSET],
             (uint8_t)(BOOTLOADER_HANDOFF_MAGIC & 0xFFul));
    CHECK_U8(bootloader_handoff_mailbox_decode(raw, (uint8_t)sizeof(raw),
                                              &decoded), 1u);
    CHECK_U8(decoded.node, LOCAL_NODE);
    CHECK_U16(decoded.nonce, SESSION_NONCE);
    CHECK_U8(decoded.frame_seq, WARM_FRAME_SEQ);
    for (index = 0u; index < BOOTLOADER_HANDOFF_UID_LEN; index++) {
        CHECK_U8(decoded.uid[index], local_uid[index]);
    }

    /* A corrupted CRC is refused. */
    raw[BOOTLOADER_HANDOFF_CRC_OFFSET] ^= 0x01u;
    CHECK_U8(bootloader_handoff_mailbox_decode(raw, (uint8_t)sizeof(raw),
                                              &decoded), 0u);
    CHECK_U8(bootloader_handoff_mailbox_encode(&entry, raw,
                                              (uint8_t)sizeof(raw)), 1u);

    /* A wrong magic is refused even while the CRC still matches the bytes. */
    raw[BOOTLOADER_HANDOFF_MAGIC_OFFSET] = 0x00u;
    raw[BOOTLOADER_HANDOFF_MAGIC_OFFSET + 1u] = 0x00u;
    raw[BOOTLOADER_HANDOFF_MAGIC_OFFSET + 2u] = 0x00u;
    raw[BOOTLOADER_HANDOFF_MAGIC_OFFSET + 3u] = 0x00u;
    {
        uint16_t crc;

        crc = escbus_crc16(raw, (uint8_t)BOOTLOADER_HANDOFF_CRC_SPAN);
        raw[BOOTLOADER_HANDOFF_CRC_OFFSET] = (uint8_t)(crc >> 8);
        raw[BOOTLOADER_HANDOFF_CRC_OFFSET + 1u] = (uint8_t)(crc & 0xFFu);
    }
    CHECK_U8(bootloader_handoff_mailbox_decode(raw, (uint8_t)sizeof(raw),
                                              &decoded), 0u);

    /* An all-zero slot is a cold boot, not a mailbox. */
    (void)bootloader_handoff_mailbox_clear(wide, (uint8_t)sizeof(wide));
    CHECK_U8(bootloader_handoff_mailbox_decode(wide, (uint8_t)sizeof(wide),
                                              &decoded), 0u);
    CHECK_U8(bootloader_handoff_mailbox_encode(&entry, raw,
                                              (uint8_t)sizeof(raw)), 1u);

    /* A zero nonce is refused on the way in and on the way out. */
    entry.nonce = 0u;
    CHECK_U8(bootloader_handoff_mailbox_encode(&entry, raw,
                                              (uint8_t)sizeof(raw)), 0u);
    entry.nonce = SESSION_NONCE;

    /* A node outside 1..6 is refused on the way in. */
    entry.node = 0u;
    CHECK_U8(bootloader_handoff_mailbox_encode(&entry, raw,
                                              (uint8_t)sizeof(raw)), 0u);
    entry.node = 7u;
    CHECK_U8(bootloader_handoff_mailbox_encode(&entry, raw,
                                              (uint8_t)sizeof(raw)), 0u);
    entry.node = LOCAL_NODE;
    CHECK_U8(bootloader_handoff_mailbox_encode(&entry, raw,
                                              (uint8_t)sizeof(raw)), 1u);

    /* A nonzero reserved byte is a format this reader does not implement. */
    raw[BOOTLOADER_HANDOFF_RESERVED_OFFSET] = 0x01u;
    {
        uint16_t crc;

        crc = escbus_crc16(raw, (uint8_t)BOOTLOADER_HANDOFF_CRC_SPAN);
        raw[BOOTLOADER_HANDOFF_CRC_OFFSET] = (uint8_t)(crc >> 8);
        raw[BOOTLOADER_HANDOFF_CRC_OFFSET + 1u] = (uint8_t)(crc & 0xFFu);
    }
    CHECK_U8(bootloader_handoff_mailbox_decode(raw, (uint8_t)sizeof(raw),
                                              &decoded), 0u);

    /* A shortened or padded image is refused, and so is a short capacity. */
    CHECK_U8(bootloader_handoff_mailbox_encode(&entry, raw,
                                              (uint8_t)(sizeof(raw) - 1u)), 0u);
    CHECK_U8(bootloader_handoff_mailbox_encode(&entry, raw,
                                              (uint8_t)sizeof(raw)), 1u);
    CHECK_U8(bootloader_handoff_mailbox_decode(raw,
                                              (uint8_t)(sizeof(raw) - 1u),
                                              &decoded), 0u);
    CHECK_U8(bootloader_handoff_mailbox_decode(raw,
                                              (uint8_t)(sizeof(raw) + 1u),
                                              &decoded), 0u);

    /* Clear zeroes every byte and refuses a short buffer. */
    CHECK_U8(bootloader_handoff_mailbox_clear(raw, (uint8_t)sizeof(raw)), 1u);
    for (index = 0u; index < BOOTLOADER_HANDOFF_MAILBOX_LEN; index++) {
        CHECK_U8(raw[index], 0u);
    }
    CHECK_U8(bootloader_handoff_mailbox_clear(raw,
                                              (uint8_t)(sizeof(raw) - 1u)), 0u);
    CHECK_U8(bootloader_handoff_mailbox_decode(raw, (uint8_t)sizeof(raw),
                                              &decoded), 0u);
}

/* ---- 3. Startup deadline: hand-off only for a verified committed image ---- */

static void test_boot_decision(void)
{
    escupdate_manifest_t manifest;
    uint8_t raw[ESCUPDATE_MANIFEST_LEN];

    printf("-- startup deadline\n");

    /* A verified committed image transfers exactly once. */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    flash_image();
    flash_manifest(IMAGE_LENGTH, image_crc(), 2u, 1u);
    runtime_start(0);
    CHECK_U8(bootloader_runtime_poll(&runtime, AFTER_DEADLINE),
             (uint8_t)BOOT_WINDOW_BOOT_APP);
    CHECK_U32(fixture.handoff_calls, 1ul);
    CHECK_U32(fixture.safe_calls, 0ul);
    /* A second poll must not transfer again. */
    CHECK_U8(bootloader_runtime_poll(&runtime, AFTER_DEADLINE + 1000ul),
             (uint8_t)BOOT_WINDOW_BOOT_APP);
    CHECK_U32(fixture.handoff_calls, 1ul);
    /* Bytes after the decision are dropped without an answer. */
    {
        uint8_t payload[ESCBUS_MAINT_LOCK_LEN];
        uint8_t frame[ESCBUS_MAX_FRAME];
        uint8_t frame_len;

        (void)payload_lock(payload, LOCAL_NODE);
        frame_len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                               ESCBUS_TYPE_MAINT_LOCK, next_seq(), payload,
                               (uint8_t)ESCBUS_MAINT_LOCK_LEN);
        peer_send(frame, frame_len);
        CHECK_U16(reply.count, 0u);
    }

    /* Blank flash keeps the loader and transfers nothing. */
    flash_reset();
    runtime_start(0);
    CHECK_U8(bootloader_runtime_poll(&runtime, AFTER_DEADLINE),
             (uint8_t)BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(fixture.handoff_calls, 0ul);

    /* A pending record is not a committed image. */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    flash_image();
    flash_manifest(IMAGE_LENGTH, image_crc(), 2u, 0u);
    runtime_start(0);
    CHECK_U8(bootloader_runtime_poll(&runtime, AFTER_DEADLINE),
             (uint8_t)BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(fixture.handoff_calls, 0ul);

    /* A committed record whose CRC does not describe the image. */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    flash_image();
    flash_manifest(IMAGE_LENGTH, image_crc() ^ 0x00000001ul, 2u, 1u);
    runtime_start(0);
    CHECK_U8(bootloader_runtime_poll(&runtime, AFTER_DEADLINE),
             (uint8_t)BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(fixture.handoff_calls, 0ul);

    /* A stale-origin committed record: the bytes decode as a valid record but
     * the recorded target origin is not this loader's. */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    flash_image();
    manifest = manifest_of(IMAGE_LENGTH, image_crc(), 2u);
    CHECK(escupdate_manifest_encode_committed(&manifest, raw,
                                              ESCUPDATE_MANIFEST_LEN)
          == ESCUPDATE_OK);
    /* bytes 14..17 are the recorded target origin, little-endian */
    raw[14] = (uint8_t)(0x00FF2800ul & 0xFFul);
    raw[15] = (uint8_t)((0x00FF2800ul >> 8) & 0xFFul);
    raw[16] = (uint8_t)((0x00FF2800ul >> 16) & 0xFFul);
    raw[17] = (uint8_t)((0x00FF2800ul >> 24) & 0xFFul);
    {
        uint8_t index;

        for (index = 0u; index < ESCUPDATE_MANIFEST_LEN; index++) {
            flash_at(BOOTLOADER_IAP_MANIFEST_ADDRESS)[index] = raw[index];
        }
    }
    runtime_start(0);
    CHECK_U8(bootloader_runtime_poll(&runtime, AFTER_DEADLINE),
             (uint8_t)BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(fixture.handoff_calls, 0ul);

    /* A committed record whose image identity record is not a valid record,
     * while the CRC still covers those exact bytes. */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 0u);
    flash_image();
    flash_manifest(IMAGE_LENGTH, image_crc(), 2u, 1u);
    runtime_start(0);
    CHECK_U8(bootloader_runtime_poll(&runtime, AFTER_DEADLINE),
             (uint8_t)BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(fixture.handoff_calls, 0ul);

    /* A valid identity record that declares a different origin: the bytes are
     * consistent and the CRC matches, but the image is not built for this
     * loader. */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN + BOOTLOADER_IAP_PAGE_BYTES, 1u);
    flash_image();
    flash_manifest(IMAGE_LENGTH, image_crc(), 2u, 1u);
    runtime_start(0);
    CHECK_U8(bootloader_runtime_poll(&runtime, AFTER_DEADLINE),
             (uint8_t)BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(fixture.handoff_calls, 0ul);
}

/* ---- 4. Full maintenance transfer ---- */

static void test_full_transfer(void)
{
    uint16_t token;

    printf("-- full maintenance transfer\n");

    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    runtime_start(0);

    token = peer_handshake(SESSION_NONCE);
    CHECK_U32(fixture.safe_calls, 1ul);

    peer_erase(token, IMAGE_LENGTH, image_crc(), ESCUPDATE_APP_ORIGIN,
               ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ERASE);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK(erase_calls > 0ul);

    peer_send_image(token);

    peer_verify(token);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_VERIFY);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_VERIFIED);
    CHECK_U32(fixture.handoff_calls, 0ul);

    /* The committed record is on flash and decodes as committed. */
    {
        escupdate_manifest_t decoded;

        CHECK(escupdate_manifest_decode(
                  flash_at(BOOTLOADER_IAP_MANIFEST_ADDRESS),
                  ESCUPDATE_MANIFEST_LEN, &decoded) == ESCUPDATE_OK);
        CHECK_U16(decoded.image_length, IMAGE_LENGTH);
        CHECK_U32(decoded.crc32, image_crc());
        CHECK_U32(decoded.target_origin, ESCUPDATE_APP_ORIGIN);
    }

    peer_run(token);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_RUN);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_COMMITTED);
    /* The transfer happens only after the acknowledgement was transmitted. */
    CHECK_U32(fixture.handoff_at_tx, 0ul);
    CHECK_U32(fixture.handoff_calls, 1ul);

    /* Nothing outside the application window and the manifest record was
     * erased or programmed, and both forbidden regions are still erased. */
    CHECK_U32(illegal_write_calls, 0ul);
    CHECK_FORBIDDEN_ERASED();

    /* A byte after the transfer is ignored: the loader is gone. */
    {
        uint8_t payload[ESCBUS_MAINT_LOCK_LEN];
        uint8_t frame[ESCBUS_MAX_FRAME];
        uint8_t frame_len;
        uint32_t tx_before;

        tx_before = fixture.tx_calls;
        (void)payload_lock(payload, LOCAL_NODE);
        frame_len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                               ESCBUS_TYPE_MAINT_LOCK, next_seq(), payload,
                               (uint8_t)ESCBUS_MAINT_LOCK_LEN);
        peer_send(frame, frame_len);
        CHECK_U32(fixture.tx_calls, tx_before);
        CHECK_U16(reply.count, 0u);
    }
}

/* ---- 5. Warm mailbox entry ---- */

static void test_warm_entry(void)
{
    bootloader_handoff_mailbox_t warm_entry;
    bootloader_handoff_mailbox_t stale_entry;
    uint16_t token;
    uint8_t index;

    printf("-- warm mailbox entry\n");

    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);

    warm_entry.node = LOCAL_NODE;
    for (index = 0u; index < BOOTLOADER_HANDOFF_UID_LEN; index++) {
        warm_entry.uid[index] = local_uid[index];
    }
    warm_entry.nonce = SESSION_NONCE;
    warm_entry.frame_seq = WARM_FRAME_SEQ;

    runtime_start(&warm_entry);
    /* One frame, and it is the ENTER answer with the original request SEQ. */
    CHECK_U32(fixture.tx_calls, 1ul);
    reply_decode();
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ENTER);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.request_seq, WARM_FRAME_SEQ);
    CHECK(reply.ack.token != 0u);
    CHECK_U8(runtime.warm_entry, 1u);
    CHECK_U8(runtime.maintenance, 1u);
    token = reply.ack.token;

    /* The resumed session accepts a complete update. */
    peer_erase(token, IMAGE_LENGTH, image_crc(), ESCUPDATE_APP_ORIGIN,
               ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    peer_send_image(token);
    peer_verify(token);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_VERIFIED);
    peer_run(token);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_COMMITTED);
    CHECK_U32(fixture.handoff_at_tx, 0ul);
    CHECK_U32(fixture.handoff_calls, 1ul);
    CHECK_U32(illegal_write_calls, 0ul);

    /* A mailbox for another node starts cold: no answer, no session. */
    flash_reset();
    stale_entry = warm_entry;
    stale_entry.node = OTHER_NODE;
    runtime_start(&stale_entry);
    CHECK_U32(fixture.tx_calls, 0ul);
    CHECK_U8(runtime.warm_entry, 0u);
    CHECK_U8(runtime.maintenance, 0u);

    /* A mailbox for another UID starts cold. */
    stale_entry = warm_entry;
    for (index = 0u; index < BOOTLOADER_HANDOFF_UID_LEN; index++) {
        stale_entry.uid[index] = other_uid[index];
    }
    runtime_start(&stale_entry);
    CHECK_U32(fixture.tx_calls, 0ul);
    CHECK_U8(runtime.warm_entry, 0u);

    /* A zero nonce starts cold. */
    stale_entry = warm_entry;
    stale_entry.nonce = 0u;
    runtime_start(&stale_entry);
    CHECK_U32(fixture.tx_calls, 0ul);
    CHECK_U8(runtime.warm_entry, 0u);

    /* A warm session that goes quiet is aborted and the loader stays. */
    flash_reset();
    runtime_start(&warm_entry);
    CHECK_U32(fixture.tx_calls, 1ul);
    (void)bootloader_runtime_poll(&runtime, clock_us + AFTER_MAINT_IDLE);
    CHECK_U8(runtime.maintenance, 1u);
    CHECK_U32(fixture.handoff_calls, 0ul);
    /* The gate is LOCKED again, so ERASE is refused without a new handshake. */
    peer_erase(token, IMAGE_LENGTH, image_crc(), ESCUPDATE_APP_ORIGIN,
               ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U32(erase_calls, 0ul);
}

/* ---- 6. Pre-erase declaration refusal ---- */

static void test_pre_erase_refusal(void)
{
    uint16_t token;
    uint32_t erase_before;
    uint32_t program_before;

    printf("-- pre-erase declaration refusal\n");

    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    runtime_start(0);
    token = peer_handshake(SESSION_NONCE);
    erase_before = erase_calls;
    program_before = program_calls;

    /* Wrong target origin. */
    peer_erase(token, IMAGE_LENGTH, image_crc(),
               ESCUPDATE_APP_ORIGIN + BOOTLOADER_IAP_PAGE_BYTES,
               ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ERASE);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_DECLARATION);
    CHECK_U32(erase_calls, erase_before);
    CHECK_U32(program_calls, program_before);

    /* Wrong image ABI. */
    peer_erase(token, IMAGE_LENGTH, image_crc(), ESCUPDATE_APP_ORIGIN,
               (uint16_t)(ESCUPDATE_IMAGE_ABI + 1u));
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_DECLARATION);
    CHECK_U32(erase_calls, erase_before);
    CHECK_U32(program_calls, program_before);

    /* Image too short to hold the identity record. */
    peer_erase(token, (uint16_t)(ESCUPDATE_IMAGE_MIN_BYTES - 1u), image_crc(),
               ESCUPDATE_APP_ORIGIN, ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_LENGTH);
    CHECK_U32(erase_calls, erase_before);
    CHECK_U32(program_calls, program_before);

    /* The session never left ACTIVE: DATA is still refused there. */
    {
        uint8_t payload[ESCBUS_MAINT_DATA_MAX_LEN];

        (void)payload_data(payload, token, 1u, 0ul, image, 4u);
        peer_request(ESCBUS_TYPE_MAINT_DATA, payload,
                     (uint8_t)(ESCBUS_MAINT_DATA_HEADER_LEN + 4u));
        CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);
        CHECK_U32(program_calls, program_before);
    }

    /* A corrected ERASE is admitted: the refusals changed no session state. */
    peer_erase(token, IMAGE_LENGTH, image_crc(), ESCUPDATE_APP_ORIGIN,
               ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK(erase_calls > erase_before);
    CHECK_U32(illegal_write_calls, 0ul);
    CHECK_FORBIDDEN_ERASED();
}

/* ---- 7. Post-commit readback failure ---- */

static void test_post_commit_readback_failure(void)
{
    uint16_t token;

    printf("-- post-commit readback failure\n");

    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    runtime_start(0);
    token = peer_handshake(SESSION_NONCE);

    peer_erase(token, IMAGE_LENGTH, image_crc(), ESCUPDATE_APP_ORIGIN,
               ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    peer_send_image(token);

    /* Arm the fixture: the readback right after the commit marker fails. */
    read_fail_after_commit_marker = 1ul;
    peer_verify(token);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_VERIFY);
    CHECK(reply.ack.status != ESCBUS_MAINT_STATUS_VERIFIED);
    CHECK(reply.ack.status != ESCBUS_MAINT_STATUS_CRC_MATCHED);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_MANIFEST);

    /* RUN is refused and nothing is transferred. */
    peer_run(token);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_RUN);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U32(fixture.handoff_calls, 0ul);
    CHECK_U32(fixture.handoff_at_tx, 0ul);
    CHECK_U32(illegal_write_calls, 0ul);
}

/* ---- 8. ABORT ---- */

static void test_abort(void)
{
    uint16_t token;
    uint8_t payload[1];

    printf("-- abort\n");

    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    runtime_start(0);
    token = peer_handshake(SESSION_NONCE);
    CHECK_U32(fixture.safe_calls, 1ul);

    payload[0] = 0u;
    peer_request(ESCBUS_TYPE_MAINT_ABORT, payload,
                 (uint8_t)ESCBUS_MAINT_EMPTY_LEN);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ABORT);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);

    /* The outputs were confirmed safe, and no poll or command transfers. */
    CHECK(fixture.safe_calls >= 1ul);
    (void)bootloader_runtime_poll(&runtime, AFTER_DEADLINE);
    CHECK_U32(fixture.handoff_calls, 0ul);

    /* The session is locked down: ERASE is refused without a new handshake. */
    peer_erase(token, IMAGE_LENGTH, image_crc(), ESCUPDATE_APP_ORIGIN,
               ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);
    CHECK_U32(erase_calls, 0ul);
    CHECK_U32(illegal_write_calls, 0ul);
}

/* ---- 9. Own echo ---- */

static void test_own_echo(void)
{
    uint8_t payload[ESCBUS_MAINT_LOCK_LEN];
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t frame_len;

    printf("-- own echo\n");

    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    runtime_start(0);

    /* The R30 bridge returns every frame to its sender.  A LOCK that carries
     * this node as its source must be dropped without an answer. */
    (void)payload_lock(payload, LOCAL_NODE);
    frame_len = peer_build(frame, LOCAL_NODE, LOCAL_NODE,
                           ESCBUS_TYPE_MAINT_LOCK, next_seq(), payload,
                           (uint8_t)ESCBUS_MAINT_LOCK_LEN);
    peer_send(frame, frame_len);
    CHECK_U32(fixture.tx_calls, 0ul);
    CHECK_U16(reply.count, 0u);

    /* And it did not establish the lock: a real ENTER without LOCK is refused
     * with a state error, proving the session never saw the echo. */
    {
        uint8_t enter[ESCBUS_MAINT_ENTER_LEN];

        (void)payload_enter(enter, LOCAL_NODE, local_uid, SESSION_NONCE);
        peer_request(ESCBUS_TYPE_MAINT_ENTER, enter,
                     (uint8_t)ESCBUS_MAINT_ENTER_LEN);
        CHECK_U8(reply.count, 1u);
        CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ENTER);
        CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);
    }

    /* A frame for another node is not answered either. */
    {
        uint8_t other[ESCBUS_MAINT_LOCK_LEN];

        (void)payload_lock(other, OTHER_NODE);
        frame_len = peer_build(frame, ESCBUS_ADDR_FC, OTHER_NODE,
                               ESCBUS_TYPE_MAINT_LOCK, next_seq(), other,
                               (uint8_t)ESCBUS_MAINT_LOCK_LEN);
        {
            uint32_t tx_before;

            tx_before = fixture.tx_calls;
            peer_send(frame, frame_len);
            CHECK_U32(fixture.tx_calls, tx_before);
            CHECK_U16(reply.count, 0u);
        }
    }
}

/* ---- 10. Node provisioning ---- */

/*
 * Broadcast one PROV request from the flight controller at `now_us` and decode
 * whatever came back.  PROV_DISCOVER transmits nothing on arrival: its
 * ANNOUNCE is scheduled, and the caller drives it with bootloader_runtime_poll.
 */
static void prov_request(uint8_t type, const uint8_t *data, uint8_t len,
                         uint32_t now_us)
{
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t frame_len;

    clock_us = now_us;
    frame_len = peer_build(frame, ESCBUS_ADDR_FC, ESCBUS_ADDR_BROADCAST, type,
                           next_seq(), data, len);
    peer_feed(frame, frame_len);
    reply_decode_prov();
}

static void test_prov_unassigned_stays_in_loader(void)
{
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    printf("-- provisioning: unassigned node stays in the loader\n");

    /* A committed, verified image is present: everything an assigned node needs
     * to hand off. */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    flash_image();
    flash_manifest(IMAGE_LENGTH, image_crc(), 2u, 1u);
    runtime_start_node(ESC_NODE_UNASSIGNED, 0);
    CHECK_U8(runtime.local_node, ESC_NODE_UNASSIGNED);

    /* No unicast maintenance frame can reach it: it has no address yet, so the
     * receiver refuses every unicast and answers nothing. */
    (void)payload_lock(payload, LOCAL_NODE);
    peer_request(ESCBUS_TYPE_MAINT_LOCK, payload,
                 (uint8_t)ESCBUS_MAINT_LOCK_LEN);
    CHECK_U16(reply.count, 0u);
    CHECK_U32(fixture.tx_calls, 0ul);
    (void)payload_enter(payload, LOCAL_NODE, local_uid, SESSION_NONCE);
    peer_request(ESCBUS_TYPE_MAINT_ENTER, payload,
                 (uint8_t)ESCBUS_MAINT_ENTER_LEN);
    CHECK_U16(reply.count, 0u);
    CHECK_U32(fixture.tx_calls, 0ul);

    /* The deadline expires over a verified image and it still does not boot:
     * the decision is BOOT_APP, the hand-off is not. */
    CHECK_U8(bootloader_runtime_poll(&runtime, AFTER_DEADLINE),
             (uint8_t)BOOT_WINDOW_BOOT_APP);
    CHECK_U32(fixture.handoff_calls, 0ul);

    /* The latched decision does not silence provisioning: that channel is the
     * only way this node can ever get an address. */
    length = payload_prov_uid(payload, local_uid, OTHER_NODE);
    prov_request(ESCBUS_TYPE_PROV_ASSIGN, payload, length, clock_us);
    CHECK_U16(prov.count, 1u);
    CHECK_U8(prov.bad, 0u);
    CHECK_U8(prov.ack.status, ESCBUS_PROV_STATUS_OK);
    CHECK_U8(prov.ack.assigned_node, OTHER_NODE);
    CHECK_U8(runtime.local_node, OTHER_NODE);

    /* The address was the only thing missing: the same latched BOOT_APP
     * decision now transfers exactly once. */
    (void)bootloader_runtime_poll(&runtime, AFTER_DEADLINE + 1000ul);
    CHECK_U32(fixture.handoff_calls, 1ul);
    (void)bootloader_runtime_poll(&runtime, AFTER_DEADLINE + 2000ul);
    CHECK_U32(fixture.handoff_calls, 1ul);
}

static void test_prov_discover_announces_in_slot(void)
{
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;
    uint32_t delay;
    uint8_t index;

    printf("-- provisioning: DISCOVER is answered on arrival\n");

    /* Unassigned: it announces from 0x0E, reports no address, and says which
     * image is answering (1 = Bootloader). */
    flash_reset();
    runtime_start_node(ESC_NODE_UNASSIGNED, 0);
    delay = escbus_prov_announce_delay_us(local_uid, 0x1234u, 6u, 3u);
    CHECK(delay >= 1000ul);
    length = payload_prov_discover(payload, 0x1234u, 6u, 3u);

    /* Answered from the decode path: a slot-delayed announcement never reached
     * the wire on hardware, so the reply is transmitted immediately and the
     * slot helper only remains available for callers that want it. */
    prov_request(ESCBUS_TYPE_PROV_DISCOVER, payload, length, 1000ul);
    CHECK_U32(fixture.tx_calls, 1ul);
    CHECK_U8(runtime.announce_pending, 0u);
    (void)bootloader_runtime_poll(&runtime, (uint32_t)(1000ul + delay));
    CHECK_U32(fixture.tx_calls, 1ul);
    reply_decode_prov();
    CHECK_U16(prov.count, 1u);
    CHECK_U8(prov.bad, 0u);
    CHECK_U8(prov.type, ESCBUS_TYPE_PROV_ANNOUNCE);
    CHECK_U8(prov.src, ESCBUS_ADDR_UNASSIGNED);
    CHECK_U8(prov.announce.current_node, ESC_NODE_UNASSIGNED);
    CHECK_U8(prov.announce.mode, ESCBUS_PROV_MODE_BOOTLOADER);
    for (index = 0u; index < (uint8_t)ESCBUS_PROV_UID_LEN; index++) {
        CHECK_U8(prov.announce.uid[index], local_uid[index]);
    }

    /* One announcement per request, not a repeating beacon. */
    (void)bootloader_runtime_poll(&runtime,
                                 (uint32_t)(1000ul + delay + 100000ul));
    CHECK_U32(fixture.tx_calls, 1ul);

    /* An assigned node announces its own address.  The slot delay is a function
     * of UID and seed only, so it does not change with the address. */
    flash_reset();
    runtime_start_node(LOCAL_NODE, 0);
    prov_request(ESCBUS_TYPE_PROV_DISCOVER, payload, length, 5000ul);
    (void)bootloader_runtime_poll(&runtime, (uint32_t)(5000ul + delay));
    CHECK_U32(fixture.tx_calls, 1ul);
    reply_decode_prov();
    CHECK_U16(prov.count, 1u);
    CHECK_U8(prov.bad, 0u);
    CHECK_U8(prov.type, ESCBUS_TYPE_PROV_ANNOUNCE);
    CHECK_U8(prov.src, LOCAL_NODE);
    CHECK_U8(prov.announce.current_node, LOCAL_NODE);
    CHECK_U8(prov.announce.mode, ESCBUS_PROV_MODE_BOOTLOADER);
}



static void test_prov_assign_persists_and_enables_maintenance(void)
{
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;
    uint16_t index;

    printf("-- provisioning: ASSIGN binds the node in RAM, then works\n");

    /* Blank flash: no committed image, so the loader stays after the deadline
     * and the assignment is the only thing that changes the node. */
    flash_reset();
    runtime_start_node(ESC_NODE_UNASSIGNED, 0);
    length = payload_prov_uid(payload, local_uid, OTHER_NODE);
    prov_request(ESCBUS_TYPE_PROV_ASSIGN, payload, length, 2000ul);

    CHECK_U16(prov.count, 1u);
    CHECK_U8(prov.bad, 0u);
    CHECK_U8(prov.type, ESCBUS_TYPE_PROV_ACK);
    /* Outputs confirmed safe first; the node number stays in RAM.  The
     * identity page is deliberately never written: that IAP erase hung the
     * part on hardware and never became durable. */
    CHECK_U32(fixture.safe_calls, 1ul);
    CHECK_U32(identity_save_calls, 0ul);
    CHECK_U8(prov.ack.request, ESCBUS_TYPE_PROV_ASSIGN);
    CHECK_U8(prov.ack.status, ESCBUS_PROV_STATUS_OK);
    CHECK_U8(prov.ack.assigned_node, OTHER_NODE);
    /* The ACK's source is already the new address, so the flight controller
     * learns where the next unicast goes from this same frame. */
    CHECK_U8(prov.src, OTHER_NODE);
    CHECK_U8(runtime.local_node, OTHER_NODE);

    /* Nothing was programmed into the identity page. */
    for (index = 0u; index < (uint16_t)ESC_NODE_CONFIG_PAGE_BYTES; index++) {
        CHECK_U8(identity_page[index], 0xFFu);
    }

    /* The identity page went through its own writer, never the loader's flash
     * surface: no application-window erase or program was spent on it. */
    CHECK_U32(illegal_write_calls, 0ul);
    CHECK_U32(erase_calls, 0ul);
    CHECK_U32(program_calls, 0ul);

    /* Maintenance works immediately, in this same loader cycle: a unicast LOCK
     * for the new address is answered by this runtime, with no reset. */
    {
        uint8_t lock_payload[ESCBUS_MAINT_LOCK_LEN];

        (void)payload_lock(lock_payload, OTHER_NODE);
        clock_us = 3000ul;
        peer_request_to(OTHER_NODE, ESCBUS_TYPE_MAINT_LOCK, lock_payload,
                        (uint8_t)ESCBUS_MAINT_LOCK_LEN);
        CHECK_U16(reply.count, 1u);
        CHECK_U8(reply.bad, 0u);
        CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_LOCK);
        CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
        CHECK_U8(reply.ack.node, OTHER_NODE);
    }

    /* The address the node no longer has is not answered. */
    {
        uint8_t stale_payload[ESCBUS_MAINT_LOCK_LEN];
        uint8_t frame[ESCBUS_MAX_FRAME];
        uint8_t frame_len;

        (void)payload_lock(stale_payload, LOCAL_NODE);
        frame_len = peer_build(frame, ESCBUS_ADDR_FC, LOCAL_NODE,
                               ESCBUS_TYPE_MAINT_LOCK, next_seq(),
                               stale_payload,
                               (uint8_t)ESCBUS_MAINT_LOCK_LEN);
        peer_send(frame, frame_len);
        CHECK_U16(reply.count, 0u);
    }
}

static void test_prov_assign_requires_safe_outputs(void)
{
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    printf("-- provisioning: ASSIGN refuses an unconfirmed safe state\n");

    flash_reset();
    runtime_start_node(ESC_NODE_UNASSIGNED, 0);
    fixture.safe_result = 0u;
    length = payload_prov_uid(payload, local_uid, OTHER_NODE);
    prov_request(ESCBUS_TYPE_PROV_ASSIGN, payload, length, 2000ul);

    CHECK_U16(prov.count, 1u);
    CHECK_U8(prov.ack.request, ESCBUS_TYPE_PROV_ASSIGN);
    CHECK_U8(prov.ack.status, ESCBUS_PROV_ERR_STATE);
    CHECK_U8(prov.ack.assigned_node, ESC_NODE_UNASSIGNED);
    CHECK_U8(prov.src, ESCBUS_ADDR_UNASSIGNED);
    /* No page write was attempted: an unconfirmed safe state is not a licence
     * to rewrite the identity. */
    CHECK_U32(fixture.safe_calls, 1ul);
    CHECK_U32(identity_save_calls, 0ul);
    CHECK_U8(runtime.local_node, ESC_NODE_UNASSIGNED);
    CHECK_U8(identity_page[0], 0xFFu);
}

static void test_prov_assign_needs_no_flash_write(void)
{
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;

    printf("-- provisioning: ASSIGN succeeds without touching flash\n");

    flash_reset();
    runtime_start_node(ESC_NODE_UNASSIGNED, 0);
    /* A failing flash backend must not matter: nothing is programmed. */
    identity_save_result = 0u;
    length = payload_prov_uid(payload, local_uid, OTHER_NODE);
    prov_request(ESCBUS_TYPE_PROV_ASSIGN, payload, length, 2000ul);

    CHECK_U16(prov.count, 1u);
    CHECK_U8(prov.ack.request, ESCBUS_TYPE_PROV_ASSIGN);
    CHECK_U8(prov.ack.status, ESCBUS_PROV_STATUS_OK);
    CHECK_U8(prov.ack.assigned_node, OTHER_NODE);
    CHECK_U8(prov.src, OTHER_NODE);
    CHECK_U8(runtime.local_node, OTHER_NODE);
    CHECK_U32(identity_save_calls, 0ul);
    CHECK_U8(identity_page[0], 0xFFu);
}

static void test_prov_from_a_node_is_not_provisioning(void)
{
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t frame[ESCBUS_MAX_FRAME];
    uint8_t length;
    uint8_t frame_len;

    printf("-- provisioning: only the flight controller provisions\n");

    flash_reset();
    runtime_start(0);
    length = payload_prov_uid(payload, local_uid, 2u);
    clock_us = 1000ul;

    /* A sibling node's broadcast is not a provisioning request: the sender is
     * not the flight controller. */
    frame_len = peer_build(frame, OTHER_NODE, ESCBUS_ADDR_BROADCAST,
                           ESCBUS_TYPE_PROV_IDENTIFY, next_seq(), payload,
                           length);
    peer_feed(frame, frame_len);
    reply_decode_prov();
    CHECK_U16(prov.count, 0u);
    CHECK_U32(fixture.tx_calls, 0ul);
    CHECK_U32(led_calls, 0ul);

    /* The same bytes from the flight controller are answered, so the check
     * above is about the source and not about the payload. */
    /* IDENTIFY is not part of the loader any more: it drove the P4.1 blink,
     * which the bench no longer needs, and the answer stays silent so the
     * flight controller cannot mistake it for a node identity. */
    prov_request(ESCBUS_TYPE_PROV_IDENTIFY, payload, length, 1000ul);
    CHECK_U16(prov.count, 0u);
}

static void test_prov_zero_uid_is_silent(void)
{
    static const uint8_t no_uid[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};
    uint8_t payload[ESCBUS_MAX_PAYLOAD];
    uint8_t length;
    uint32_t delay;

    printf("-- provisioning: an all-zero CHIPID is silent\n");

    /* A part whose CHIPID reads as all zero cannot be told apart from any other
     * such part, so it must not announce, acknowledge or accept an identity. */
    flash_reset();
    runtime_start_full(ESC_NODE_UNASSIGNED, no_uid, 0);
    length = payload_prov_discover(payload, 0x1234u, 6u, 3u);
    prov_request(ESCBUS_TYPE_PROV_DISCOVER, payload, length, 1000ul);
    CHECK_U8(runtime.announce_pending, 0u);
    delay = escbus_prov_announce_delay_us(local_uid, 0x1234u, 6u, 3u);
    (void)bootloader_runtime_poll(&runtime, (uint32_t)(1000ul + delay));
    CHECK_U32(fixture.tx_calls, 0ul);
    CHECK_U16(prov.count, 0u);

    length = payload_prov_uid(payload, local_uid, OTHER_NODE);
    prov_request(ESCBUS_TYPE_PROV_ASSIGN, payload, length, 5000ul);
    CHECK_U16(prov.count, 0u);
    CHECK_U32(identity_save_calls, 0ul);
    CHECK_U8(runtime.local_node, ESC_NODE_UNASSIGNED);
}

/*
 * A build with ESCBUS_FIXED_NODE=n reaches bootloader_runtime_init() with n and
 * no PROV exchange of any kind (esc_node_config_load() returns the constant
 * without reading the identity page).  This is the engine's half of that
 * contract: the node is addressable from the first frame, it does not answer a
 * sibling's frames, and nothing writes the identity page.
 */
static void test_fixed_node_answers_without_assign(void)
{
    const uint8_t fixed_node = 5u;   /* stand-in for the compile-time pin */
    uint8_t payload[ESCBUS_MAINT_ENTER_LEN];
    uint8_t index;

    printf("-- provisioning: a fixed node answers without ASSIGN\n");

    flash_reset();
    runtime_start_node(fixed_node, 0);

    /* No PROV_DISCOVER and no PROV_ASSIGN were sent: the session node is the
     * value the build was pinned to. */
    CHECK_U8(runtime.local_node, fixed_node);
    CHECK_U32(prov.count, 0u);

    (void)payload_lock(payload, fixed_node);
    peer_request_to(fixed_node, ESCBUS_TYPE_MAINT_LOCK, payload,
                    (uint8_t)ESCBUS_MAINT_LOCK_LEN);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_LOCK);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.node, fixed_node);

    (void)payload_enter(payload, fixed_node, local_uid, SESSION_NONCE);
    peer_request_to(fixed_node, ESCBUS_TYPE_MAINT_ENTER, payload,
                    (uint8_t)ESCBUS_MAINT_ENTER_LEN);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ENTER);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK(reply.ack.token != 0u);
    CHECK_U8(reply.ack.node, fixed_node);

    /* A pin narrows the address, it does not widen it: another node's unicast
     * is not this node's request. */
    (void)payload_lock(payload, OTHER_NODE);
    peer_request_to(OTHER_NODE, ESCBUS_TYPE_MAINT_LOCK, payload,
                    (uint8_t)ESCBUS_MAINT_LOCK_LEN);
    CHECK_U16(reply.count, 0u);

    /* Nothing wrote the identity page, and it is still blank. */
    CHECK_U32(identity_save_calls, 0ul);
    for (index = 0u; index < (uint8_t)ESC_NODE_CONFIG_RECORD_LEN; index++) {
        CHECK_U8(identity_page[index], 0xFFu);
    }
}

/* ---- ERASE failure step code ---- */

static void test_erase_failure_step_code(void)
{
    uint16_t token;

    printf("-- erase failure step code\n");

    /* A rejected erase command reports step 2 in the ACK series byte. */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    runtime_start(0);
    token = peer_handshake(SESSION_NONCE);
    erase_fail_next = 1ul;
    peer_erase(token, IMAGE_LENGTH, image_crc(), ESCUPDATE_APP_ORIGIN,
               ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ERASE);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_IO);
    CHECK_U8(reply.ack.series, BOOTLOADER_IAP_STEP_ERASE_REJECTED);

    /* A command that completed but did not verify reports step 4. */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    runtime_start(0);
    token = peer_handshake(SESSION_NONCE);
    erase_readback_fail_next = 1ul;
    peer_erase(token, IMAGE_LENGTH, image_crc(), ESCUPDATE_APP_ORIGIN,
               ESCUPDATE_IMAGE_ABI);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ERASE);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_IO);
    CHECK_U8(reply.ack.series, BOOTLOADER_IAP_STEP_ERASE_READBACK);
}

/* ---- The staged application erase ----

 * The window is 83 pages.  A whole-window erase must be observable as one
 * answer per poll with `series` counting the pages already erased, and a page
 * that fails must stop the erase, keep its step code in `series`, and leave the
 * gate locked so every later request is answered ERR_STATE.
 */
static void test_erase_progress(void)
{
    uint8_t payload[ESCBUS_MAINT_ERASE_LEN];
    uint16_t token;
    uint16_t progress;

    printf("-- staged erase progress and failure\n");

    /* ---- every page: one ACK per poll, series 1..N then 0 ---- */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    runtime_start(0);
    token = peer_handshake(SESSION_NONCE);

    (void)payload_erase(payload, token, IMAGE_LENGTH, image_crc(),
                        ESCUPDATE_APP_ORIGIN, ESCUPDATE_IMAGE_ABI);
    peer_request(ESCBUS_TYPE_MAINT_ERASE, payload,
                 (uint8_t)ESCBUS_MAINT_ERASE_LEN);
    CHECK_U8(reply.count, 1u);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    /* One page is erased by the request itself, and it answers that page
     * instead of disappearing until the whole window is done. */
    CHECK_U8(reply.ack.series, 1u);
    CHECK_U16((uint16_t)erase_app_page_calls, 1u);
    CHECK_U32(erase_calls, 2ul);      /* manifest page + application page 1 */

    progress = peer_erase_drain();
    /* Pages 2..82 answer with their count; the page that completes the window
     * answers series 0, so it is the terminal answer and not a progress one. */
    CHECK_U16(progress, (uint16_t)(BOOTLOADER_IAP_APP_PAGES - 2u));
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.series, 0u);   /* terminal answer */
    CHECK_U16((uint16_t)erase_app_page_calls,
              (uint16_t)BOOTLOADER_IAP_APP_PAGES);
    CHECK_U32(illegal_write_calls, 0ul);

    /* The whole window really is erased and the session moved on to RECEIVING,
     * so the first DATA block is accepted. */
    {
        uint8_t data[ESCBUS_MAINT_DATA_MAX_LEN];
        uint8_t chunk_len;

        chunk_len = (uint8_t)(IMAGE_LENGTH > 22u ? 22u : IMAGE_LENGTH);
        (void)payload_data(data, token, 1u, 0ul, &image[0], chunk_len);
        peer_request(ESCBUS_TYPE_MAINT_DATA, data,
                     (uint8_t)(ESCBUS_MAINT_DATA_HEADER_LEN + chunk_len));
        CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
        CHECK_U8(reply.ack.series, 1u);   /* the DATA block sequence, unchanged */
    }

    /* ---- page 6 of 83 fails ---- */
    flash_reset();
    image_build(ESCUPDATE_APP_ORIGIN, 1u);
    runtime_start(0);
    token = peer_handshake(SESSION_NONCE);
    erase_fail_at_page = 6ul;

    (void)payload_erase(payload, token, IMAGE_LENGTH, image_crc(),
                        ESCUPDATE_APP_ORIGIN, ESCUPDATE_IMAGE_ABI);
    peer_request(ESCBUS_TYPE_MAINT_ERASE, payload,
                 (uint8_t)ESCBUS_MAINT_ERASE_LEN);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_STATUS_ACCEPTED);
    CHECK_U8(reply.ack.series, 1u);

    progress = peer_erase_drain();
    /* Pages 2..5 answered with their count, page 6 refused. */
    CHECK_U16(progress, 4u);
    CHECK_U8(reply.ack.request, ESCBUS_TYPE_MAINT_ERASE);
    CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_IO);
    CHECK_U8(reply.ack.series, BOOTLOADER_IAP_STEP_ERASE_REJECTED);
    CHECK_U16((uint16_t)erase_app_page_calls, 6u);

    /* Nothing more is erased and no further page is attempted. */
    {
        uint32_t calls_after = erase_app_page_calls;

        fixture.tx_len = 0u;
        (void)bootloader_runtime_poll(&runtime, clock_us);
        CHECK_U8(fixture.tx_len, 0u);
        CHECK_U32(erase_app_page_calls, calls_after);
    }

    /* Fail-closed: the session is locked, so DATA and a fresh ERASE are both
     * refused with the state error and cost no flash call. */
    {
        uint8_t data[ESCBUS_MAINT_DATA_MAX_LEN];
        uint32_t erase_before = erase_app_page_calls;
        uint8_t chunk_len;

        chunk_len = (uint8_t)(IMAGE_LENGTH > 22u ? 22u : IMAGE_LENGTH);
        (void)payload_data(data, token, 1u, 0ul, &image[0], chunk_len);
        peer_request(ESCBUS_TYPE_MAINT_DATA, data,
                     (uint8_t)(ESCBUS_MAINT_DATA_HEADER_LEN + chunk_len));
        CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);

        (void)payload_erase(payload, token, IMAGE_LENGTH, image_crc(),
                            ESCUPDATE_APP_ORIGIN, ESCUPDATE_IMAGE_ABI);
        peer_request(ESCBUS_TYPE_MAINT_ERASE, payload,
                     (uint8_t)ESCBUS_MAINT_ERASE_LEN);
        CHECK_U8(reply.ack.status, ESCBUS_MAINT_ERR_STATE);
        CHECK_U32(erase_app_page_calls, erase_before);
    }

    /* And the loader never hands off, whatever the deadline says: the manifest
     * was invalidated and the session holds the window. */
    (void)bootloader_runtime_poll(&runtime, AFTER_DEADLINE);
    CHECK_U32(fixture.handoff_calls, 0ul);
}

int main(void)
{
    printf("bootloader runtime host tests\n");

    test_write_range_policy();
    test_mailbox_codec();
    test_boot_decision();
    test_full_transfer();
    test_erase_failure_step_code();
    test_erase_progress();
    test_warm_entry();
    test_pre_erase_refusal();
    test_post_commit_readback_failure();
    test_abort();
    test_own_echo();
    test_prov_unassigned_stays_in_loader();
    test_prov_discover_announces_in_slot();
    test_prov_assign_persists_and_enables_maintenance();
    test_prov_assign_requires_safe_outputs();
    test_prov_assign_needs_no_flash_write();
    test_prov_from_a_node_is_not_provisioning();
    test_prov_zero_uid_is_silent();
    test_fixed_node_answers_without_assign();

    printf("\n%d checks, %d failure(s)\n", checks, failures);
    return failures != 0 ? 1 : 0;
}
