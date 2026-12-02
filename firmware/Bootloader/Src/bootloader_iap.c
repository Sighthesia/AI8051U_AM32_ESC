/*
 * bootloader_iap.c
 *
 * Protected application-update sequencing.  See bootloader_iap.h for the
 * memory map, the address rules and the durable-readback contract.  This
 * translation unit performs no I/O and touches no MCU register: every flash
 * command goes through the injected bootloader_iap_flash_t.
 */

#include "bootloader_iap.h"

/* ---- Small helpers ---- */

static uint8_t bootloader_iap_bytes_equal(const uint8_t *left,
                                          const uint8_t *right,
                                          uint16_t length)
{
    uint16_t index;

    for (index = 0u; index < length; index++) {
        if (left[index] != right[index]) {
            return 0u;
        }
    }
    return 1u;
}

static uint8_t bootloader_iap_bytes_erased(const uint8_t *bytes,
                                           uint16_t length)
{
    uint16_t index;

    for (index = 0u; index < length; index++) {
        if (bytes[index] != 0xFFu) {
            return 0u;
        }
    }
    return 1u;
}

/* A refused request never reached the flash, so it must not destroy the
 * invalidation latch.  Only an operation that could have changed durable
 * state revokes it. */
static uint8_t bootloader_iap_failure_is_durable(
    bootloader_iap_result_t result)
{
    if (result == BOOTLOADER_IAP_ERR_IO
        || result == BOOTLOADER_IAP_ERR_READBACK
        || result == BOOTLOADER_IAP_ERR_PROTECTED
        || result == BOOTLOADER_IAP_ERR_ALIGN) {
        return 1u;
    }
    return 0u;
}

/* Record the step code a failed backend command or readback reported.  The
 * byte is diagnostic only: it never changes a result code. */
uint8_t bootloader_iap_last_flash_error;

#define bootloader_iap_record_error(step) \
    (bootloader_iap_last_flash_error = (uint8_t)(step))

static uint8_t bootloader_iap_backend_ready(const bootloader_iap_t *iap)
{
    if (iap == 0 || iap->flash == 0) {
        return 0u;
    }
    if (iap->flash->erase_page == 0 || iap->flash->program == 0
        || iap->flash->read == 0) {
        return 0u;
    }
    return 1u;
}

/* One checked raw read.  Completion is the result code; byte values never
 * signal failure. */
static bootloader_iap_result_t bootloader_iap_read_raw(bootloader_iap_t *iap,
                                                       uint32_t address,
                                                       uint8_t *bytes,
                                                       uint16_t length)
{
    if (bootloader_iap_backend_ready(iap) == 0u || bytes == 0) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    if (bootloader_iap_flash_range_ok(address, (uint32_t)length) == 0u) {
        return BOOTLOADER_IAP_ERR_RANGE;
    }
    if (iap->flash->read(iap->flash->context, address, bytes, length) == 0u) {
        return BOOTLOADER_IAP_ERR_IO;
    }
    return BOOTLOADER_IAP_OK;
}

/* ---- Pure address policy ---- */

uint8_t bootloader_iap_flash_range_ok(uint32_t address, uint32_t length)
{
    if (length == 0ul) {
        return 0u;
    }
    if (address < BOOTLOADER_IAP_FLASH_BASE
        || address >= BOOTLOADER_IAP_FLASH_END) {
        return 0u;
    }
    /* 32-bit subtraction cannot wrap here because address is below the end. */
    if (length > BOOTLOADER_IAP_FLASH_END - address) {
        return 0u;
    }
    return 1u;
}

uint8_t bootloader_iap_app_range_ok(uint32_t address, uint32_t length)
{
    if (length == 0ul) {
        return 0u;
    }
    if (address < ESCUPDATE_APP_ORIGIN || address >= ESCUPDATE_APP_LIMIT) {
        return 0u;
    }
    /* Upper end is exclusive: a request ending exactly at APP_LIMIT is inside
     * the application and must not touch the manifest page. */
    if (length > ESCUPDATE_APP_LIMIT - address) {
        return 0u;
    }
    return 1u;
}

uint8_t bootloader_iap_app_write_ok(uint32_t address, uint16_t length)
{
    if (length == 0u || length > BOOTLOADER_IAP_MAX_CHUNK_BYTES) {
        return 0u;
    }
    return bootloader_iap_app_range_ok(address, (uint32_t)length);
}

uint8_t bootloader_iap_app_erase_page_ok(uint32_t page_address)
{
    if ((page_address % BOOTLOADER_IAP_PAGE_BYTES) != 0ul) {
        return 0u;
    }
    /* The page itself must be wholly inside the application window.  A page
     * that starts below APP_ORIGIN or ends above APP_LIMIT is refused. */
    if (page_address < ESCUPDATE_APP_ORIGIN) {
        return 0u;
    }
    if (page_address > ESCUPDATE_APP_LIMIT - BOOTLOADER_IAP_PAGE_BYTES) {
        return 0u;
    }
    return 1u;
}

uint8_t bootloader_iap_manifest_record_ok(uint32_t address, uint16_t length)
{
    if (address != BOOTLOADER_IAP_MANIFEST_ADDRESS) {
        return 0u;
    }
    if (length != ESCUPDATE_MANIFEST_LEN) {
        return 0u;
    }
    return 1u;
}

uint8_t bootloader_iap_manifest_page_ok(uint32_t page_address)
{
    if (page_address != BOOTLOADER_IAP_MANIFEST_ADDRESS) {
        return 0u;
    }
    if (page_address >= BOOTLOADER_IAP_PROTECTED_START) {
        return 0u;
    }
    return 1u;
}

/* ---- Lifecycle ---- */

void bootloader_iap_init(bootloader_iap_t *iap,
                         const bootloader_iap_flash_t *flash)
{
    if (iap == 0) {
        return;
    }
    iap->flash = flash;
    iap->armed = 0u;
    iap->erasing = 0u;
    iap->erase_page = ESCUPDATE_APP_ORIGIN;
}

uint8_t bootloader_iap_armed(const bootloader_iap_t *iap)
{
    if (iap == 0) {
        return 0u;
    }
    return iap->armed;
}

/* ---- Manifest invalidation ---- */

bootloader_iap_result_t bootloader_iap_manifest_invalidate(
    bootloader_iap_t *iap, const escupdate_manifest_t *pending)
{
    /* One record buffer, read back byte at a time.  Two 24-byte arrays plus a
     * 20-byte decode structure in this frame pushed the ERASE path over the
     * loader's fixed 256-byte stack; the overflow corrupts the maintenance
     * adapter's file scope, after which every later maintenance frame is
     * ignored and only a reboot recovers. */
    uint8_t record[ESCUPDATE_MANIFEST_LEN];
    uint8_t probe;
    uint16_t index;
    escupdate_manifest_t decoded;

    if (iap == 0) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    /* Revoke first: a failed attempt must never leave application erase or
     * program enabled. */
    iap->armed = 0u;

    if (pending == 0) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    if (bootloader_iap_backend_ready(iap) == 0u) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    /* Encodes magic, ABI and the image-length bound; the generation and CRC
     * are accepted as given and the commit field becomes FF FF. */
    if (escupdate_manifest_encode_pending(pending, record,
                                          ESCUPDATE_MANIFEST_LEN)
        != ESCUPDATE_OK) {
        return BOOTLOADER_IAP_ERR_MANIFEST;
    }
    if (bootloader_iap_manifest_page_ok(BOOTLOADER_IAP_MANIFEST_ADDRESS)
        == 0u) {
        return BOOTLOADER_IAP_ERR_PROTECTED;
    }

    /* Call the backend directly, but keep its step code: the manifest page is
     * the first page of the protected tail, and "refused" reads very
     * differently from "erased but not 0xFF" when this fails on hardware. */
    bootloader_iap_last_flash_error =
        iap->flash->erase_page(iap->flash->context,
                               BOOTLOADER_IAP_MANIFEST_ADDRESS);
    if (bootloader_iap_last_flash_error != BOOTLOADER_IAP_STEP_OK) {
        return BOOTLOADER_IAP_ERR_IO;
    }
    /* The old record must be gone before the pending record is programmed; a
     * page that did not erase would otherwise keep a committed image. */
    for (index = 0u; index < (uint16_t)ESCUPDATE_MANIFEST_LEN; index++) {
        if (bootloader_iap_read_raw(iap,
                                    BOOTLOADER_IAP_MANIFEST_ADDRESS
                                        + (uint32_t)index,
                                    &probe, 1u) != BOOTLOADER_IAP_OK) {
            return BOOTLOADER_IAP_ERR_READBACK;
        }
        if (probe != 0xFFu) {
            return BOOTLOADER_IAP_ERR_READBACK;
        }
    }

    bootloader_iap_last_flash_error =
        iap->flash->program(iap->flash->context,
                            BOOTLOADER_IAP_MANIFEST_ADDRESS,
                            record, ESCUPDATE_MANIFEST_LEN);
    if (bootloader_iap_last_flash_error != BOOTLOADER_IAP_STEP_OK) {
        return BOOTLOADER_IAP_ERR_IO;
    }
    for (index = 0u; index < (uint16_t)ESCUPDATE_MANIFEST_LEN; index++) {
        if (bootloader_iap_read_raw(iap,
                                    BOOTLOADER_IAP_MANIFEST_ADDRESS
                                        + (uint32_t)index,
                                    &probe, 1u) != BOOTLOADER_IAP_OK) {
            bootloader_iap_record_error(BOOTLOADER_IAP_STEP_PROGRAM_READBACK);
            return BOOTLOADER_IAP_ERR_READBACK;
        }
        if (probe != record[index]) {
            bootloader_iap_record_error(BOOTLOADER_IAP_STEP_PROGRAM_READBACK);
            return BOOTLOADER_IAP_ERR_READBACK;
        }
        record[index] = probe;
    }
    /* A pending record must never decode as committed.  If it does, the
     * module refuses to arm rather than trust an unexpected commit marker. */
    if (escupdate_manifest_decode(record, ESCUPDATE_MANIFEST_LEN, &decoded)
        == ESCUPDATE_OK) {
        return BOOTLOADER_IAP_ERR_MANIFEST;
    }

    iap->armed = 1u;
    return BOOTLOADER_IAP_OK;
}

/* ---- Application erase and program ---- */

/* Set only by a target that must keep a hardware watchdog fed while a flash
 * command blocks the core.  Every host fixture leaves it NULL. */
void (*bootloader_iap_watchdog_feed)(void) = 0;

/* Start a staged erase: no flash access, just a cursor at the first page.  It
 * requires the invalidation latch, so a window with no confirmed invalidation
 * can never be erased through the staged path either. */
bootloader_iap_result_t bootloader_iap_erase_app_begin(bootloader_iap_t *iap)
{
    if (bootloader_iap_backend_ready(iap) == 0u) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    if (iap->armed == 0u) {
        return BOOTLOADER_IAP_ERR_NOT_ARMED;
    }
    iap->erasing = 1u;
    iap->erase_page = ESCUPDATE_APP_ORIGIN;
    return BOOTLOADER_IAP_OK;
}

/* One page of the staged whole-window erase.  A failure ends the erase and
 * revokes the latch here, so a partially erased window is never resumed. */
bootloader_iap_result_t bootloader_iap_erase_app_step(bootloader_iap_t *iap,
                                                      uint8_t *more)
{
    bootloader_iap_result_t result;
    uint8_t block[BOOTLOADER_IAP_READ_BLOCK_BYTES];
    uint32_t page;
    uint32_t offset;

    if (more != 0) {
        *more = 0u;
    }
    if (bootloader_iap_backend_ready(iap) == 0u) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    if (iap->erasing == 0u || iap->erase_page >= ESCUPDATE_APP_LIMIT) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    page = iap->erase_page;
    if (bootloader_iap_app_erase_page_ok(page) == 0u) {
        result = BOOTLOADER_IAP_ERR_PROTECTED;
    } else {
        bootloader_iap_last_flash_error =
            iap->flash->erase_page(iap->flash->context, page);
        result = BOOTLOADER_IAP_OK;
        if (bootloader_iap_last_flash_error != BOOTLOADER_IAP_STEP_OK) {
            result = BOOTLOADER_IAP_ERR_IO;
        }
        /* Read the whole page back before moving on: an erase that did not
         * complete must not be reported as durable. */
        offset = 0ul;
        while (result == BOOTLOADER_IAP_OK
               && offset < BOOTLOADER_IAP_PAGE_BYTES) {
            if (bootloader_iap_read_raw(
                    iap, page + offset, block,
                    (uint16_t)BOOTLOADER_IAP_READ_BLOCK_BYTES)
                != BOOTLOADER_IAP_OK) {
                bootloader_iap_record_error(BOOTLOADER_IAP_STEP_ERASE_READBACK);
                result = BOOTLOADER_IAP_ERR_READBACK;
            } else if (bootloader_iap_bytes_erased(
                           block, (uint16_t)BOOTLOADER_IAP_READ_BLOCK_BYTES)
                       == 0u) {
                bootloader_iap_record_error(BOOTLOADER_IAP_STEP_ERASE_READBACK);
                result = BOOTLOADER_IAP_ERR_READBACK;
            } else {
                offset += BOOTLOADER_IAP_READ_BLOCK_BYTES;
            }
        }
    }
    if (result != BOOTLOADER_IAP_OK) {
        iap->erasing = 0u;
        if (bootloader_iap_failure_is_durable(result) != 0u) {
            iap->armed = 0u;
        }
        return result;
    }
    iap->erase_page = page + BOOTLOADER_IAP_PAGE_BYTES;
    if (iap->erase_page < ESCUPDATE_APP_LIMIT) {
        if (more != 0) {
            *more = 1u;
        }
    } else {
        iap->erasing = 0u;
    }
    return BOOTLOADER_IAP_OK;
}

/* The blocking form: the staging state is set up here and consumed by step(),
 * so the two share one cursor and one set of checks. */
bootloader_iap_result_t bootloader_iap_erase_app(bootloader_iap_t *iap)
{
    bootloader_iap_result_t result;
    uint8_t more;

    result = bootloader_iap_erase_app_begin(iap);
    if (result != BOOTLOADER_IAP_OK) {
        return result;
    }
    more = 1u;
    while (more != 0u) {
        result = bootloader_iap_erase_app_step(iap, &more);
        if (result != BOOTLOADER_IAP_OK) {
            return result;
        }
    }
    return BOOTLOADER_IAP_OK;
}

uint16_t bootloader_iap_erase_pages_done(const bootloader_iap_t *iap)
{
    if (iap == 0 || iap->erase_page <= (uint32_t)ESCUPDATE_APP_ORIGIN) {
        return 0u;
    }
    /* 512-byte pages, so the shift is exact and no library divide is needed. */
    return (uint16_t)((iap->erase_page - (uint32_t)ESCUPDATE_APP_ORIGIN) >> 9);
}

/* Body of one program attempt.  A failed command, a durable prefix or a
 * mismatching readback revokes the latch in the caller. */
static bootloader_iap_result_t bootloader_iap_write_chunk_body(
    bootloader_iap_t *iap, uint32_t address, const uint8_t *bytes,
    uint16_t length)
{
    uint8_t readback[BOOTLOADER_IAP_MAX_CHUNK_BYTES];

    if (bootloader_iap_app_write_ok(address, length) == 0u) {
        return BOOTLOADER_IAP_ERR_RANGE;
    }
    if (iap->flash->program(iap->flash->context, address, bytes, length)
        != BOOTLOADER_IAP_STEP_OK) {
        return BOOTLOADER_IAP_ERR_IO;
    }
    if (bootloader_iap_read_raw(iap, address, readback, length)
        != BOOTLOADER_IAP_OK) {
        return BOOTLOADER_IAP_ERR_READBACK;
    }
    if (bootloader_iap_bytes_equal(readback, bytes, length) == 0u) {
        return BOOTLOADER_IAP_ERR_READBACK;
    }
    return BOOTLOADER_IAP_OK;
}

bootloader_iap_result_t bootloader_iap_write_chunk(bootloader_iap_t *iap,
                                                   uint32_t address,
                                                   const uint8_t *bytes,
                                                   uint16_t length)
{
    bootloader_iap_result_t result;

    if (bootloader_iap_backend_ready(iap) == 0u || bytes == 0) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    if (iap->armed == 0u) {
        return BOOTLOADER_IAP_ERR_NOT_ARMED;
    }
    result = bootloader_iap_write_chunk_body(iap, address, bytes, length);
    if (bootloader_iap_failure_is_durable(result) != 0u) {
        iap->armed = 0u;
    }
    return result;
}

/* ---- Image CRC readback ---- */

bootloader_iap_result_t bootloader_iap_read_crc(bootloader_iap_t *iap,
                                                uint32_t address,
                                                uint16_t length,
                                                uint32_t *crc32)
{
    uint8_t block[BOOTLOADER_IAP_READ_BLOCK_BYTES];
    uint32_t crc;
    uint16_t offset;
    uint16_t chunk;
    uint16_t remaining;

    if (bootloader_iap_backend_ready(iap) == 0u || crc32 == 0) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    if (bootloader_iap_app_range_ok(address, (uint32_t)length) == 0u) {
        return BOOTLOADER_IAP_ERR_RANGE;
    }

    crc = ESCUPDATE_CRC32_INIT;
    offset = 0u;
    while (offset < length) {
        remaining = (uint16_t)(length - offset);
        if (remaining > (uint16_t)BOOTLOADER_IAP_READ_BLOCK_BYTES) {
            chunk = (uint16_t)BOOTLOADER_IAP_READ_BLOCK_BYTES;
        } else {
            chunk = remaining;
        }
        if (bootloader_iap_read_raw(iap, address + (uint32_t)offset, block,
                                    chunk) != BOOTLOADER_IAP_OK) {
            return BOOTLOADER_IAP_ERR_READBACK;
        }
        crc = escupdate_crc32_update(crc, block, chunk);
        offset = (uint16_t)(offset + chunk);
    }
    crc ^= ESCUPDATE_CRC32_XOROUT;
    /* Written only after every byte was read; zero is a valid value. */
    *crc32 = crc;
    return BOOTLOADER_IAP_OK;
}

/* ---- Image identity and reset target ---- */

/*
 * Read the 16-byte identity record and the three-byte reset LJMP from the
 * declared image and check them against the manifest.  These are flash reads,
 * not a second write: the record is ordinary image DATA programmed earlier.
 * A failed read is READBACK; a metadata mismatch is MANIFEST; a reset target
 * outside the declared span is RANGE.
 */
static bootloader_iap_result_t bootloader_iap_check_image(
    bootloader_iap_t *iap, const escupdate_manifest_t *manifest)
{
    uint8_t record[ESCUPDATE_IDENTITY_LEN];
    uint8_t reset[3];
    escupdate_result_t result;

    if (manifest == 0) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    if ((uint32_t)manifest->image_length < ESCUPDATE_IMAGE_MIN_BYTES) {
        return BOOTLOADER_IAP_ERR_MANIFEST;
    }
    if (bootloader_iap_read_raw(iap,
                                manifest->target_origin
                                    + ESCUPDATE_IDENTITY_OFFSET,
                                record, ESCUPDATE_IDENTITY_LEN)
        != BOOTLOADER_IAP_OK) {
        return BOOTLOADER_IAP_ERR_READBACK;
    }
    if (bootloader_iap_read_raw(iap, manifest->target_origin,
                                reset, 3u) != BOOTLOADER_IAP_OK) {
        return BOOTLOADER_IAP_ERR_READBACK;
    }

    result = escupdate_image_check(manifest, record, reset);
    if (result == ESCUPDATE_OK) {
        return BOOTLOADER_IAP_OK;
    }
    if (result == ESCUPDATE_ERR_RANGE) {
        return BOOTLOADER_IAP_ERR_RANGE;
    }
    return BOOTLOADER_IAP_ERR_MANIFEST;
}

/* ---- Manifest commit ----
 *
 * Split so the frames never nest.  The C251 stack is a fixed 256 bytes in
 * EDATA and this is the deepest chain in the loader; keeping the record
 * buffers in one function and the image checks in another is what keeps the
 * peak under that budget without spending any extra code.
 */

/* The record on flash must be the pending record for this image. */
static bootloader_iap_result_t bootloader_iap_manifest_confirm_pending(
    bootloader_iap_t *iap, const escupdate_manifest_t *manifest)
{
    uint8_t record[ESCUPDATE_MANIFEST_LEN];
    uint8_t probe;
    uint16_t index;

    if (escupdate_manifest_encode_pending(manifest, record,
                                          ESCUPDATE_MANIFEST_LEN)
        != ESCUPDATE_OK) {
        return BOOTLOADER_IAP_ERR_MANIFEST;
    }
    for (index = 0u; index < (uint16_t)ESCUPDATE_MANIFEST_LEN; index++) {
        if (bootloader_iap_read_raw(iap,
                                    BOOTLOADER_IAP_MANIFEST_ADDRESS
                                        + (uint32_t)index,
                                    &probe, 1u) != BOOTLOADER_IAP_OK) {
            return BOOTLOADER_IAP_ERR_READBACK;
        }
        if (probe != record[index]) {
            return BOOTLOADER_IAP_ERR_MANIFEST;
        }
    }
    return BOOTLOADER_IAP_OK;
}

/* Erase the page, write the whole committed record and decode its readback. */
static bootloader_iap_result_t bootloader_iap_manifest_write_committed(
    bootloader_iap_t *iap, const escupdate_manifest_t *manifest)
{
    uint8_t record[ESCUPDATE_MANIFEST_LEN];
    uint8_t probe;
    uint16_t index;
    escupdate_manifest_t decoded;

    if (escupdate_manifest_encode_committed(manifest, record,
                                            ESCUPDATE_MANIFEST_LEN)
        != ESCUPDATE_OK) {
        return BOOTLOADER_IAP_ERR_MANIFEST;
    }
    bootloader_iap_last_flash_error =
        iap->flash->erase_page(iap->flash->context,
                               BOOTLOADER_IAP_MANIFEST_ADDRESS);
    if (bootloader_iap_last_flash_error != BOOTLOADER_IAP_STEP_OK) {
        return BOOTLOADER_IAP_ERR_IO;
    }
    if (iap->flash->program(iap->flash->context,
                            BOOTLOADER_IAP_MANIFEST_ADDRESS,
                            record, ESCUPDATE_MANIFEST_LEN)
        != BOOTLOADER_IAP_STEP_OK) {
        return BOOTLOADER_IAP_ERR_IO;
    }
    for (index = 0u; index < (uint16_t)ESCUPDATE_MANIFEST_LEN; index++) {
        if (bootloader_iap_read_raw(iap,
                                    BOOTLOADER_IAP_MANIFEST_ADDRESS
                                        + (uint32_t)index,
                                    &probe, 1u) != BOOTLOADER_IAP_OK) {
            return BOOTLOADER_IAP_ERR_READBACK;
        }
        record[index] = probe;
    }
    if (escupdate_manifest_decode(record, ESCUPDATE_MANIFEST_LEN, &decoded)
        != ESCUPDATE_OK) {
        return BOOTLOADER_IAP_ERR_READBACK;
    }
    if (decoded.magic != manifest->magic
        || decoded.abi != manifest->abi
        || decoded.image_length != manifest->image_length
        || decoded.crc32 != manifest->crc32
        || decoded.generation != manifest->generation) {
        return BOOTLOADER_IAP_ERR_READBACK;
    }
    return BOOTLOADER_IAP_OK;
}

bootloader_iap_result_t bootloader_iap_manifest_commit(
    bootloader_iap_t *iap, const escupdate_manifest_t *manifest)
{
    bootloader_iap_result_t result;

    if (iap == 0) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    /* Commit ends the update: application erase/program is refused afterwards
     * even if the commit itself fails. */
    iap->armed = 0u;

    if (manifest == 0 || bootloader_iap_backend_ready(iap) == 0u) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    result = bootloader_iap_manifest_confirm_pending(iap, manifest);
    if (result != BOOTLOADER_IAP_OK) {
        return result;
    }
    /* Identity record, reset target and declaration, read from flash before
     * the marker can become durable.  The declared image CRC was checked by the
     * gate's verify_app() before it asked for this commit; reading the whole
     * image again here cost the stack this split is trying to save. */
    result = bootloader_iap_check_image(iap, manifest);
    if (result != BOOTLOADER_IAP_OK) {
        return result;
    }
    return bootloader_iap_manifest_write_committed(iap, manifest);
}

bootloader_iap_result_t bootloader_iap_manifest_valid(
    bootloader_iap_t *iap, escupdate_manifest_t *manifest)
{
    uint8_t readback[ESCUPDATE_MANIFEST_LEN];

    if (manifest == 0) {
        return BOOTLOADER_IAP_ERR_ARGUMENT;
    }
    if (bootloader_iap_read_raw(iap, BOOTLOADER_IAP_MANIFEST_ADDRESS,
                                readback, ESCUPDATE_MANIFEST_LEN)
        != BOOTLOADER_IAP_OK) {
        return BOOTLOADER_IAP_ERR_READBACK;
    }
    if (escupdate_manifest_decode(readback, ESCUPDATE_MANIFEST_LEN, manifest)
        != ESCUPDATE_OK) {
        return BOOTLOADER_IAP_ERR_MANIFEST;
    }
    return BOOTLOADER_IAP_OK;
}

/* ---- Boot decision ---- */

uint8_t bootloader_iap_boot_check(bootloader_iap_t *iap,
                                  escupdate_manifest_t *manifest)
{
    escupdate_manifest_t decoded;
    uint32_t actual_crc;

    if (bootloader_iap_manifest_valid(iap, &decoded) != BOOTLOADER_IAP_OK) {
        return 0u;
    }
    if (bootloader_iap_check_image(iap, &decoded) != BOOTLOADER_IAP_OK) {
        return 0u;
    }
    if (bootloader_iap_read_crc(iap, ESCUPDATE_APP_ORIGIN,
                                decoded.image_length, &actual_crc)
        != BOOTLOADER_IAP_OK) {
        return 0u;
    }
    if (actual_crc != decoded.crc32) {
        return 0u;
    }
    if (manifest != 0) {
        *manifest = decoded;
    }
    return 1u;
}
