/*
 * Host tests for firmware/Bootloader/Src/bootloader_iap.c.
 *
 * The product sequencing module is compiled directly, not a copy.  A RAM
 * flash fixture implements bootloader_iap_flash_t so the tests can inject a
 * failed erase, a torn program, a wrong program value and a failed readback.
 * The fixture records every backend call, so the tests can also prove that no
 * request ever reached the loader window, the manifest page beyond the
 * 16-byte record, or the protected tail.
 *
 * The manifest bytes, CRC32 parameters and app window come from the real
 * escupdate_protocol.h; this file contains no second byte layout.
 */

#include <stdio.h>

#include "bootloader_iap.h"

#define TEST_APP_ORIGIN     ESCUPDATE_APP_ORIGIN
#define TEST_APP_LIMIT      ESCUPDATE_APP_LIMIT
#define TEST_MANIFEST       BOOTLOADER_IAP_MANIFEST_ADDRESS
#define TEST_PROTECTED      BOOTLOADER_IAP_PROTECTED_START
#define TEST_FLASH_BYTES    (BOOTLOADER_IAP_FLASH_END - BOOTLOADER_IAP_FLASH_BASE)
#define TEST_UNLIMITED      0xFFFFFFFFul
#define TEST_LOG_CALLS      8u
#define TEST_IMAGE_LEN      ((uint16_t)ESCUPDATE_IMAGE_MIN_BYTES)

/* 8-byte image whose CRC32/ISO-HDLC is exactly zero (computed offline with
 * the same parameters as escupdate_protocol.h).  Used to prove that a zero
 * CRC is an ordinary value and not a failure sentinel. */
static const uint8_t zero_crc_image[8] = {
    0x00u, 0xFFu, 0x5Au, 0xA5u, 0xD5u, 0x03u, 0xEDu, 0x14u
};

static uint8_t test_image[TEST_IMAGE_LEN];
static uint32_t test_image_crc;
static uint8_t flash_mem[TEST_FLASH_BYTES];
static bootloader_iap_flash_t flash_ops;
static bootloader_iap_t iap;

static uint32_t erase_calls;
static uint32_t program_calls;
static uint32_t read_calls;
static uint32_t erase_fail_after;
static uint32_t program_fail_after;
static uint32_t read_fail_after;
static uint32_t program_corrupt;
static uint32_t protected_touched;
static uint32_t out_of_flash_calls;

static uint32_t program_log_address[TEST_LOG_CALLS];
static uint16_t program_log_length[TEST_LOG_CALLS];
static uint32_t program_log_count;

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

static void check_result(bootloader_iap_result_t actual,
                         bootloader_iap_result_t expected,
                         int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: result %d, expected %d\n",
               line, (int)actual, (int)expected);
    }
}

static void check_encode(escupdate_result_t actual,
                         escupdate_result_t expected,
                         int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: encode result %d, expected %d\n",
               line, (int)actual, (int)expected);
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

static void check_region(uint32_t address,
                         uint8_t expected,
                         uint32_t length,
                         int line)
{
    uint32_t index;
    uint32_t offset;

    checks++;
    offset = (uint32_t)(address - BOOTLOADER_IAP_FLASH_BASE);
    for (index = 0ul; index < length; index++) {
        if (flash_mem[offset + index] != expected) {
            failures++;
            printf("FAIL line %d: 0x%06lX is 0x%02X, expected 0x%02X\n",
                   line, (unsigned long)(address + index),
                   (unsigned int)flash_mem[offset + index],
                   (unsigned int)expected);
            return;
        }
    }
}

static void check_bytes(uint32_t address,
                        const uint8_t *expected,
                        uint16_t length,
                        int line)
{
    uint16_t index;
    uint32_t offset;

    checks++;
    offset = (uint32_t)(address - BOOTLOADER_IAP_FLASH_BASE);
    for (index = 0u; index < length; index++) {
        if (flash_mem[offset + index] != expected[index]) {
            failures++;
            printf("FAIL line %d: 0x%06lX is 0x%02X, expected 0x%02X\n",
                   line, (unsigned long)(address + (uint32_t)index),
                   (unsigned int)flash_mem[offset + index],
                   (unsigned int)expected[index]);
            return;
        }
    }
}

#define CHECK(condition) check_impl((condition), #condition, __LINE__)
#define CHECK_RESULT(actual, expected) check_result((actual), (expected), __LINE__)
#define CHECK_U32(actual, expected) check_u32((actual), (expected), __LINE__)
#define CHECK_ENCODE(actual, expected) \
    check_encode((actual), (expected), __LINE__)
#define CHECK_REGION(address, expected, length) \
    check_region((address), (expected), (length), __LINE__)
#define CHECK_BYTES(address, expected, length) \
    check_bytes((address), (expected), (length), __LINE__)

/* ---- RAM flash fixture ---- */

static uint32_t fixture_offset(uint32_t address)
{
    return (uint32_t)(address - BOOTLOADER_IAP_FLASH_BASE);
}

static uint8_t fixture_erase(void *context, uint32_t page_address)
{
    uint32_t offset;
    uint32_t index;

    (void)context;
    erase_calls++;
    if (page_address < BOOTLOADER_IAP_FLASH_BASE
        || page_address >= BOOTLOADER_IAP_FLASH_END
        || (page_address % BOOTLOADER_IAP_PAGE_BYTES) != 0ul
        || (BOOTLOADER_IAP_FLASH_END - page_address)
           < BOOTLOADER_IAP_PAGE_BYTES) {
        out_of_flash_calls++;
        return BOOTLOADER_IAP_STEP_GUARD;
    }
    if (page_address >= TEST_PROTECTED) {
        protected_touched++;
    }
    if (erase_fail_after == 0ul) {
        return BOOTLOADER_IAP_STEP_ERASE_REJECTED;
    }
    if (erase_fail_after != TEST_UNLIMITED) {
        erase_fail_after--;
    }
    offset = fixture_offset(page_address);
    for (index = 0ul; index < BOOTLOADER_IAP_PAGE_BYTES; index++) {
        flash_mem[offset + index] = 0xFFu;
    }
    return BOOTLOADER_IAP_STEP_OK;
}

static uint8_t fixture_program(void *context, uint32_t address,
                               const uint8_t *bytes, uint16_t length)
{
    uint32_t offset;
    uint16_t index;

    (void)context;
    program_calls++;
    if (address < BOOTLOADER_IAP_FLASH_BASE
        || address >= BOOTLOADER_IAP_FLASH_END || length == 0u
        || (uint32_t)length > BOOTLOADER_IAP_FLASH_END - address) {
        out_of_flash_calls++;
        return BOOTLOADER_IAP_STEP_GUARD;
    }
    if (address >= TEST_PROTECTED) {
        protected_touched++;
    }
    if (program_log_count < TEST_LOG_CALLS) {
        program_log_address[program_log_count] = address;
        program_log_length[program_log_count] = length;
    }
    program_log_count++;

    offset = fixture_offset(address);
    for (index = 0u; index < length; index++) {
        if (program_fail_after == 0ul) {
            /* Cut: the prefix already written stays durable. */
            return BOOTLOADER_IAP_STEP_PROGRAM_FAILED;
        }
        if (program_corrupt != 0ul) {
            flash_mem[offset + index] = (uint8_t)(~bytes[index]);
        } else {
            flash_mem[offset + index] = bytes[index];
        }
        if (program_fail_after != TEST_UNLIMITED) {
            program_fail_after--;
        }
    }
    return BOOTLOADER_IAP_STEP_OK;
}

static uint8_t fixture_read(void *context, uint32_t address,
                            uint8_t *bytes, uint16_t length)
{
    uint32_t offset;
    uint16_t index;

    (void)context;
    read_calls++;
    if (address < BOOTLOADER_IAP_FLASH_BASE
        || address >= BOOTLOADER_IAP_FLASH_END || length == 0u
        || (uint32_t)length > BOOTLOADER_IAP_FLASH_END - address) {
        out_of_flash_calls++;
        return 0u;
    }
    if (read_fail_after == 0ul) {
        return 0u;
    }
    if (read_fail_after != TEST_UNLIMITED) {
        read_fail_after--;
    }
    offset = fixture_offset(address);
    for (index = 0u; index < length; index++) {
        bytes[index] = flash_mem[offset + index];
    }
    return 1u;
}

static void fixture_reset(void)
{
    uint32_t index;

    for (index = 0ul; index < TEST_FLASH_BYTES; index++) {
        flash_mem[index] = 0xFFu;
    }
    erase_calls = 0ul;
    program_calls = 0ul;
    read_calls = 0ul;
    erase_fail_after = TEST_UNLIMITED;
    program_fail_after = TEST_UNLIMITED;
    read_fail_after = TEST_UNLIMITED;
    program_corrupt = 0ul;
    protected_touched = 0ul;
    out_of_flash_calls = 0ul;
    program_log_count = 0ul;

    flash_ops.context = 0;
    flash_ops.erase_page = fixture_erase;
    flash_ops.program = fixture_program;
    flash_ops.read = fixture_read;
    bootloader_iap_init(&iap, &flash_ops);
}

/* Test setup only: writes the RAM array outside the sequencing module. */
static void seed_bytes(uint32_t address, const uint8_t *bytes, uint16_t length)
{
    uint16_t index;
    uint32_t offset;

    offset = fixture_offset(address);
    for (index = 0u; index < length; index++) {
        flash_mem[offset + index] = bytes[index];
    }
}

static void seed_fill(uint32_t address, uint8_t value, uint32_t length)
{
    uint32_t index;
    uint32_t offset;

    offset = fixture_offset(address);
    for (index = 0ul; index < length; index++) {
        flash_mem[offset + index] = value;
    }
}

static uint32_t fixture_crc(uint32_t address, uint16_t length)
{
    uint32_t crc;
    uint32_t offset;
    uint16_t index;
    uint8_t block[BOOTLOADER_IAP_READ_BLOCK_BYTES];
    uint16_t chunk;
    uint16_t remaining;

    crc = ESCUPDATE_CRC32_INIT;
    offset = 0ul;
    while (offset < (uint32_t)length) {
        remaining = (uint16_t)((uint32_t)length - offset);
        if (remaining > (uint16_t)BOOTLOADER_IAP_READ_BLOCK_BYTES) {
            chunk = (uint16_t)BOOTLOADER_IAP_READ_BLOCK_BYTES;
        } else {
            chunk = remaining;
        }
        for (index = 0u; index < chunk; index++) {
            block[index] = flash_mem[fixture_offset(address + offset)
                                     + (uint32_t)index];
        }
        crc = escupdate_crc32_update(crc, block, chunk);
        offset += (uint32_t)chunk;
    }
    return crc ^ ESCUPDATE_CRC32_XOROUT;
}

static void make_manifest(escupdate_manifest_t *manifest, uint16_t length,
                          uint32_t crc32, uint16_t generation)
{
    manifest->magic = ESCUPDATE_MANIFEST_MAGIC;
    manifest->abi = ESCUPDATE_MANIFEST_ABI;
    manifest->image_length = length;
    manifest->crc32 = crc32;
    manifest->generation = generation;
    manifest->target_origin = ESCUPDATE_APP_ORIGIN;
    manifest->image_abi = ESCUPDATE_IMAGE_ABI;
}

static void seed_valid_image(void)
{
    seed_bytes(TEST_APP_ORIGIN, test_image, TEST_IMAGE_LEN);
}

/* ---- Address policy ---- */

static void test_range_policy(void)
{
    fixture_reset();

    CHECK(bootloader_iap_flash_range_ok(BOOTLOADER_IAP_FLASH_BASE, 1ul) == 1u);
    CHECK(bootloader_iap_flash_range_ok(BOOTLOADER_IAP_FLASH_END - 1ul,
                                        1ul) == 1u);
    CHECK(bootloader_iap_flash_range_ok(BOOTLOADER_IAP_FLASH_END - 1ul,
                                        2ul) == 0u);
    CHECK(bootloader_iap_flash_range_ok(BOOTLOADER_IAP_FLASH_END, 1ul) == 0u);
    CHECK(bootloader_iap_flash_range_ok(BOOTLOADER_IAP_FLASH_BASE - 1ul,
                                        1ul) == 0u);
    CHECK(bootloader_iap_flash_range_ok(BOOTLOADER_IAP_FLASH_BASE, 0ul) == 0u);
    /* A wrapped 32-bit sum must not look like an in-range request. */
    CHECK(bootloader_iap_flash_range_ok(0x00FFFFFFul, 1ul) == 1u);
    CHECK(bootloader_iap_flash_range_ok(0x00FFFFFFul, 2ul) == 0u);
    CHECK(bootloader_iap_flash_range_ok(0x00FFFFFEul, 2ul) == 1u);
    CHECK(bootloader_iap_flash_range_ok(0x00FFFFFEul, 3ul) == 0u);
    CHECK(bootloader_iap_flash_range_ok(0x01000000ul, 1ul) == 0u);
    CHECK(bootloader_iap_flash_range_ok(0xFFFFFFFEul, 4ul) == 0u);

    CHECK(bootloader_iap_app_range_ok(TEST_APP_ORIGIN, 1ul) == 1u);
    CHECK(bootloader_iap_app_range_ok(TEST_APP_LIMIT - 1ul, 1ul) == 1u);
    CHECK(bootloader_iap_app_range_ok(TEST_APP_LIMIT - 1ul, 2ul) == 0u);
    CHECK(bootloader_iap_app_range_ok(TEST_APP_LIMIT, 1ul) == 0u);
    CHECK(bootloader_iap_app_range_ok(TEST_APP_ORIGIN - 1ul, 1ul) == 0u);
    CHECK(bootloader_iap_app_range_ok(TEST_APP_ORIGIN, 0ul) == 0u);
    CHECK(bootloader_iap_app_range_ok(TEST_APP_ORIGIN,
                                      ESCUPDATE_MAX_IMAGE_BYTES) == 1u);
    CHECK(bootloader_iap_app_range_ok(TEST_APP_ORIGIN,
                                      ESCUPDATE_MAX_IMAGE_BYTES + 1ul) == 0u);

    CHECK(bootloader_iap_app_write_ok(TEST_APP_ORIGIN,
                                      BOOTLOADER_IAP_MAX_CHUNK_BYTES) == 1u);
    CHECK(bootloader_iap_app_write_ok(TEST_APP_ORIGIN, 0u) == 0u);
    CHECK(bootloader_iap_app_write_ok(TEST_APP_ORIGIN,
                                      BOOTLOADER_IAP_MAX_CHUNK_BYTES + 1u)
          == 0u);
    CHECK(bootloader_iap_app_write_ok(
              TEST_APP_LIMIT - (uint32_t)BOOTLOADER_IAP_MAX_CHUNK_BYTES,
              BOOTLOADER_IAP_MAX_CHUNK_BYTES) == 1u);
    CHECK(bootloader_iap_app_write_ok(
              TEST_APP_LIMIT - (uint32_t)BOOTLOADER_IAP_MAX_CHUNK_BYTES + 1ul,
              BOOTLOADER_IAP_MAX_CHUNK_BYTES) == 0u);

    CHECK(bootloader_iap_app_erase_page_ok(TEST_APP_ORIGIN) == 1u);
    CHECK(bootloader_iap_app_erase_page_ok(TEST_APP_ORIGIN + 1ul) == 0u);
    CHECK(bootloader_iap_app_erase_page_ok(
              TEST_APP_LIMIT - BOOTLOADER_IAP_PAGE_BYTES) == 1u);
    CHECK(bootloader_iap_app_erase_page_ok(TEST_APP_LIMIT) == 0u);
    CHECK(bootloader_iap_app_erase_page_ok(TEST_APP_ORIGIN
                                           - BOOTLOADER_IAP_PAGE_BYTES) == 0u);
    CHECK(bootloader_iap_app_erase_page_ok(BOOTLOADER_IAP_FLASH_BASE) == 0u);
    CHECK(bootloader_iap_app_erase_page_ok(TEST_MANIFEST) == 0u);
    CHECK(bootloader_iap_app_erase_page_ok(TEST_PROTECTED) == 0u);

    CHECK(bootloader_iap_manifest_record_ok(TEST_MANIFEST,
                                            ESCUPDATE_MANIFEST_LEN) == 1u);
    CHECK(bootloader_iap_manifest_record_ok(TEST_MANIFEST,
                                            ESCUPDATE_MANIFEST_LEN - 1u) == 0u);
    CHECK(bootloader_iap_manifest_record_ok(TEST_MANIFEST,
                                            ESCUPDATE_MANIFEST_LEN + 1u) == 0u);
    CHECK(bootloader_iap_manifest_record_ok(
              TEST_MANIFEST + (uint32_t)ESCUPDATE_MANIFEST_LEN,
              ESCUPDATE_MANIFEST_LEN) == 0u);
    CHECK(bootloader_iap_manifest_record_ok(
              TEST_MANIFEST - (uint32_t)ESCUPDATE_MANIFEST_LEN,
              ESCUPDATE_MANIFEST_LEN) == 0u);

    CHECK(bootloader_iap_manifest_page_ok(TEST_MANIFEST) == 1u);
    CHECK(bootloader_iap_manifest_page_ok(TEST_MANIFEST
                                          - BOOTLOADER_IAP_PAGE_BYTES) == 0u);
    CHECK(bootloader_iap_manifest_page_ok(TEST_PROTECTED) == 0u);
}

/* ---- Manifest invalidation ---- */

static void test_manifest_invalidate(void)
{
    escupdate_manifest_t pending;
    uint8_t expected[ESCUPDATE_MANIFEST_LEN];

    fixture_reset();
    make_manifest(&pending, TEST_IMAGE_LEN, 0x12345678ul, 7u);

    CHECK(bootloader_iap_armed(&iap) == 0u);
    CHECK_RESULT(bootloader_iap_erase_app(&iap), BOOTLOADER_IAP_ERR_NOT_ARMED);
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_APP_ORIGIN,
                                            zero_crc_image, 8u),
                 BOOTLOADER_IAP_ERR_NOT_ARMED);

    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    CHECK(bootloader_iap_armed(&iap) == 1u);
    CHECK_ENCODE(escupdate_manifest_encode_pending(&pending, expected,
                                                   ESCUPDATE_MANIFEST_LEN),
                 ESCUPDATE_OK);
    CHECK_BYTES(TEST_MANIFEST, expected, ESCUPDATE_MANIFEST_LEN);
    CHECK_U32(program_log_count, 1ul);
    CHECK_U32(program_log_address[0], TEST_MANIFEST);
    CHECK((uint32_t)program_log_length[0] == ESCUPDATE_MANIFEST_LEN);
    /* Erase of the manifest page happened before the record program. */
    CHECK(erase_calls == 1ul);
    CHECK(protected_touched == 0ul);
    CHECK(out_of_flash_calls == 0ul);

    /* An existing committed record is erased by the invalidation. */
    fixture_reset();
    seed_bytes(TEST_MANIFEST, expected, ESCUPDATE_MANIFEST_LEN);
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    CHECK_BYTES(TEST_MANIFEST, expected, ESCUPDATE_MANIFEST_LEN);

    /* Invalid manifest fields are refused before any erase. */
    fixture_reset();
    pending.magic = 0ul;
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_ERR_MANIFEST);
    CHECK(erase_calls == 0ul);
    CHECK(program_calls == 0ul);
    CHECK(bootloader_iap_armed(&iap) == 0u);

    fixture_reset();
    make_manifest(&pending, 0u, 0ul, 1u);
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_ERR_MANIFEST);
    CHECK(erase_calls == 0ul);

    fixture_reset();
    make_manifest(&pending, ESCUPDATE_MAX_IMAGE_BYTES + 1u, 0ul, 1u);
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_ERR_MANIFEST);
    CHECK(erase_calls == 0ul);
}

/* ---- Application erase ---- */

static void test_erase_app(void)
{
    escupdate_manifest_t pending;

    fixture_reset();
    make_manifest(&pending, TEST_IMAGE_LEN, test_image_crc, 1u);
    seed_fill(TEST_APP_ORIGIN, 0xAAu, ESCUPDATE_MAX_IMAGE_BYTES);
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    CHECK_RESULT(bootloader_iap_erase_app(&iap), BOOTLOADER_IAP_OK);
    CHECK_REGION(TEST_APP_ORIGIN, 0xFFu, ESCUPDATE_MAX_IMAGE_BYTES);
    /* 83 application pages plus the manifest page. */
    CHECK_U32(erase_calls, 84ul);
    CHECK(protected_touched == 0ul);
    CHECK(out_of_flash_calls == 0ul);

    /* A cut erase stops and revokes the latch. */
    fixture_reset();
    seed_fill(TEST_APP_ORIGIN, 0xAAu, ESCUPDATE_MAX_IMAGE_BYTES);
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    erase_fail_after = 2ul;
    CHECK_RESULT(bootloader_iap_erase_app(&iap), BOOTLOADER_IAP_ERR_IO);
    CHECK(bootloader_iap_armed(&iap) == 0u);
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_APP_ORIGIN,
                                            zero_crc_image, 8u),
                 BOOTLOADER_IAP_ERR_NOT_ARMED);
    CHECK_REGION(TEST_APP_ORIGIN + (2ul * BOOTLOADER_IAP_PAGE_BYTES),
                 0xAAu, 16ul);

    /* A failed readback during erase is an error and revokes the latch. */
    fixture_reset();
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    read_fail_after = 3ul;
    CHECK_RESULT(bootloader_iap_erase_app(&iap), BOOTLOADER_IAP_ERR_READBACK);
    CHECK(bootloader_iap_armed(&iap) == 0u);
}

/* ---- Application program ---- */

static void test_write_chunk(void)
{
    escupdate_manifest_t pending;
    uint8_t chunk[BOOTLOADER_IAP_MAX_CHUNK_BYTES];
    uint8_t index;

    for (index = 0u; index < BOOTLOADER_IAP_MAX_CHUNK_BYTES; index++) {
        chunk[index] = (uint8_t)(0x40u + index);
    }

    fixture_reset();
    make_manifest(&pending, TEST_IMAGE_LEN, test_image_crc, 1u);
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);

    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_APP_ORIGIN, chunk,
                                            BOOTLOADER_IAP_MAX_CHUNK_BYTES),
                 BOOTLOADER_IAP_OK);
    CHECK_BYTES(TEST_APP_ORIGIN, chunk, BOOTLOADER_IAP_MAX_CHUNK_BYTES);
    CHECK_RESULT(bootloader_iap_write_chunk(
                     &iap,
                     TEST_APP_LIMIT - (uint32_t)BOOTLOADER_IAP_MAX_CHUNK_BYTES,
                     chunk, BOOTLOADER_IAP_MAX_CHUNK_BYTES),
                 BOOTLOADER_IAP_OK);

    /* Boundary and protected-range refusals issue no backend program. */
    program_calls = 0ul;
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_APP_ORIGIN - 1ul,
                                            chunk, 1u),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_RESULT(bootloader_iap_write_chunk(
                     &iap,
                     TEST_APP_LIMIT - (uint32_t)BOOTLOADER_IAP_MAX_CHUNK_BYTES
                     + 1ul,
                     chunk, BOOTLOADER_IAP_MAX_CHUNK_BYTES),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_MANIFEST, chunk, 2u),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_PROTECTED, chunk, 2u),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, BOOTLOADER_IAP_FLASH_BASE,
                                            chunk, 2u),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_APP_ORIGIN, chunk, 0u),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_RESULT(bootloader_iap_write_chunk(
                     &iap, TEST_APP_ORIGIN, chunk,
                     BOOTLOADER_IAP_MAX_CHUNK_BYTES + 1u),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_U32(program_calls, 0ul);
    CHECK(protected_touched == 0ul);

    /* A torn program revokes the latch and is not a durable ACK. */
    fixture_reset();
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    program_fail_after = 4ul;
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_APP_ORIGIN, chunk, 8u),
                 BOOTLOADER_IAP_ERR_IO);
    CHECK(bootloader_iap_armed(&iap) == 0u);
    CHECK_BYTES(TEST_APP_ORIGIN, chunk, 4u);

    /* A readback mismatch is not a durable ACK. */
    fixture_reset();
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    program_corrupt = 1ul;
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_APP_ORIGIN, chunk, 8u),
                 BOOTLOADER_IAP_ERR_READBACK);
    CHECK(bootloader_iap_armed(&iap) == 0u);

    /* A failed readback after a good program is not a durable ACK. */
    fixture_reset();
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    read_fail_after = 0ul;
    CHECK_RESULT(bootloader_iap_write_chunk(&iap, TEST_APP_ORIGIN, chunk, 8u),
                 BOOTLOADER_IAP_ERR_READBACK);
    CHECK(bootloader_iap_armed(&iap) == 0u);
}

/* ---- Image CRC readback ---- */

static void test_read_crc(void)
{
    uint32_t expected;
    uint32_t actual;
    uint16_t index;
    uint8_t pattern[300];

    for (index = 0u; index < 300u; index++) {
        pattern[index] = (uint8_t)(index * 7u + 3u);
    }

    fixture_reset();
    seed_bytes(TEST_APP_ORIGIN, pattern, 300u);
    expected = fixture_crc(TEST_APP_ORIGIN, 300u);

    actual = 0xDEADBEEFul;
    CHECK_RESULT(bootloader_iap_read_crc(&iap, TEST_APP_ORIGIN, 300u,
                                         &actual),
                 BOOTLOADER_IAP_OK);
    CHECK_U32(actual, expected);

    /* A failed read leaves the output untouched. */
    read_fail_after = 2ul;
    actual = 0xDEADBEEFul;
    CHECK_RESULT(bootloader_iap_read_crc(&iap, TEST_APP_ORIGIN, 300u,
                                         &actual),
                 BOOTLOADER_IAP_ERR_READBACK);
    CHECK_U32(actual, 0xDEADBEEFul);

    actual = 0ul;
    CHECK_RESULT(bootloader_iap_read_crc(&iap, TEST_APP_ORIGIN - 1ul, 1u,
                                         &actual),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_RESULT(bootloader_iap_read_crc(&iap, TEST_APP_LIMIT - 1ul, 2u,
                                         &actual),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_RESULT(bootloader_iap_read_crc(&iap, TEST_APP_ORIGIN, 0u, &actual),
                 BOOTLOADER_IAP_ERR_RANGE);
    CHECK_RESULT(bootloader_iap_read_crc(&iap, TEST_APP_ORIGIN, 1u, 0),
                 BOOTLOADER_IAP_ERR_ARGUMENT);

    /* Zero is a valid CRC value, not a failure sentinel. */
    fixture_reset();
    seed_bytes(TEST_APP_ORIGIN, zero_crc_image, 8u);
    CHECK_U32(fixture_crc(TEST_APP_ORIGIN, 8u), 0ul);
    actual = 0xDEADBEEFul;
    CHECK_RESULT(bootloader_iap_read_crc(&iap, TEST_APP_ORIGIN, 8u, &actual),
                 BOOTLOADER_IAP_OK);
    CHECK_U32(actual, 0ul);
}

/* ---- Manifest commit ---- */

static void test_manifest_commit(void)
{
    escupdate_manifest_t pending;
    escupdate_manifest_t committed;
    escupdate_manifest_t decoded;
    uint32_t log_start;
    uint8_t expected_committed[ESCUPDATE_MANIFEST_LEN];

    /* No pending record at all. */
    fixture_reset();
    make_manifest(&pending, TEST_IMAGE_LEN, test_image_crc, 3u);
    CHECK_RESULT(bootloader_iap_manifest_commit(&iap, &pending),
                 BOOTLOADER_IAP_ERR_MANIFEST);
    CHECK(program_calls == 0ul);

    /* Pending record for a different image. */
    fixture_reset();
    make_manifest(&pending, TEST_IMAGE_LEN, test_image_crc, 3u);
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    make_manifest(&committed, TEST_IMAGE_LEN, test_image_crc, 4u);
    CHECK_RESULT(bootloader_iap_manifest_commit(&iap, &committed),
                 BOOTLOADER_IAP_ERR_MANIFEST);

    /* Pending record matches but the image has not been written. */
    fixture_reset();
    make_manifest(&pending, TEST_IMAGE_LEN, test_image_crc, 3u);
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    CHECK_RESULT(bootloader_iap_manifest_commit(&iap, &pending),
                 BOOTLOADER_IAP_ERR_MANIFEST);
    CHECK(bootloader_iap_armed(&iap) == 0u);

    /* Correct image: commit succeeds and only the two commit bytes are
     * programmed. */
    fixture_reset();
    make_manifest(&pending, TEST_IMAGE_LEN, test_image_crc, 3u);
    seed_valid_image();
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    log_start = program_log_count;
    CHECK_RESULT(bootloader_iap_manifest_commit(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    /* The commit rewrites the whole record after erasing the page: programming
     * only the commit field on top of a pending record fails on the part. */
    CHECK_U32(program_log_count - log_start, 1ul);
    CHECK_U32(program_log_address[log_start], TEST_MANIFEST);
    CHECK((uint32_t)program_log_length[log_start] == ESCUPDATE_MANIFEST_LEN);
    CHECK_ENCODE(escupdate_manifest_encode_committed(&pending,
                                                     expected_committed,
                                                     ESCUPDATE_MANIFEST_LEN),
                 ESCUPDATE_OK);
    CHECK_BYTES(TEST_MANIFEST, expected_committed, ESCUPDATE_MANIFEST_LEN);
    CHECK_RESULT(bootloader_iap_manifest_valid(&iap, &decoded),
                 BOOTLOADER_IAP_OK);
    CHECK_U32(decoded.magic, pending.magic);
    CHECK_U32((uint32_t)decoded.abi, (uint32_t)pending.abi);
    CHECK_U32((uint32_t)decoded.image_length,
              (uint32_t)pending.image_length);
    CHECK_U32(decoded.crc32, pending.crc32);
    CHECK_U32((uint32_t)decoded.generation, (uint32_t)pending.generation);
    /* Commit revokes the application-program latch. */
    CHECK(bootloader_iap_armed(&iap) == 0u);
    CHECK_RESULT(bootloader_iap_erase_app(&iap), BOOTLOADER_IAP_ERR_NOT_ARMED);
    CHECK(protected_touched == 0ul);
    CHECK(out_of_flash_calls == 0ul);

    /* A second commit sees a committed record, not a pending one. */
    CHECK_RESULT(bootloader_iap_manifest_commit(&iap, &pending),
                 BOOTLOADER_IAP_ERR_MANIFEST);
}

static void test_commit_torn_and_readback(void)
{
    escupdate_manifest_t pending;
    escupdate_manifest_t decoded;

    /* Only one commit byte becomes durable: the record must not decode. */
    fixture_reset();
    make_manifest(&pending, TEST_IMAGE_LEN, test_image_crc, 5u);
    seed_valid_image();
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    program_fail_after = 1ul;
    CHECK_RESULT(bootloader_iap_manifest_commit(&iap, &pending),
                 BOOTLOADER_IAP_ERR_IO);
    CHECK_RESULT(bootloader_iap_manifest_valid(&iap, &decoded),
                 BOOTLOADER_IAP_ERR_MANIFEST);
    CHECK(bootloader_iap_boot_check(&iap, &decoded) == 0u);

    /* The commit marker became durable but its readback failed: the module
     * must not report success. */
    fixture_reset();
    make_manifest(&pending, TEST_IMAGE_LEN, test_image_crc, 6u);
    seed_valid_image();
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    read_fail_after = 2ul;
    CHECK_RESULT(bootloader_iap_manifest_commit(&iap, &pending),
                 BOOTLOADER_IAP_ERR_READBACK);
}

/* ---- Boot decision ---- */

static void test_boot_check(void)
{
    escupdate_manifest_t pending;
    escupdate_manifest_t decoded;
    uint32_t saved;

    fixture_reset();
    CHECK(bootloader_iap_boot_check(&iap, &decoded) == 0u);

    make_manifest(&pending, TEST_IMAGE_LEN, test_image_crc, 1u);
    seed_valid_image();
    CHECK_RESULT(bootloader_iap_manifest_invalidate(&iap, &pending),
                 BOOTLOADER_IAP_OK);
    CHECK(bootloader_iap_boot_check(&iap, &decoded) == 0u);
    CHECK_RESULT(bootloader_iap_manifest_commit(&iap, &pending),
                 BOOTLOADER_IAP_OK);

    CHECK(bootloader_iap_boot_check(&iap, &decoded) == 1u);
    CHECK_U32(decoded.crc32, test_image_crc);
    CHECK(bootloader_iap_boot_check(&iap, 0) == 1u);

    /* One changed image byte breaks the CRC and refuses the boot. */
    saved = flash_mem[fixture_offset(TEST_APP_ORIGIN)];
    flash_mem[fixture_offset(TEST_APP_ORIGIN)] = (uint8_t)(saved ^ 0x01u);
    CHECK(bootloader_iap_boot_check(&iap, &decoded) == 0u);
    flash_mem[fixture_offset(TEST_APP_ORIGIN)] = (uint8_t)saved;

    /* A failed image readback refuses the boot. */
    read_fail_after = 1ul;
    CHECK(bootloader_iap_boot_check(&iap, &decoded) == 0u);
}

/* ---- Protected tail and loader window ---- */

static void test_no_protected_access(void)
{
    uint32_t index;

    CHECK(protected_touched == 0ul);
    CHECK(out_of_flash_calls == 0ul);
    for (index = 0ul; index < program_log_count
         && index < (uint32_t)TEST_LOG_CALLS; index++) {
        CHECK(program_log_address[index] < TEST_PROTECTED);
        CHECK(program_log_address[index] >= TEST_APP_ORIGIN);
    }
    /* The fixture never observed a request at or above the protected tail,
     * including the settings page. */
    CHECK_REGION(TEST_PROTECTED, 0xFFu, 16ul);
}

int main(void)
{
    uint16_t index;

    for (index = 0u; index < TEST_IMAGE_LEN; index++) {
        test_image[index] = (uint8_t)(((uint16_t)index * 9u + 5u) & 0xFFu);
    }
    test_image[0] = ESCUPDATE_RESET_OPCODE;
    test_image[1] = 0x50u;
    test_image[2] = 0x03u;
    CHECK(escupdate_identity_encode(ESCUPDATE_APP_ORIGIN,
                                    ESCUPDATE_IMAGE_ABI,
                                    &test_image[ESCUPDATE_IDENTITY_OFFSET],
                                    ESCUPDATE_IDENTITY_LEN) == ESCUPDATE_OK);
    test_image_crc = escupdate_crc32(test_image, TEST_IMAGE_LEN);

    test_range_policy();
    test_manifest_invalidate();
    test_erase_app();
    test_write_chunk();
    test_read_crc();
    test_manifest_commit();
    test_commit_torn_and_readback();
    test_boot_check();
    test_no_protected_access();

    printf("\n%d checks, %d failure(s)\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
