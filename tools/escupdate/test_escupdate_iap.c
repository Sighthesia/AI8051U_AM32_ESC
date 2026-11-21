/*
 * Host tests for the RAM IAP model and its interaction with the real update
 * session/manifest module.
 *
 * The model and the product escupdate_protocol.c are compiled directly; no
 * copy of the manifest layout, CRC or address map exists here beyond the
 * constants imported from the headers.
 */

#include <stdio.h>

#include "iap_model.h"

#define LOCAL_NODE      3u
#define SESSION_NONCE   0x2468u
#define SESSION_TOKEN   0x1357u
#define TEST_IMAGE_LEN  ((uint16_t)ESCUPDATE_IMAGE_MIN_BYTES)

static const uint8_t local_uid[7] = {
    0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u
};

static iap_model_t model;
static uint8_t snapshot[IAP_MODEL_FLASH_BYTES];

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

static void check_iap_result(iap_result_t actual,
                             iap_result_t expected,
                             int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: iap result %d, expected %d\n",
               line, (int)actual, (int)expected);
    }
}

static void check_session_result(escupdate_result_t actual,
                                 escupdate_result_t expected,
                                 int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: session result %d, expected %d\n",
               line, (int)actual, (int)expected);
    }
}

static void check_action(escupdate_action_t actual,
                         escupdate_action_t expected,
                         int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: action %d, expected %d\n",
               line, (int)actual, (int)expected);
    }
}

static void check_state(const escupdate_session_t *session,
                        escupdate_state_t expected,
                        int line)
{
    checks++;
    if (session->state != expected) {
        failures++;
        printf("FAIL line %d: state %d, expected %d\n",
               line, (int)session->state, (int)expected);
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

static void check_region_value(uint32_t address,
                               uint8_t expected,
                               uint32_t length,
                               int line)
{
    uint32_t index;
    uint32_t offset;

    checks++;
    offset = (uint32_t)(address - IAP_MODEL_FLASH_BASE);
    for (index = 0ul; index < length; index++) {
        if (model.flash[offset + index] != expected) {
            failures++;
            printf("FAIL line %d: 0x%06lX is 0x%02X, expected 0x%02X\n",
                   line, (unsigned long)(address + index),
                   (unsigned int)model.flash[offset + index],
                   (unsigned int)expected);
            return;
        }
    }
}

static void check_region_bytes(uint32_t address,
                               const uint8_t *expected,
                               uint32_t length,
                               int line)
{
    uint32_t index;
    uint32_t offset;

    checks++;
    offset = (uint32_t)(address - IAP_MODEL_FLASH_BASE);
    for (index = 0ul; index < length; index++) {
        if (model.flash[offset + index] != expected[index]) {
            failures++;
            printf("FAIL line %d: 0x%06lX is 0x%02X, expected 0x%02X\n",
                   line, (unsigned long)(address + index),
                   (unsigned int)model.flash[offset + index],
                   (unsigned int)expected[index]);
            return;
        }
    }
}

static void check_region_unchanged(uint32_t address,
                                   uint32_t length,
                                   int line)
{
    uint32_t index;
    uint32_t offset;

    checks++;
    offset = (uint32_t)(address - IAP_MODEL_FLASH_BASE);
    for (index = 0ul; index < length; index++) {
        if (model.flash[offset + index] != snapshot[offset + index]) {
            failures++;
            printf("FAIL line %d: guard byte 0x%06lX changed 0x%02X -> 0x%02X\n",
                   line, (unsigned long)(address + index),
                   (unsigned int)snapshot[offset + index],
                   (unsigned int)model.flash[offset + index]);
            return;
        }
    }
}

static void check_manifest(const escupdate_manifest_t *actual,
                           const escupdate_manifest_t *expected,
                           int line)
{
    checks++;
    if (actual->magic != expected->magic
        || actual->abi != expected->abi
        || actual->image_length != expected->image_length
        || actual->crc32 != expected->crc32
        || actual->generation != expected->generation) {
        failures++;
        printf("FAIL line %d: manifest fields differ\n", line);
    }
}

#define CHECK(condition) check_impl((condition), #condition, __LINE__)
#define CHECK_RESULT(actual, expected) \
    check_iap_result((actual), (expected), __LINE__)
#define CHECK_SESSION(actual, expected) \
    check_session_result((actual), (expected), __LINE__)
#define CHECK_ACTION(actual, expected) check_action((actual), (expected), __LINE__)
#define CHECK_STATE(session, expected) check_state((session), (expected), __LINE__)
#define CHECK_U16(actual, expected) check_u16((actual), (expected), __LINE__)
#define CHECK_U32(actual, expected) check_u32((actual), (expected), __LINE__)
#define CHECK_ERASED(address, length) \
    check_region_value((address), 0xFFu, (length), __LINE__)
#define CHECK_UNCHANGED(address, length) \
    check_region_unchanged((address), (length), __LINE__)
#define CHECK_BYTES(address, expected, length) \
    check_region_bytes((address), (expected), (length), __LINE__)
#define CHECK_MANIFEST(actual, expected) \
    check_manifest((actual), (expected), __LINE__)

/* Test setup only: writes the model array outside the IAP operations. */
static void seed_flash(uint32_t address, uint8_t value, uint32_t length)
{
    uint32_t index;
    uint32_t offset;

    offset = (uint32_t)(address - IAP_MODEL_FLASH_BASE);
    for (index = 0ul; index < length; index++) {
        model.flash[offset + index] = value;
    }
}

static void seed_flash_bytes(uint32_t address,
                             const uint8_t *data,
                             uint16_t length)
{
    uint16_t index;
    uint32_t offset;

    offset = (uint32_t)(address - IAP_MODEL_FLASH_BASE);
    for (index = 0u; index < length; index++) {
        model.flash[offset + index] = data[index];
    }
}

static void seed_guards(void)
{
    seed_flash(IAP_MODEL_FLASH_BASE, 0xA5u,
               ESCUPDATE_APP_ORIGIN - IAP_MODEL_FLASH_BASE);
    seed_flash(IAP_MODEL_PROTECTED_ADDRESS, 0xC3u, 512ul);
    seed_flash(IAP_MODEL_PROTECTED_ADDRESS + 512ul, 0x5Au,
               IAP_MODEL_FLASH_END - IAP_MODEL_PROTECTED_ADDRESS - 512ul);
}

static void snapshot_flash(void)
{
    uint32_t index;

    for (index = 0ul; index < IAP_MODEL_FLASH_BYTES; index++) {
        snapshot[index] = model.flash[index];
    }
}

static void fill_pattern(uint8_t *data, uint16_t length, uint8_t seed)
{
    uint16_t index;

    for (index = 0u; index < length; index++) {
        data[index] = (uint8_t)((uint16_t)seed + (uint16_t)(index * 7u));
    }
}

static void manifest_for(escupdate_manifest_t *manifest,
                         uint16_t image_length,
                         uint32_t crc32,
                         uint16_t generation)
{
    manifest->magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest->abi = ESCUPDATE_MANIFEST_ABI;
    manifest->image_length = image_length;
    manifest->crc32 = crc32;
    manifest->generation = generation;
    manifest->target_origin = ESCUPDATE_APP_ORIGIN;
    manifest->image_abi = ESCUPDATE_IMAGE_ABI;
}

static iap_result_t program_image(const uint8_t *image, uint16_t length)
{
    uint16_t chunk;
    uint16_t offset;
    iap_result_t result;

    offset = 0u;
    while (offset < length) {
        chunk = (uint16_t)(length - offset);
        if (chunk > (uint16_t)ESCUPDATE_MAX_CHUNK_BYTES) {
            chunk = (uint16_t)ESCUPDATE_MAX_CHUNK_BYTES;
        }
        result = iap_write_chunk(&model,
                                 ESCUPDATE_APP_ORIGIN + (uint32_t)offset,
                                 &image[offset], chunk);
        if (result != IAP_OK) {
            return result;
        }
        offset = (uint16_t)(offset + chunk);
    }
    return IAP_OK;
}

static void prepare_pending(const uint8_t *image,
                            uint16_t length,
                            uint16_t generation,
                            escupdate_manifest_t *manifest)
{
    iap_model_init(&model);
    manifest_for(manifest, length, escupdate_crc32(image, length), generation);
    CHECK_RESULT(iap_manifest_invalidate(&model, manifest), IAP_OK);
    CHECK_RESULT(program_image(image, length), IAP_OK);
}

static void prepare_committed(const uint8_t *image,
                              uint16_t length,
                              uint16_t generation,
                              escupdate_manifest_t *manifest)
{
    prepare_pending(image, length, generation, manifest);
    CHECK_RESULT(iap_manifest_commit(&model, manifest), IAP_OK);
}

/* Positive setup: a real, confirmed invalidation, never a direct latch write. */
static void arm_app_updates(void)
{
    escupdate_manifest_t pending;

    manifest_for(&pending, TEST_IMAGE_LEN, 0ul, 0x1234u);
    CHECK_RESULT(iap_manifest_invalidate(&model, &pending), IAP_OK);
}

static uint8_t manifest_raw(uint16_t offset)
{
    return model.flash[(uint32_t)(IAP_MODEL_MANIFEST_ADDRESS
                                  - IAP_MODEL_FLASH_BASE) + offset];
}

static void message_init(escupdate_message_t *msg, escupdate_kind_t kind)
{
    uint8_t index;

    msg->kind = kind;
    msg->node = LOCAL_NODE;
    for (index = 0u; index < 7u; index++) {
        msg->uid[index] = 0u;
    }
    msg->nonce = 0u;
    msg->token = 0u;
    msg->sequence = 0u;
    msg->offset = 0ul;
    msg->length = 0u;
}

static void session_start_active(escupdate_session_t *session)
{
    escupdate_message_t msg;
    escupdate_action_t action;
    uint8_t index;

    escupdate_session_init(session, local_uid, LOCAL_NODE);
    message_init(&msg, ESCUPDATE_KIND_LOCK);
    CHECK_SESSION(escupdate_session_accept(session, &msg, 0u, &action),
                  ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_LOCKED);

    message_init(&msg, ESCUPDATE_KIND_ENTER);
    for (index = 0u; index < 7u; index++) {
        msg.uid[index] = local_uid[index];
    }
    msg.nonce = SESSION_NONCE;
    CHECK_SESSION(escupdate_session_accept(session, &msg, SESSION_TOKEN,
                                           &action),
                  ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_ENTERED);
    CHECK_STATE(session, ESCUPDATE_STATE_ACTIVE);
}

static void session_request_erase(escupdate_session_t *session,
                                  uint16_t image_length,
                                  uint32_t image_crc32,
                                  escupdate_action_t *action)
{
    escupdate_message_t msg;

    message_init(&msg, ESCUPDATE_KIND_ERASE_APP);
    msg.token = SESSION_TOKEN;
    msg.length = image_length;
    msg.offset = image_crc32;
    msg.target_origin = ESCUPDATE_APP_ORIGIN;
    msg.image_abi = ESCUPDATE_IMAGE_ABI;
    CHECK_SESSION(escupdate_session_accept(session, &msg, 0u, action),
                  ESCUPDATE_OK);
    CHECK_ACTION(*action, ESCUPDATE_ACTION_ERASE_APP);
    CHECK_STATE(session, ESCUPDATE_STATE_ERASING);
}

/*
 * Drive the live session through erase, every DATA chunk and VERIFY, using
 * the model as the IAP implementation.  Leaves the session in VERIFIED.
 */
static void session_prepare_verified(escupdate_session_t *session,
                                     const uint8_t *image,
                                     uint16_t image_length,
                                     escupdate_manifest_t *pending)
{
    escupdate_message_t msg;
    escupdate_action_t action;
    iap_result_t iap_result;
    uint32_t actual_crc32;
    uint16_t chunk;
    uint16_t offset;

    iap_model_init(&model);
    session_start_active(session);
    manifest_for(pending, image_length,
                 escupdate_crc32(image, image_length), 7u);

    session_request_erase(session, image_length, pending->crc32, &action);
    CHECK_RESULT(iap_manifest_invalidate(&model, pending), IAP_OK);
    CHECK_RESULT(iap_erase_app(&model), IAP_OK);
    CHECK_SESSION(escupdate_session_mark_erased(session), ESCUPDATE_OK);

    offset = 0u;
    while (offset < image_length) {
        chunk = (uint16_t)(image_length - offset);
        if (chunk > (uint16_t)ESCUPDATE_MAX_CHUNK_BYTES) {
            chunk = (uint16_t)ESCUPDATE_MAX_CHUNK_BYTES;
        }
        message_init(&msg, ESCUPDATE_KIND_DATA);
        msg.token = SESSION_TOKEN;
        msg.sequence = session->next_sequence;
        msg.offset = ESCUPDATE_APP_ORIGIN + (uint32_t)offset;
        msg.length = chunk;
        CHECK_SESSION(escupdate_session_accept(session, &msg, 0u, &action),
                      ESCUPDATE_OK);
        CHECK_ACTION(action, ESCUPDATE_ACTION_WRITE_CHUNK);
        iap_result = iap_write_chunk(&model, msg.offset, &image[offset],
                                     chunk);
        CHECK_RESULT(iap_result, IAP_OK);
        if (iap_result == IAP_OK) {
            CHECK_SESSION(escupdate_session_mark_written(session),
                          ESCUPDATE_OK);
        }
        offset = (uint16_t)(offset + chunk);
    }
    CHECK_U16(session->received, image_length);

    message_init(&msg, ESCUPDATE_KIND_VERIFY);
    msg.token = SESSION_TOKEN;
    CHECK_SESSION(escupdate_session_accept(session, &msg, 0u, &action),
                  ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_VERIFY);
    CHECK_RESULT(iap_read_crc(&model, ESCUPDATE_APP_ORIGIN, image_length,
                              &actual_crc32),
                 IAP_OK);
    CHECK_SESSION(escupdate_session_mark_verified(session, actual_crc32),
                  ESCUPDATE_OK);
    CHECK_STATE(session, ESCUPDATE_STATE_VERIFIED);
}

static void test_erase_page_alignment(void)
{
    uint32_t erased_before;

    iap_model_init(&model);
    seed_flash(ESCUPDATE_APP_ORIGIN - 512ul, 0x00u, 512ul);
    seed_flash(ESCUPDATE_APP_ORIGIN, 0x00u, 512ul);
    seed_flash(ESCUPDATE_APP_LIMIT - 512ul, 0x00u, 512ul);
    arm_app_updates();
    erased_before = model.erase_pages_ok;

    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN + 1ul),
                 IAP_ERR_ALIGN);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN - 512ul),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN - 1ul),
                 IAP_ERR_ALIGN);
    CHECK_RESULT(iap_erase_page(&model, IAP_MODEL_MANIFEST_ADDRESS),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_erase_page(&model, IAP_MODEL_PROTECTED_ADDRESS),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_erase_page(&model, IAP_MODEL_FLASH_END),
                 IAP_ERR_RANGE);
    CHECK_RESULT(iap_erase_page(&model, IAP_MODEL_FLASH_BASE - 1ul),
                 IAP_ERR_RANGE);
    CHECK(model.flash[(ESCUPDATE_APP_ORIGIN - IAP_MODEL_FLASH_BASE) - 1ul]
          == 0x00u);

    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN), IAP_OK);
    CHECK_ERASED(ESCUPDATE_APP_ORIGIN, 512ul);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_LIMIT - 512ul), IAP_OK);
    CHECK_ERASED(ESCUPDATE_APP_LIMIT - 512ul, 512ul);
    CHECK_U32(model.erase_pages_ok, erased_before + 2ul);
}

static void test_erase_app_full(void)
{
    uint32_t erased_before;
    uint32_t page_count;

    CHECK(((ESCUPDATE_APP_LIMIT - ESCUPDATE_APP_ORIGIN)
           % IAP_MODEL_PAGE_BYTES) == 0ul);
    page_count = (ESCUPDATE_APP_LIMIT - ESCUPDATE_APP_ORIGIN)
                 / IAP_MODEL_PAGE_BYTES;
    CHECK_U32(page_count, 115ul);

    iap_model_init(&model);
    seed_flash(ESCUPDATE_APP_ORIGIN, 0x00u,
               (uint32_t)ESCUPDATE_MAX_IMAGE_BYTES);
    seed_flash(IAP_MODEL_MANIFEST_ADDRESS, 0x00u, 512ul);
    seed_guards();
    arm_app_updates();
    erased_before = model.erase_pages_ok;
    snapshot_flash();

    CHECK_RESULT(iap_erase_app(&model), IAP_OK);
    CHECK_ERASED(ESCUPDATE_APP_ORIGIN,
                 (uint32_t)ESCUPDATE_MAX_IMAGE_BYTES);
    CHECK_U32(model.erase_pages_ok, erased_before + page_count);
    CHECK_UNCHANGED(IAP_MODEL_FLASH_BASE,
                    ESCUPDATE_APP_ORIGIN - IAP_MODEL_FLASH_BASE);
    CHECK_UNCHANGED(IAP_MODEL_MANIFEST_ADDRESS, 512ul);
    CHECK_UNCHANGED(IAP_MODEL_PROTECTED_ADDRESS,
                    IAP_MODEL_FLASH_END - IAP_MODEL_PROTECTED_ADDRESS);
}

static void test_app_bounds_and_protected_regions(void)
{
    const uint8_t data[4] = { 0x01u, 0x02u, 0x03u, 0x04u };
    const uint8_t overlap[2] = { 0x77u, 0x78u };
    uint32_t crc32;
    uint32_t programmed_before;

    iap_model_init(&model);
    seed_guards();
    arm_app_updates();
    programmed_before = model.programmed_bytes;
    snapshot_flash();

    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN - 1ul,
                                 data, 1u),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_write_chunk(&model, IAP_MODEL_FLASH_BASE, data, 1u),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 0u),
                 IAP_ERR_RANGE);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_LIMIT, data, 1u),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_LIMIT - 1ul, data,
                                 2u),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_write_chunk(&model, IAP_MODEL_MANIFEST_ADDRESS, data,
                                 1u),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_write_chunk(&model, IAP_MODEL_PROTECTED_ADDRESS, data,
                                 1u),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_write_chunk(&model, IAP_MODEL_FLASH_END - 1ul, data,
                                 1u),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_write_chunk(&model, IAP_MODEL_FLASH_END, data, 1u),
                 IAP_ERR_RANGE);
    CHECK_RESULT(iap_write_chunk(&model, IAP_MODEL_FLASH_END - 1ul, data,
                                 2u),
                 IAP_ERR_RANGE);
    CHECK_RESULT(iap_write_chunk(&model, 0xFFFFFFF0ul, data, 0x20u),
                 IAP_ERR_RANGE);

    CHECK_UNCHANGED(IAP_MODEL_FLASH_BASE,
                    ESCUPDATE_APP_ORIGIN - IAP_MODEL_FLASH_BASE);
    CHECK_UNCHANGED(IAP_MODEL_MANIFEST_ADDRESS, 512ul);
    CHECK_UNCHANGED(IAP_MODEL_PROTECTED_ADDRESS,
                    IAP_MODEL_FLASH_END - IAP_MODEL_PROTECTED_ADDRESS);
    CHECK_U32(model.programmed_bytes, programmed_before);

    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_LIMIT - 1ul, data,
                                 1u),
                 IAP_OK);
    CHECK(model.flash[ESCUPDATE_APP_LIMIT - IAP_MODEL_FLASH_BASE - 1ul]
          == data[0]);
    CHECK_U32(model.programmed_bytes, programmed_before + 1ul);

    /* Re-programming a non-erased byte is refused with no side effect. */
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_LIMIT - 1ul, data,
                                 1u),
                 IAP_ERR_PROGRAM);
    CHECK(model.flash[ESCUPDATE_APP_LIMIT - IAP_MODEL_FLASH_BASE - 1ul]
          == data[0]);
    CHECK_U32(model.programmed_bytes, programmed_before + 1ul);

    /* One non-erased byte rejects the whole chunk before the first write. */
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_LIMIT - 2ul, overlap,
                                 2u),
                 IAP_ERR_PROGRAM);
    CHECK(model.flash[ESCUPDATE_APP_LIMIT - IAP_MODEL_FLASH_BASE - 2ul]
          == 0xFFu);
    CHECK(model.flash[ESCUPDATE_APP_LIMIT - IAP_MODEL_FLASH_BASE - 1ul]
          == data[0]);
    CHECK_U32(model.programmed_bytes, programmed_before + 1ul);

    CHECK_RESULT(iap_read_crc(&model, ESCUPDATE_APP_ORIGIN, 0u, &crc32),
                 IAP_ERR_RANGE);
    CHECK_RESULT(iap_read_crc(&model, IAP_MODEL_FLASH_END, 1u, &crc32),
                 IAP_ERR_RANGE);
    CHECK_RESULT(iap_read_crc(&model, IAP_MODEL_FLASH_END - 1ul, 2u,
                              &crc32),
                 IAP_ERR_RANGE);
    CHECK_RESULT(iap_read_crc(&model, IAP_MODEL_FLASH_BASE - 1ul, 1u,
                              &crc32),
                 IAP_ERR_RANGE);
}

static void test_app_ops_require_confirmed_invalidation(void)
{
    const uint8_t data[4] = { 0x11u, 0x22u, 0x33u, 0x44u };
    escupdate_manifest_t pending;

    /* Fresh blank RAM was never invalidated through a successful readback. */
    iap_model_init(&model);
    seed_guards();
    snapshot_flash();
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN),
                 IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 4u),
                 IAP_ERR_NOT_ARMED);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, 4u);
    CHECK_UNCHANGED(IAP_MODEL_PROTECTED_ADDRESS,
                    IAP_MODEL_FLASH_END - IAP_MODEL_PROTECTED_ADDRESS);

    /*
     * Invalidation erase/program succeeded but its readback failed.  There is
     * no committed record, yet no successful confirmation exists either.
     */
    manifest_for(&pending, TEST_IMAGE_LEN, 0ul, 0x2001u);
    iap_model_fail_reads_after(&model, 0ul);
    CHECK_RESULT(iap_manifest_invalidate(&model, &pending), IAP_ERR_READ);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN),
                 IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 4u),
                 IAP_ERR_NOT_ARMED);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, 4u);

    /* Clearing fault injection must not turn the failed readback into success. */
    iap_model_faults_clear(&model);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN),
                 IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 4u),
                 IAP_ERR_NOT_ARMED);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, 4u);
    CHECK(iap_boot_decision(&model, &pending) == IAP_BOOT_STAY_LOADER);

    /* Only a new clean invalidation and exact readback arms app operations. */
    CHECK_RESULT(iap_manifest_invalidate(&model, &pending), IAP_OK);
    CHECK_RESULT(iap_erase_app(&model), IAP_OK);
    CHECK_ERASED(ESCUPDATE_APP_ORIGIN, 4u);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 4u),
                 IAP_OK);
    CHECK(model.flash[ESCUPDATE_APP_ORIGIN - IAP_MODEL_FLASH_BASE]
          == data[0]);

    /* Torn pending write leaves no confirmation and no bootable record. */
    iap_model_init(&model);
    manifest_for(&pending, TEST_IMAGE_LEN, 0ul, 0x2002u);
    iap_model_cut_writes_after(&model, 5ul);
    CHECK_RESULT(iap_manifest_invalidate(&model, &pending), IAP_ERR_FAULT);
    iap_model_faults_clear(&model);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN),
                 IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 4u),
                 IAP_ERR_NOT_ARMED);
    CHECK(iap_boot_decision(&model, &pending) == IAP_BOOT_STAY_LOADER);

    /* A bad pending record revokes permission at the invalidation boundary. */
    iap_model_init(&model);
    arm_app_updates();
    manifest_for(&pending, 0u, 0ul, 0x2003u);
    CHECK_RESULT(iap_manifest_invalidate(&model, &pending),
                 IAP_ERR_MANIFEST);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 4u),
                 IAP_ERR_NOT_ARMED);

    /* Invalidation interrupted before the manifest page erase is unarmed too. */
    iap_model_init(&model);
    manifest_for(&pending, TEST_IMAGE_LEN, 0ul, 0x2004u);
    iap_model_cut_erases_after(&model, 0ul);
    CHECK_RESULT(iap_manifest_invalidate(&model, &pending), IAP_ERR_FAULT);
    iap_model_faults_clear(&model);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 4u),
                 IAP_ERR_NOT_ARMED);
}

static void test_unarmed_error_precedence(void)
{
    const uint8_t data[4] = { 0x51u, 0x52u, 0x53u, 0x54u };

    iap_model_init(&model);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN + 1ul),
                 IAP_ERR_ALIGN);
    CHECK_RESULT(iap_erase_page(&model, IAP_MODEL_MANIFEST_ADDRESS),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_erase_page(&model, IAP_MODEL_FLASH_END),
                 IAP_ERR_RANGE);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN - 1ul, data,
                                 1u),
                 IAP_ERR_PROTECTED);
    CHECK_RESULT(iap_write_chunk(&model, IAP_MODEL_FLASH_END - 1ul, data,
                                 2u),
                 IAP_ERR_RANGE);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 4u),
                 IAP_ERR_NOT_ARMED);
}

static void test_raw_committed_record_blocks_app_ops(void)
{
    const uint8_t data[4] = { 0x61u, 0x62u, 0x63u, 0x64u };
    uint8_t committed[ESCUPDATE_MANIFEST_LEN];
    escupdate_manifest_t manifest;

    iap_model_init(&model);
    manifest_for(&manifest, TEST_IMAGE_LEN, 0x12345678ul, 0x3001u);
    CHECK(escupdate_manifest_encode_committed(&manifest, committed,
                                              ESCUPDATE_MANIFEST_LEN)
          == ESCUPDATE_OK);
    seed_flash_bytes(IAP_MODEL_MANIFEST_ADDRESS, committed,
                     ESCUPDATE_MANIFEST_LEN);
    snapshot_flash();

    /* Defensive committed-record check does not depend on the latch. */
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN),
                 IAP_ERR_MANIFEST);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, data, 4u),
                 IAP_ERR_MANIFEST);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, 4u);
    CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == 0x5Au && manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == 0xA5u);
}

static void test_committed_manifest_blocks_generic_ops(void)
{
    uint8_t image[TEST_IMAGE_LEN];
    escupdate_manifest_t manifest;
    uint32_t erased_before;

    fill_pattern(image, TEST_IMAGE_LEN, 0x21u);
    prepare_committed(image, TEST_IMAGE_LEN, 1u, &manifest);
    seed_guards();
    snapshot_flash();
    erased_before = model.erase_pages_ok;

    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, image, 1u),
                 IAP_ERR_MANIFEST);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN + 100ul,
                                 image, 22u),
                 IAP_ERR_MANIFEST);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN),
                 IAP_ERR_MANIFEST);
    CHECK_U32(model.erase_pages_ok, erased_before);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN);
    CHECK_UNCHANGED(IAP_MODEL_FLASH_BASE,
                    ESCUPDATE_APP_ORIGIN - IAP_MODEL_FLASH_BASE);
    CHECK_UNCHANGED(IAP_MODEL_PROTECTED_ADDRESS,
                    IAP_MODEL_FLASH_END - IAP_MODEL_PROTECTED_ADDRESS);

    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_RUN_APP);
}

static void test_invalidation_before_erase_and_old_app(void)
{
    uint8_t old_image[TEST_IMAGE_LEN];
    uint8_t new_image[TEST_IMAGE_LEN];
    escupdate_manifest_t old_manifest;
    escupdate_manifest_t new_manifest;
    uint32_t erased_before;

    fill_pattern(old_image, TEST_IMAGE_LEN, 0x31u);
    fill_pattern(new_image, TEST_IMAGE_LEN, 0x71u);
    prepare_committed(old_image, TEST_IMAGE_LEN, 2u, &old_manifest);
    seed_guards();
    snapshot_flash();

    CHECK(iap_boot_decision(&model, &old_manifest) == IAP_BOOT_RUN_APP);
    erased_before = model.erase_pages_ok;
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);
    CHECK_U32(model.erase_pages_ok, erased_before);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN);
    CHECK_UNCHANGED(IAP_MODEL_PROTECTED_ADDRESS,
                    IAP_MODEL_FLASH_END - IAP_MODEL_PROTECTED_ADDRESS);

    /* Interrupted invalidation before the manifest page erase: old boot OK. */
    manifest_for(&new_manifest, TEST_IMAGE_LEN,
                 escupdate_crc32(new_image, TEST_IMAGE_LEN), 3u);
    iap_model_cut_erases_after(&model, 0ul);
    CHECK_RESULT(iap_manifest_invalidate(&model, &new_manifest),
                 IAP_ERR_FAULT);
    CHECK(iap_boot_decision(&model, &old_manifest) == IAP_BOOT_RUN_APP);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN);
    /* Even a caller that ignored the failure cannot erase the old app. */
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);

    /* Confirmed invalidation: old bytes remain, but must no longer boot. */
    iap_model_faults_clear(&model);
    CHECK_RESULT(iap_manifest_invalidate(&model, &new_manifest), IAP_OK);
    CHECK_RESULT(iap_manifest_valid(&model, &new_manifest),
                 IAP_ERR_MANIFEST);
    CHECK(iap_boot_decision(&model, &new_manifest) == IAP_BOOT_STAY_LOADER);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN);
    CHECK_RESULT(iap_erase_app(&model), IAP_OK);
}

static void test_invalidation_torn_pending_bytes(void)
{
    uint8_t old_image[TEST_IMAGE_LEN];
    escupdate_manifest_t old_manifest;
    escupdate_manifest_t new_manifest;
    uint16_t cut;

    fill_pattern(old_image, TEST_IMAGE_LEN, 0x41u);
    for (cut = 0u; cut < (uint16_t)ESCUPDATE_MANIFEST_LEN; cut++) {
        prepare_committed(old_image, TEST_IMAGE_LEN, 4u, &old_manifest);
        snapshot_flash();
        manifest_for(&new_manifest, TEST_IMAGE_LEN,
                     escupdate_crc32(old_image, TEST_IMAGE_LEN), 5u);
        iap_model_cut_writes_after(&model, (uint32_t)cut);
        CHECK_RESULT(iap_manifest_invalidate(&model, &new_manifest),
                     IAP_ERR_FAULT);
        CHECK_RESULT(iap_manifest_valid(&model, &new_manifest),
                     IAP_ERR_MANIFEST);
        CHECK(iap_boot_decision(&model, &new_manifest)
              == IAP_BOOT_STAY_LOADER);
        CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN);
        iap_model_faults_clear(&model);
        CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
        CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN,
                                     old_image, 1u),
                     IAP_ERR_NOT_ARMED);
        CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN);
    }

    /* A full 16-byte pending write is a confirmed invalidation. */
    prepare_committed(old_image, TEST_IMAGE_LEN, 6u, &old_manifest);
    manifest_for(&new_manifest, TEST_IMAGE_LEN,
                 escupdate_crc32(old_image, TEST_IMAGE_LEN), 7u);
    iap_model_cut_writes_after(&model, (uint32_t)ESCUPDATE_MANIFEST_LEN);
    CHECK_RESULT(iap_manifest_invalidate(&model, &new_manifest), IAP_OK);
}

static void test_invalidation_readback_failure(void)
{
    uint8_t old_image[TEST_IMAGE_LEN];
    escupdate_manifest_t old_manifest;
    escupdate_manifest_t new_manifest;

    fill_pattern(old_image, TEST_IMAGE_LEN, 0x51u);
    prepare_committed(old_image, TEST_IMAGE_LEN, 8u, &old_manifest);
    manifest_for(&new_manifest, TEST_IMAGE_LEN,
                 escupdate_crc32(old_image, TEST_IMAGE_LEN), 9u);

    iap_model_fail_reads_after(&model, 0ul);
    CHECK_RESULT(iap_manifest_invalidate(&model, &new_manifest),
                 IAP_ERR_READ);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, old_image,
                                 1u),
                 IAP_ERR_NOT_ARMED);
    iap_model_faults_clear(&model);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, old_image,
                                 1u),
                 IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_manifest_valid(&model, &new_manifest),
                 IAP_ERR_MANIFEST);
    CHECK(iap_boot_decision(&model, &new_manifest) == IAP_BOOT_STAY_LOADER);
}

static void test_cut_during_erase_and_partial_update(void)
{
    uint8_t old_image[TEST_IMAGE_LEN];
    uint8_t new_image[TEST_IMAGE_LEN];
    escupdate_manifest_t old_manifest;
    escupdate_manifest_t new_manifest;
    uint32_t erased_before;
    uint32_t programmed_before;

    fill_pattern(old_image, TEST_IMAGE_LEN, 0x61u);
    fill_pattern(new_image, TEST_IMAGE_LEN, 0x81u);
    prepare_committed(old_image, TEST_IMAGE_LEN, 10u, &old_manifest);
    manifest_for(&new_manifest, TEST_IMAGE_LEN,
                 escupdate_crc32(new_image, TEST_IMAGE_LEN), 11u);
    CHECK_RESULT(iap_manifest_invalidate(&model, &new_manifest), IAP_OK);

    snapshot_flash();
    erased_before = model.erase_pages_ok;
    iap_model_cut_erases_after(&model, 10ul);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_FAULT);
    CHECK_U32(model.erase_pages_ok, erased_before + 10ul);
    CHECK_ERASED(ESCUPDATE_APP_ORIGIN, 10ul * IAP_MODEL_PAGE_BYTES);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN + 10ul * IAP_MODEL_PAGE_BYTES,
                    (uint32_t)ESCUPDATE_MAX_IMAGE_BYTES
                        - 10ul * IAP_MODEL_PAGE_BYTES);
    CHECK(iap_boot_decision(&model, &new_manifest) == IAP_BOOT_STAY_LOADER);

    iap_model_faults_clear(&model);
    CHECK_RESULT(iap_erase_app(&model), IAP_OK);
    programmed_before = model.programmed_bytes;
    iap_model_cut_writes_after(&model, 50ul);
    CHECK_RESULT(program_image(new_image, TEST_IMAGE_LEN), IAP_ERR_FAULT);
    /* The cut stops at a byte boundary: exactly 50 bytes are durable. */
    CHECK_U32(model.programmed_bytes, programmed_before + 50ul);
    CHECK_BYTES(ESCUPDATE_APP_ORIGIN, new_image, 50ul);
    CHECK_ERASED(ESCUPDATE_APP_ORIGIN + 50ul, TEST_IMAGE_LEN - 50ul);
    iap_model_faults_clear(&model);
    snapshot_flash();
    CHECK_RESULT(iap_manifest_commit(&model, &new_manifest), IAP_ERR_CRC);
    CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == 0xFFu && manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == 0xFFu);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, new_image,
                                 22u),
                 IAP_ERR_NOT_ARMED);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN,
                    (uint32_t)ESCUPDATE_MAX_IMAGE_BYTES);
    CHECK(iap_boot_decision(&model, &new_manifest) == IAP_BOOT_STAY_LOADER);
}

static void test_reboot_drops_permission_and_preserves_flash(void)
{
    uint8_t new_image[TEST_IMAGE_LEN];
    uint8_t pending_raw[ESCUPDATE_MANIFEST_LEN];
    escupdate_manifest_t manifest;
    escupdate_manifest_t decoded;

    fill_pattern(new_image, TEST_IMAGE_LEN, 0xA7u);
    iap_model_init(&model);
    manifest_for(&manifest, TEST_IMAGE_LEN,
                 escupdate_crc32(new_image, TEST_IMAGE_LEN), 21u);
    CHECK_RESULT(iap_manifest_invalidate(&model, &manifest), IAP_OK);

    /* Brown-out in the middle of the app erase, then of the image write. */
    iap_model_cut_erases_after(&model, 10ul);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_FAULT);
    iap_model_faults_clear(&model);
    iap_model_cut_writes_after(&model, 50ul);
    CHECK_RESULT(program_image(new_image, TEST_IMAGE_LEN), IAP_ERR_FAULT);

    /* Durability before the reset: pending record, 50-byte prefix, blanks. */
    CHECK(escupdate_manifest_encode_pending(&manifest, pending_raw,
                                            ESCUPDATE_MANIFEST_LEN)
          == ESCUPDATE_OK);
    CHECK_BYTES(IAP_MODEL_MANIFEST_ADDRESS, pending_raw,
                ESCUPDATE_MANIFEST_LEN);
    CHECK_BYTES(ESCUPDATE_APP_ORIGIN, new_image, 50ul);
    CHECK_ERASED(ESCUPDATE_APP_ORIGIN + 50ul,
                 10ul * IAP_MODEL_PAGE_BYTES - 50ul);
    CHECK(model.invalidation_confirmed == 1u);
    snapshot_flash();

    iap_model_reset_ram(&model);
    CHECK_U32(model.erase_pages_ok, 0ul);
    CHECK_U32(model.programmed_bytes, 0ul);
    CHECK_U32(model.read_calls_ok, 0ul);
    CHECK(model.invalidation_confirmed == 0u);
    CHECK_U32(model.erase_pages_before_failure, IAP_MODEL_NO_LIMIT);
    CHECK_U32(model.write_bytes_before_failure, IAP_MODEL_NO_LIMIT);
    CHECK_U32(model.read_calls_before_failure, IAP_MODEL_NO_LIMIT);
    /* A reset is not an erase: every durable byte survives it. */
    CHECK_UNCHANGED(IAP_MODEL_FLASH_BASE, IAP_MODEL_FLASH_BYTES);

    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_erase_page(&model, ESCUPDATE_APP_ORIGIN),
                 IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, new_image,
                                 4u),
                 IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_manifest_valid(&model, &decoded), IAP_ERR_MANIFEST);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_STAY_LOADER);
}

static void test_read_errors_and_crc_mismatch(void)
{
    uint8_t image[TEST_IMAGE_LEN];
    escupdate_manifest_t manifest;
    uint32_t crc32;

    fill_pattern(image, TEST_IMAGE_LEN, 0x91u);
    prepare_committed(image, TEST_IMAGE_LEN, 12u, &manifest);

    crc32 = 0xDEADBEEFul;
    iap_model_fail_reads_after(&model, 0ul);
    CHECK_RESULT(iap_read_crc(&model, ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN,
                              &crc32),
                 IAP_ERR_READ);
    CHECK_U32(crc32, 0xDEADBEEFul);
    CHECK_RESULT(iap_manifest_valid(&model, &manifest), IAP_ERR_READ);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_STAY_LOADER);

    iap_model_fail_reads_after(&model, 1ul);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_STAY_LOADER);
    iap_model_faults_clear(&model);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_RUN_APP);

    /* Wrong declared CRC: no marker is written. */
    iap_model_init(&model);
    manifest_for(&manifest, TEST_IMAGE_LEN,
                 escupdate_crc32(image, TEST_IMAGE_LEN) ^ 1ul, 13u);
    CHECK_RESULT(iap_manifest_invalidate(&model, &manifest), IAP_OK);
    CHECK_RESULT(program_image(image, TEST_IMAGE_LEN), IAP_OK);
    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_ERR_CRC);
    CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == 0xFFu && manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == 0xFFu);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, image, 1u),
                 IAP_ERR_NOT_ARMED);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_STAY_LOADER);

    /* Commit read failures before the marker leave the record pending. */
    iap_model_init(&model);
    manifest_for(&manifest, TEST_IMAGE_LEN,
                 escupdate_crc32(image, TEST_IMAGE_LEN), 20u);
    CHECK_RESULT(iap_manifest_invalidate(&model, &manifest), IAP_OK);
    CHECK_RESULT(program_image(image, TEST_IMAGE_LEN), IAP_OK);

    iap_model_fail_reads_after(&model, 0ul);
    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_ERR_READ);
    CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == 0xFFu && manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == 0xFFu);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);

    iap_model_fail_reads_after(&model, 1ul);
    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_ERR_READ);
    CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == 0xFFu && manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == 0xFFu);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, image, 1u),
                 IAP_ERR_NOT_ARMED);

    iap_model_faults_clear(&model);
    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_OK);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_RUN_APP);
}

static void test_zero_crc_is_valid(void)
{
    /* The 528-byte image is chosen so CRC32/ISO-HDLC is exactly zero; zero is
     * a valid value and must not be used as a failure sentinel. */
    static const uint8_t tail[4] = { 0x7Eu, 0x6Au, 0x2Fu, 0xA4u };
    uint8_t image[TEST_IMAGE_LEN];
    escupdate_manifest_t manifest;
    uint32_t actual_crc32;
    uint16_t index;

    for (index = 0u; index < (uint16_t)(TEST_IMAGE_LEN - 4u); index++) {
        image[index] = (uint8_t)(((uint16_t)index * 7u + 3u) & 0xFFu);
    }
    for (index = 0u; index < 4u; index++) {
        image[TEST_IMAGE_LEN - 4u + index] = tail[index];
    }
    CHECK_U32(escupdate_crc32(image, TEST_IMAGE_LEN), 0ul);
    prepare_pending(image, TEST_IMAGE_LEN, 14u, &manifest);
    CHECK_U32(manifest.crc32, 0ul);
    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_OK);

    actual_crc32 = 0xFFFFFFFFul;
    CHECK_RESULT(iap_read_crc(&model, ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN,
                              &actual_crc32),
                 IAP_OK);
    CHECK_U32(actual_crc32, 0ul);
    CHECK_RESULT(iap_manifest_valid(&model, &manifest), IAP_OK);
    CHECK_U32(manifest.crc32, 0ul);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_RUN_APP);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);

    iap_model_fail_reads_after(&model, 0ul);
    actual_crc32 = 0xDEADBEEFul;
    CHECK_RESULT(iap_read_crc(&model, ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN,
                              &actual_crc32),
                 IAP_ERR_READ);
    CHECK_U32(actual_crc32, 0xDEADBEEFul);
    iap_model_faults_clear(&model);
}

static void test_declared_length_crc(void)
{
    uint8_t image[TEST_IMAGE_LEN + 10u];
    escupdate_manifest_t manifest;
    uint32_t actual_crc32;

    fill_pattern(image, TEST_IMAGE_LEN, 0xA1u);
    fill_pattern(&image[TEST_IMAGE_LEN], 10u, 0xE1u);
    prepare_pending(image, TEST_IMAGE_LEN, 15u, &manifest);
    CHECK_RESULT(iap_write_chunk(&model,
                                 ESCUPDATE_APP_ORIGIN + TEST_IMAGE_LEN,
                                 &image[TEST_IMAGE_LEN], 10u),
                 IAP_OK);
    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_OK);
    CHECK_RESULT(iap_read_crc(&model, ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN,
                              &actual_crc32),
                 IAP_OK);
    CHECK_U32(actual_crc32, manifest.crc32);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_RUN_APP);
}

static void test_commit_marker_last(void)
{
    uint8_t image[TEST_IMAGE_LEN];
    escupdate_manifest_t manifest;
    escupdate_manifest_t decoded;
    escupdate_manifest_t other;

    fill_pattern(image, TEST_IMAGE_LEN, 0xB1u);
    prepare_pending(image, TEST_IMAGE_LEN, 16u, &manifest);
    CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == 0xFFu && manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == 0xFFu);

    other = manifest;
    other.generation = (uint16_t)(manifest.generation + 1u);
    CHECK_RESULT(iap_manifest_commit(&model, &other), IAP_ERR_MANIFEST);
    CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == 0xFFu && manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == 0xFFu);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, image, 1u),
                 IAP_ERR_NOT_ARMED);

    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_OK);
    CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == 0x5Au && manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == 0xA5u);
    CHECK_RESULT(iap_manifest_valid(&model, &decoded), IAP_OK);
    CHECK_MANIFEST(&decoded, &manifest);
    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_ERR_MANIFEST);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_RUN_APP);
}

static void test_commit_torn_marker_bytes(void)
{
    uint8_t image[TEST_IMAGE_LEN];
    escupdate_manifest_t manifest;
    uint16_t cut;

    fill_pattern(image, TEST_IMAGE_LEN, 0xC1u);
    for (cut = 0u; cut <= 2u; cut++) {
        prepare_pending(image, TEST_IMAGE_LEN, 17u, &manifest);
        iap_model_cut_writes_after(&model, (uint32_t)cut);
        if (cut < 2u) {
            CHECK_RESULT(iap_manifest_commit(&model, &manifest),
                         IAP_ERR_FAULT);
            CHECK_RESULT(iap_manifest_valid(&model, &manifest),
                         IAP_ERR_MANIFEST);
            CHECK(iap_boot_decision(&model, &manifest)
                  == IAP_BOOT_STAY_LOADER);
            CHECK_RESULT(iap_erase_app(&model), IAP_ERR_NOT_ARMED);
            CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN,
                                         image, 1u),
                         IAP_ERR_NOT_ARMED);
        } else {
            CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_OK);
            CHECK(iap_boot_decision(&model, &manifest)
                  == IAP_BOOT_RUN_APP);
            CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);
            CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN,
                                         image, 1u),
                         IAP_ERR_MANIFEST);
        }
        CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == (cut >= 1u ? 0x5Au : 0xFFu));
        CHECK(manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == (cut >= 2u ? 0xA5u : 0xFFu));
        iap_model_faults_clear(&model);
    }
}

static void test_max_image(void)
{
    static uint8_t image[ESCUPDATE_MAX_IMAGE_BYTES];
    escupdate_manifest_t manifest;

    fill_pattern(image, (uint16_t)ESCUPDATE_MAX_IMAGE_BYTES, 0xD1u);
    prepare_committed(image, (uint16_t)ESCUPDATE_MAX_IMAGE_BYTES, 18u,
                      &manifest);
    CHECK_U16(manifest.image_length,
              (uint16_t)ESCUPDATE_MAX_IMAGE_BYTES);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_RUN_APP);
}

static void test_live_session_success(void)
{
    uint8_t image[TEST_IMAGE_LEN];
    escupdate_session_t session;
    escupdate_manifest_t manifest;
    escupdate_message_t msg;
    escupdate_action_t action;

    fill_pattern(image, TEST_IMAGE_LEN, 0xE1u);
    session_prepare_verified(&session, image, TEST_IMAGE_LEN, &manifest);

    message_init(&msg, ESCUPDATE_KIND_RUN);
    msg.token = SESSION_TOKEN;
    CHECK_SESSION(escupdate_session_accept(&session, &msg, 0u, &action),
                  ESCUPDATE_ERR_STATE);

    snapshot_flash();
    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_OK);
    CHECK_SESSION(escupdate_session_mark_committed(&session), ESCUPDATE_OK);
    CHECK_STATE(&session, ESCUPDATE_STATE_COMMITTED);
    CHECK_SESSION(escupdate_session_accept(&session, &msg, 0u, &action),
                  ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_RUN);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, image, 1u),
                 IAP_ERR_MANIFEST);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_RUN_APP);
}

static void test_live_session_write_failure_not_counted(void)
{
    escupdate_session_t session;
    escupdate_manifest_t manifest;
    escupdate_message_t msg;
    escupdate_action_t action;
    uint8_t image[TEST_IMAGE_LEN];

    fill_pattern(image, TEST_IMAGE_LEN, 0xF1u);
    iap_model_init(&model);
    session_start_active(&session);
    manifest_for(&manifest, TEST_IMAGE_LEN,
                 escupdate_crc32(image, TEST_IMAGE_LEN), 19u);
    session_request_erase(&session, TEST_IMAGE_LEN, manifest.crc32, &action);
    CHECK_RESULT(iap_manifest_invalidate(&model, &manifest), IAP_OK);
    CHECK_RESULT(iap_erase_app(&model), IAP_OK);
    CHECK_SESSION(escupdate_session_mark_erased(&session), ESCUPDATE_OK);

    message_init(&msg, ESCUPDATE_KIND_DATA);
    msg.token = SESSION_TOKEN;
    msg.sequence = session.next_sequence;
    msg.offset = ESCUPDATE_APP_ORIGIN;
    msg.length = 22u;
    CHECK_SESSION(escupdate_session_accept(&session, &msg, 0u, &action),
                  ESCUPDATE_OK);
    CHECK_ACTION(action, ESCUPDATE_ACTION_WRITE_CHUNK);

    iap_model_cut_writes_after(&model, 0ul);
    CHECK_RESULT(iap_write_chunk(&model, msg.offset, image, 22u),
                 IAP_ERR_FAULT);
    CHECK_U16(session.received, 0u);
    CHECK_U16(session.next_sequence, 0u);
    CHECK_U32(session.next_offset, ESCUPDATE_APP_ORIGIN);
    CHECK(session.write_pending == 1u);
    /* The caller must not acknowledge a failed write; no count moved. */
    CHECK_SESSION(escupdate_session_accept(&session, &msg, 0u, &action),
                  ESCUPDATE_ERR_STATE);
    message_init(&msg, ESCUPDATE_KIND_ABORT);
    CHECK_SESSION(escupdate_session_accept(&session, &msg, 0u, &action),
                  ESCUPDATE_OK);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);
    iap_model_faults_clear(&model);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_STAY_LOADER);
}

static void test_live_session_vs_reboot_after_commit_readback_failure(void)
{
    uint8_t image[TEST_IMAGE_LEN];
    escupdate_session_t session;
    escupdate_manifest_t manifest;
    escupdate_manifest_t decoded;
    escupdate_message_t msg;
    escupdate_action_t action;

    fill_pattern(image, TEST_IMAGE_LEN, 0x11u);
    session_prepare_verified(&session, image, TEST_IMAGE_LEN, &manifest);

    message_init(&msg, ESCUPDATE_KIND_RUN);
    msg.token = SESSION_TOKEN;
    snapshot_flash();
    iap_model_fail_reads_after(&model, 2ul);
    CHECK_RESULT(iap_manifest_commit(&model, &manifest), IAP_ERR_READ);
    CHECK(manifest_raw(ESCUPDATE_MANIFEST_COMMIT_OFFSET) == 0x5Au && manifest_raw((uint16_t)(ESCUPDATE_MANIFEST_COMMIT_OFFSET + 1u)) == 0xA5u);
    iap_model_faults_clear(&model);
    CHECK_RESULT(iap_erase_app(&model), IAP_ERR_MANIFEST);
    CHECK_RESULT(iap_write_chunk(&model, ESCUPDATE_APP_ORIGIN, image, 1u),
                 IAP_ERR_MANIFEST);
    CHECK_UNCHANGED(ESCUPDATE_APP_ORIGIN, TEST_IMAGE_LEN);

    /* Live session: CRC state is VERIFIED, but without commit readback the
     * reply layer must not report VERIFY success and RUN stays refused. */
    CHECK_STATE(&session, ESCUPDATE_STATE_VERIFIED);
    CHECK_SESSION(escupdate_session_accept(&session, &msg, 0u, &action),
                  ESCUPDATE_ERR_STATE);

    /* Reboot policy: decode and independently verify the durable image. */
    CHECK_RESULT(iap_manifest_valid(&model, &decoded), IAP_OK);
    CHECK_MANIFEST(&decoded, &manifest);
    CHECK(iap_boot_decision(&model, &manifest) == IAP_BOOT_RUN_APP);

    escupdate_session_abort(&session);
    CHECK_STATE(&session, ESCUPDATE_STATE_LOCKED);
    CHECK_SESSION(escupdate_session_accept(&session, &msg, 0u, &action),
                  ESCUPDATE_ERR_STATE);
}

int main(void)
{
    test_erase_page_alignment();
    test_erase_app_full();
    test_app_bounds_and_protected_regions();
    test_app_ops_require_confirmed_invalidation();
    test_unarmed_error_precedence();
    test_raw_committed_record_blocks_app_ops();
    test_committed_manifest_blocks_generic_ops();
    test_invalidation_before_erase_and_old_app();
    test_invalidation_torn_pending_bytes();
    test_invalidation_readback_failure();
    test_cut_during_erase_and_partial_update();
    test_reboot_drops_permission_and_preserves_flash();
    test_read_errors_and_crc_mismatch();
    test_zero_crc_is_valid();
    test_declared_length_crc();
    test_commit_marker_last();
    test_commit_torn_marker_bytes();
    test_max_image();
    test_live_session_success();
    test_live_session_write_failure_not_counted();
    test_live_session_vs_reboot_after_commit_readback_failure();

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
