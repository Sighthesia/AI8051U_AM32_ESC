/*
 * Host tests for the pure startup-window policy.
 *
 * The firmware policy (firmware/Bootloader/Src/boot_window.c) and the real
 * Task 2 session/manifest codec are compiled directly.  The host-only RAM IAP
 * model supplies flash bytes for integration fixtures; boot_window.c itself
 * never includes it.  The read callback below is the only bridge.
 */

#include <stdio.h>

#include "boot_window.h"
#include "iap_model.h"

#define LOCAL_NODE      ((uint8_t)3u)
#define SESSION_NONCE   ((uint16_t)0x2468u)
#define SESSION_TOKEN   ((uint16_t)0x1357u)
#define TEST_IMAGE_LEN  0x220u
#define TEST_TIMEOUT_US ((uint32_t)BOOT_WINDOW_TIMEOUT_US)

typedef struct fixture_reads {
    uint32_t calls;
    uint32_t manifest_reads;
    uint32_t identity_reads;
    uint32_t reset_reads;
    uint32_t image_reads;
    uint32_t image_bytes;
    uint32_t first_image_address;
    uint32_t last_image_address;
    uint16_t largest_request;
    uint32_t fail_at_call;
    uint8_t partial_on_failure;
} fixture_reads_t;

static const uint8_t local_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u
};

/* 16 bytes whose CRC32/ISO-HDLC is exactly zero. */
static uint8_t zero_crc_image[TEST_IMAGE_LEN];

static iap_model_t model;
static fixture_reads_t reads;
static boot_window_t window;
static uint8_t image[TEST_IMAGE_LEN];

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

#define CHECK(condition) check_impl((condition) != 0, #condition, __LINE__)

static void check_state_impl(boot_window_state_t actual,
                             boot_window_state_t expected,
                             int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: window state %d, expected %d\n",
               line, (int)actual, (int)expected);
    }
}

#define CHECK_STATE(actual, expected) \
    check_state_impl((actual), (expected), __LINE__)

static void check_u16(uint16_t actual, uint16_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%04X, expected 0x%04X\n",
               line, (unsigned int)actual, (unsigned int)expected);
    }
}

#define CHECK_U16(actual, expected) check_u16((actual), (expected), __LINE__)

static void check_u32(uint32_t actual, uint32_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%08lX, expected 0x%08lX\n",
               line, (unsigned long)actual, (unsigned long)expected);
    }
}

#define CHECK_U32(actual, expected) check_u32((actual), (expected), __LINE__)

static uint32_t at_time(uint32_t start_us, uint32_t delta_us)
{
    return (uint32_t)(start_us + delta_us);
}

static uint8_t *flash_pointer(uint32_t address)
{
    return &model.flash[(uint32_t)(address - IAP_MODEL_FLASH_BASE)];
}

static void fixture_reset(void)
{
    iap_model_init(&model);
    reads.calls = 0ul;
    reads.manifest_reads = 0ul;
    reads.identity_reads = 0ul;
    reads.reset_reads = 0ul;
    reads.image_reads = 0ul;
    reads.image_bytes = 0ul;
    reads.first_image_address = 0ul;
    reads.last_image_address = 0ul;
    reads.largest_request = 0u;
    reads.fail_at_call = 0ul;
    reads.partial_on_failure = 0u;
}

/*
 * Host fixture bridge: a real IAP read callback would copy from code flash.
 * Here the modeled flash array is the source.  A partial/failed read copies
 * only part of the buffer before returning failure so the policy must discard
 * it and stay in the loader.
 */
static boot_window_read_result_t fixture_read(void *context,
                                              uint32_t address,
                                              uint8_t *destination,
                                              uint16_t length)
{
    fixture_reads_t *stats;
    uint32_t index;
    uint32_t offset;

    stats = (fixture_reads_t *)context;
    stats->calls++;
    if (length > stats->largest_request) {
        stats->largest_request = length;
    }
    if (address == BOOT_WINDOW_MANIFEST_ADDRESS
        && length == ESCUPDATE_MANIFEST_LEN) {
        stats->manifest_reads++;
    } else if (stats->image_reads == 0ul
               && stats->first_image_address == 0ul
               && address
                   == ESCUPDATE_APP_ORIGIN + ESCUPDATE_IDENTITY_OFFSET
               && length == ESCUPDATE_IDENTITY_LEN) {
        stats->identity_reads++;
    } else if (stats->image_reads == 0ul
               && stats->first_image_address == 0ul
               && address == ESCUPDATE_APP_ORIGIN && length == 3u) {
        stats->reset_reads++;
    } else {
        stats->image_reads++;
        stats->image_bytes += (uint32_t)length;
        if (stats->image_reads == 1u) {
            stats->first_image_address = address;
        }
        stats->last_image_address = address;
    }

    if (stats->fail_at_call != 0ul && stats->calls >= stats->fail_at_call) {
        if (stats->partial_on_failure != 0u && length > 1u) {
            for (index = 0ul; index < (uint32_t)(length / 2u); index++) {
                destination[index] = 0xA5u;
            }
        }
        return BOOT_WINDOW_READ_FAILED;
    }

    if (address < IAP_MODEL_FLASH_BASE || address >= IAP_MODEL_FLASH_END) {
        return BOOT_WINDOW_READ_FAILED;
    }
    if ((uint32_t)length > IAP_MODEL_FLASH_END - address) {
        return BOOT_WINDOW_READ_FAILED;
    }
    offset = (uint32_t)(address - IAP_MODEL_FLASH_BASE);
    for (index = 0ul; index < (uint32_t)length; index++) {
        destination[index] = model.flash[offset + index];
    }
    return BOOT_WINDOW_READ_OK;
}

static void start_window(uint32_t now_us)
{
    boot_window_init(&window, local_uid, LOCAL_NODE, now_us,
                     fixture_read, &reads);
}

static void fill_manifest(escupdate_manifest_t *manifest,
                          uint16_t image_length,
                          uint32_t crc32)
{
    manifest->magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest->abi = ESCUPDATE_MANIFEST_ABI;
    manifest->image_length = image_length;
    manifest->crc32 = crc32;
    manifest->generation = (uint16_t)9u;
    manifest->target_origin = ESCUPDATE_APP_ORIGIN;
    manifest->image_abi = ESCUPDATE_IMAGE_ABI;
}

static void build_image(uint8_t *data, uint16_t length)
{
    uint16_t index;

    for (index = 0u; index < length; index++) {
        data[index] = (uint8_t)(((uint32_t)index * 7ul + 3ul) & 0xFFul);
    }
    data[0] = ESCUPDATE_RESET_OPCODE;
    data[1] = 0x10u;
    data[2] = 0x03u;
    CHECK(escupdate_identity_encode(ESCUPDATE_APP_ORIGIN,
                                    ESCUPDATE_IMAGE_ABI,
                                    &data[ESCUPDATE_IDENTITY_OFFSET],
                                    ESCUPDATE_IDENTITY_LEN) == ESCUPDATE_OK);
}

static void store_manifest_bytes(const uint8_t *raw)
{
    uint8_t *destination;
    uint16_t index;

    destination = flash_pointer(BOOT_WINDOW_MANIFEST_ADDRESS);
    for (index = 0u; index < ESCUPDATE_MANIFEST_LEN; index++) {
        destination[index] = raw[index];
    }
}

/*
 * Write `written` image bytes and commit a manifest that declares `declared`
 * bytes.  iap_manifest_commit() verifies the declared prefix, matching the
 * Task 2 commit-last rule.
 */
static void make_app(const uint8_t *data, uint16_t written, uint16_t declared)
{
    escupdate_manifest_t manifest;

    fill_manifest(&manifest, declared, escupdate_crc32(data, declared));
    CHECK(iap_manifest_invalidate(&model, &manifest) == IAP_OK);
    CHECK(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, written)
          == IAP_OK);
    CHECK(iap_manifest_commit(&model, &manifest) == IAP_OK);
}

static void make_valid_app(const uint8_t *data, uint16_t length)
{
    make_app(data, length, length);
}

static boot_window_state_t expire_now(void)
{
    start_window(1000ul);
    return boot_window_poll(&window, at_time(1000ul, TEST_TIMEOUT_US));
}

static void fill_message(escupdate_message_t *msg, escupdate_kind_t kind)
{
    uint8_t index;

    msg->kind = kind;
    msg->node = LOCAL_NODE;
    for (index = 0u; index < 7u; index++) {
        msg->uid[index] = local_uid[index];
    }
    msg->nonce = SESSION_NONCE;
    msg->token = SESSION_TOKEN;
    msg->sequence = 0u;
    msg->offset = ESCUPDATE_APP_ORIGIN;
    msg->length = (uint16_t)1u;
}

static boot_window_state_t send_kind(escupdate_kind_t kind,
                                     uint16_t issued_token,
                                     uint32_t now_us)
{
    escupdate_message_t msg;

    fill_message(&msg, kind);
    return boot_window_accept_message(&window, &msg, issued_token, now_us);
}

static void test_idle_deadline_boundaries(void)
{
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    start_window(1000ul);

    /* No RX data at all: the scheduled poll is what advances the deadline. */
    CHECK_STATE(boot_window_poll(&window, at_time(1000ul,
                                                  TEST_TIMEOUT_US - 1u)),
                BOOT_WINDOW_WAITING);
    CHECK_U32(reads.calls, 0ul);

    CHECK_STATE(boot_window_poll(&window, at_time(1000ul, TEST_TIMEOUT_US)),
                BOOT_WINDOW_BOOT_APP);
    CHECK_U32(reads.manifest_reads, 1ul);
    CHECK_U32(reads.image_reads, 17ul);
    CHECK_U32(reads.image_bytes, (uint32_t)TEST_IMAGE_LEN);

    /* Latched: later polls do not read or change the decision. */
    CHECK_STATE(boot_window_poll(&window,
                                 at_time(1000ul, TEST_TIMEOUT_US + 5000ul)),
                BOOT_WINDOW_BOOT_APP);
    CHECK_U32(reads.calls, 20ul);
}

static void test_loader_boundary_without_manifest(void)
{
    fixture_reset();
    start_window(1000ul);

    CHECK_STATE(boot_window_poll(&window, at_time(1000ul,
                                                  TEST_TIMEOUT_US - 1u)),
                BOOT_WINDOW_WAITING);
    CHECK_STATE(boot_window_poll(&window, at_time(1000ul, TEST_TIMEOUT_US)),
                BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(reads.manifest_reads, 1ul);
    CHECK_U32(reads.image_reads, 0ul);

    CHECK_STATE(boot_window_poll(&window,
                                 at_time(1000ul, TEST_TIMEOUT_US + 1ul)),
                BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(reads.calls, 1ul);
}

static void test_deadline_rollover(void)
{
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);

    start_window((uint32_t)0xFFFFFF00ul);
    CHECK_STATE(boot_window_poll(&window,
                                 at_time((uint32_t)0xFFFFFF00ul,
                                         TEST_TIMEOUT_US - 1u)),
                BOOT_WINDOW_WAITING);
    CHECK_STATE(boot_window_poll(&window,
                                 at_time((uint32_t)0xFFFFFF00ul,
                                         TEST_TIMEOUT_US)),
                BOOT_WINDOW_BOOT_APP);

    /* A clock that wraps between two adjacent polls is still one step. */
    start_window((uint32_t)0xFFFFFFFFul);
    CHECK_STATE(boot_window_poll(&window, 0ul), BOOT_WINDOW_WAITING);
}

static void test_enter_requires_external_lock(void)
{
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    start_window(1000ul);

    /* ENTER before the externally delivered LOCK is refused. */
    CHECK_STATE(send_kind(ESCUPDATE_KIND_ENTER, SESSION_TOKEN, 1100ul),
                BOOT_WINDOW_WAITING);
    CHECK(window.session.state == ESCUPDATE_STATE_UNLOCKED);

    /* LOCK alone is not a handshake; it only establishes the precondition. */
    CHECK_STATE(send_kind(ESCUPDATE_KIND_LOCK, 0u, 1200ul),
                BOOT_WINDOW_WAITING);
    CHECK(window.session.state == ESCUPDATE_STATE_LOCKED);

    CHECK_STATE(send_kind(ESCUPDATE_KIND_ENTER, SESSION_TOKEN, 1300ul),
                BOOT_WINDOW_HELD);
    CHECK(window.session.state == ESCUPDATE_STATE_ACTIVE);
    CHECK_U16(window.session.nonce, SESSION_NONCE);
    CHECK_U16(window.session.token, SESSION_TOKEN);

    /* A held window ignores the startup deadline and performs no boot read. */
    CHECK_STATE(boot_window_poll(&window,
                                 at_time(1000ul, TEST_TIMEOUT_US + 1ul)),
                BOOT_WINDOW_HELD);
    CHECK_U32(reads.calls, 0ul);
}

static void test_rejected_handshake_does_not_hold(void)
{
    escupdate_message_t msg;

    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    start_window(1000ul);

    fill_message(&msg, ESCUPDATE_KIND_LOCK);
    msg.node = (uint8_t)(LOCAL_NODE + 1u);
    CHECK_STATE(boot_window_accept_message(&window, &msg, 0u, 1100ul),
                BOOT_WINDOW_WAITING);
    CHECK(window.session.state == ESCUPDATE_STATE_UNLOCKED);

    CHECK_STATE(send_kind(ESCUPDATE_KIND_LOCK, 0u, 1200ul),
                BOOT_WINDOW_WAITING);
    CHECK(window.session.state == ESCUPDATE_STATE_LOCKED);

    fill_message(&msg, ESCUPDATE_KIND_ENTER);
    msg.node = (uint8_t)(LOCAL_NODE + 1u);
    CHECK_STATE(boot_window_accept_message(&window, &msg, SESSION_TOKEN,
                                           1300ul),
                BOOT_WINDOW_WAITING);
    CHECK(window.session.state == ESCUPDATE_STATE_LOCKED);

    fill_message(&msg, ESCUPDATE_KIND_ENTER);
    msg.uid[6] = (uint8_t)(msg.uid[6] ^ 0xFFu);
    CHECK_STATE(boot_window_accept_message(&window, &msg, SESSION_TOKEN,
                                           1400ul),
                BOOT_WINDOW_WAITING);

    fill_message(&msg, ESCUPDATE_KIND_ENTER);
    msg.nonce = (uint16_t)0u;
    CHECK_STATE(boot_window_accept_message(&window, &msg, SESSION_TOKEN,
                                           1500ul),
                BOOT_WINDOW_WAITING);

    fill_message(&msg, ESCUPDATE_KIND_ENTER);
    CHECK_STATE(boot_window_accept_message(&window, &msg, (uint16_t)0u,
                                           1600ul),
                BOOT_WINDOW_WAITING);
    CHECK_U16(window.session.token, (uint16_t)0u);

    /* Rejections never moved the deadline, so a valid ENTER still holds. */
    CHECK_U32(window.start_us, 1000ul);
    CHECK_STATE(send_kind(ESCUPDATE_KIND_ENTER, SESSION_TOKEN, 1700ul),
                BOOT_WINDOW_HELD);
}

static void test_hello_lock_alone_and_junk_do_not_extend_deadline(void)
{
    escupdate_message_t msg;

    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    start_window(1000ul);

    /* Invalid/incomplete candidate input is not an ENTER. */
    fill_message(&msg, ESCUPDATE_KIND_NONE);
    CHECK_STATE(boot_window_accept_message(&window, &msg, SESSION_TOKEN,
                                           2000ul),
                BOOT_WINDOW_WAITING);
    CHECK(window.session.state == ESCUPDATE_STATE_UNLOCKED);

    /* A non-handshake command must not establish the lock indirectly. */
    CHECK_STATE(send_kind(ESCUPDATE_KIND_ABORT, SESSION_TOKEN, 2500ul),
                BOOT_WINDOW_WAITING);
    CHECK(window.session.state == ESCUPDATE_STATE_UNLOCKED);

    /* A completed identity/lock exchange alone still cannot hold the loader. */
    CHECK_STATE(send_kind(ESCUPDATE_KIND_LOCK, 0u, 3000ul),
                BOOT_WINDOW_WAITING);

    fill_message(&msg, ESCUPDATE_KIND_ENTER);
    msg.node = (uint8_t)(LOCAL_NODE + 1u);
    CHECK_STATE(boot_window_accept_message(&window, &msg, SESSION_TOKEN,
                                           at_time(1000ul,
                                                   TEST_TIMEOUT_US - 1u)),
                BOOT_WINDOW_WAITING);
    CHECK_U32(window.start_us, 1000ul);

    CHECK_STATE(boot_window_poll(&window, at_time(1000ul, TEST_TIMEOUT_US)),
                BOOT_WINDOW_BOOT_APP);
    CHECK_U32(reads.calls, 20ul);
}

static void test_exact_deadline_beats_valid_enter(void)
{
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    start_window(1000ul);

    CHECK_STATE(send_kind(ESCUPDATE_KIND_LOCK, 0u, 1100ul),
                BOOT_WINDOW_WAITING);
    CHECK_STATE(send_kind(ESCUPDATE_KIND_ENTER, SESSION_TOKEN,
                          at_time(1000ul, TEST_TIMEOUT_US)),
                BOOT_WINDOW_BOOT_APP);
    CHECK(window.session.state == ESCUPDATE_STATE_LOCKED);
    CHECK_U32(reads.calls, 20ul);
}

static void test_late_enter_cannot_reverse_latched_loader(void)
{
    fixture_reset();
    start_window(1000ul);

    CHECK_STATE(boot_window_poll(&window, at_time(1000ul, TEST_TIMEOUT_US)),
                BOOT_WINDOW_BOOT_LOADER);
    CHECK_STATE(send_kind(ESCUPDATE_KIND_LOCK, 0u,
                          at_time(1000ul, TEST_TIMEOUT_US + 1000ul)),
                BOOT_WINDOW_BOOT_LOADER);
    CHECK_STATE(send_kind(ESCUPDATE_KIND_ENTER, SESSION_TOKEN,
                          at_time(1000ul, TEST_TIMEOUT_US + 2000ul)),
                BOOT_WINDOW_BOOT_LOADER);
    CHECK(window.session.state == ESCUPDATE_STATE_UNLOCKED);
    CHECK_U32(reads.calls, 1ul);
}

static void test_manifest_rejections_latch_loader(void)
{
    escupdate_manifest_t manifest;
    uint8_t raw[ESCUPDATE_MANIFEST_LEN];
    uint16_t index;

    /* Missing: blank manifest page. */
    fixture_reset();
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(reads.manifest_reads, 1ul);
    CHECK_U32(reads.image_reads, 0ul);

    /* Pending: correct fields, commit bytes still FF FF. */
    fixture_reset();
    fill_manifest(&manifest, (uint16_t)TEST_IMAGE_LEN, 0x12345678ul);
    CHECK(escupdate_manifest_encode_pending(&manifest, raw,
                                            ESCUPDATE_MANIFEST_LEN)
          == ESCUPDATE_OK);
    store_manifest_bytes(raw);
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);

    /* Torn: first commit byte present, second not. */
    fixture_reset();
    CHECK(escupdate_manifest_encode_committed(&manifest, raw,
                                              ESCUPDATE_MANIFEST_LEN)
          == ESCUPDATE_OK);
    raw[ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u] = 0x00u;
    store_manifest_bytes(raw);
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);

    /* Invalid: committed marker but wrong magic. */
    fixture_reset();
    CHECK(escupdate_manifest_encode_committed(&manifest, raw,
                                              ESCUPDATE_MANIFEST_LEN)
          == ESCUPDATE_OK);
    raw[0] = (uint8_t)(raw[0] ^ 0xFFu);
    store_manifest_bytes(raw);
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(reads.image_reads, 0ul);

    /* Invalid declared length: committed marker, zero image length. */
    fixture_reset();
    CHECK(escupdate_manifest_encode_committed(&manifest, raw,
                                              ESCUPDATE_MANIFEST_LEN)
          == ESCUPDATE_OK);
    for (index = 6u; index < 8u; index++) {
        raw[index] = 0u;
    }
    store_manifest_bytes(raw);
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);
}

static void test_read_failures_latch_loader(void)
{
    /* Manifest read fails: no image read is attempted. */
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    reads.fail_at_call = 1ul;
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(reads.calls, 1ul);
    CHECK_U32(reads.image_reads, 0ul);

    /* Partial manifest read is still a failure; bytes are discarded. */
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    reads.fail_at_call = 1ul;
    reads.partial_on_failure = 1u;
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);

    /* Image read fails after two successful blocks. */
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    reads.fail_at_call = 6ul;
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(reads.calls, 6ul);
    CHECK_U32(reads.image_reads, 3ul);

    /* Partial image read is a failed read, not a shorter valid image. */
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    reads.fail_at_call = 4ul;
    reads.partial_on_failure = 1u;
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);
}

static void test_crc_mismatch_latches_loader(void)
{
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    flash_pointer(ESCUPDATE_APP_ORIGIN)[4] =
        (uint8_t)(flash_pointer(ESCUPDATE_APP_ORIGIN)[4] ^ 0xFFu);

    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(reads.manifest_reads, 1ul);
    CHECK_U32(reads.image_reads, 17ul);
    CHECK_U32(reads.image_bytes, (uint32_t)TEST_IMAGE_LEN);
}

static void test_valid_commit_and_zero_crc_boot_app(void)
{
    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_APP);

    fixture_reset();
    CHECK(escupdate_crc32(zero_crc_image, (uint16_t)TEST_IMAGE_LEN) == 0ul);
    make_valid_app(zero_crc_image, (uint16_t)TEST_IMAGE_LEN);
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_APP);
}

static void test_declared_length_and_bounded_reads(void)
{
    fixture_reset();
    make_app(image, (uint16_t)TEST_IMAGE_LEN,
             (uint16_t)ESCUPDATE_IMAGE_MIN_BYTES);

    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_APP);
    CHECK_U32(reads.manifest_reads, 1ul);
    CHECK_U32(reads.image_reads, 17ul);
    CHECK_U32(reads.image_bytes, (uint32_t)ESCUPDATE_IMAGE_MIN_BYTES);
    CHECK_U32(reads.first_image_address, ESCUPDATE_APP_ORIGIN);
    CHECK_U32(reads.last_image_address,
              (uint32_t)(ESCUPDATE_APP_ORIGIN + 512ul));
    CHECK(reads.largest_request <= (uint16_t)BOOT_WINDOW_MAX_READ_BYTES);
}

static void test_decision_is_one_shot(void)
{
    uint8_t blank[ESCUPDATE_MANIFEST_LEN];
    uint16_t index;

    fixture_reset();
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_APP);
    CHECK_U32(reads.calls, 20ul);

    for (index = 0u; index < ESCUPDATE_MANIFEST_LEN; index++) {
        blank[index] = 0xFFu;
    }
    store_manifest_bytes(blank);
    CHECK_STATE(boot_window_poll(&window,
                                 at_time(1000ul, TEST_TIMEOUT_US + 100ul)),
                BOOT_WINDOW_BOOT_APP);
    CHECK_STATE(send_kind(ESCUPDATE_KIND_LOCK, 0u,
                          at_time(1000ul, TEST_TIMEOUT_US + 200ul)),
                BOOT_WINDOW_BOOT_APP);
    CHECK_STATE(send_kind(ESCUPDATE_KIND_ENTER, SESSION_TOKEN,
                          at_time(1000ul, TEST_TIMEOUT_US + 300ul)),
                BOOT_WINDOW_BOOT_APP);
    CHECK_U32(reads.calls, 20ul);

    fixture_reset();
    CHECK_STATE(expire_now(), BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(reads.calls, 1ul);
    make_valid_app(image, (uint16_t)TEST_IMAGE_LEN);
    CHECK_STATE(boot_window_poll(&window,
                                 at_time(1000ul, TEST_TIMEOUT_US + 400ul)),
                BOOT_WINDOW_BOOT_LOADER);
    CHECK_U32(reads.calls, 1ul);
}

static void test_missing_reader_latches_loader(void)
{
    fixture_reset();
    boot_window_init(&window, local_uid, LOCAL_NODE, 1000ul, 0, 0);
    CHECK_STATE(boot_window_poll(&window, at_time(1000ul, TEST_TIMEOUT_US)),
                BOOT_WINDOW_BOOT_LOADER);
}

int main(void)
{
    static const uint8_t zero_tail[4] = { 0xBBu, 0xCEu, 0x2Cu, 0xA1u };
    uint16_t index;

    build_image(image, (uint16_t)TEST_IMAGE_LEN);
    build_image(zero_crc_image, (uint16_t)TEST_IMAGE_LEN);
    for (index = 0u; index < 4u; index++) {
        zero_crc_image[TEST_IMAGE_LEN - 4u + index] = zero_tail[index];
    }

    test_idle_deadline_boundaries();
    test_loader_boundary_without_manifest();
    test_deadline_rollover();
    test_enter_requires_external_lock();
    test_rejected_handshake_does_not_hold();
    test_hello_lock_alone_and_junk_do_not_extend_deadline();
    test_exact_deadline_beats_valid_enter();
    test_late_enter_cannot_reverse_latched_loader();
    test_manifest_rejections_latch_loader();
    test_read_failures_latch_loader();
    test_crc_mismatch_latches_loader();
    test_valid_commit_and_zero_crc_boot_app();
    test_declared_length_and_bounded_reads();
    test_decision_is_one_shot();
    test_missing_reader_latches_loader();

    printf("%d checks, %d failures\n", checks, failures);
    if (checks == 0) {
        printf("FAIL: no checks ran\n");
        return 1;
    }
    if (failures != 0) {
        return 1;
    }
    printf("PASS\n");
    return 0;
}
