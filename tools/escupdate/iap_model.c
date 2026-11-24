/*
 * iap_model.c
 *
 * Host-only in-memory implementation of the modeled IAP surface.  See
 * iap_model.h for the address map, assumptions and limits.  All manifest
 * bytes and checksums come from escupdate_protocol.c; this file contains no
 * little-endian field layout of its own.
 */

#include "iap_model.h"

static const uint8_t *iap_flash_pointer(const iap_model_t *model,
                                        uint32_t address)
{
    return &model->flash[(uint32_t)(address - IAP_MODEL_FLASH_BASE)];
}

static uint8_t iap_range_in_flash(uint32_t address, uint32_t length)
{
    if (length == 0ul) {
        return 0u;
    }
    if (address < IAP_MODEL_FLASH_BASE || address >= IAP_MODEL_FLASH_END) {
        return 0u;
    }
    if (length > IAP_MODEL_FLASH_END - address) {
        return 0u;
    }
    return 1u;
}

static uint8_t iap_range_in_app(uint32_t address, uint32_t length)
{
    if (length == 0ul) {
        return 0u;
    }
    if (address < ESCUPDATE_APP_ORIGIN || address >= ESCUPDATE_APP_LIMIT) {
        return 0u;
    }
    if (length > ESCUPDATE_APP_LIMIT - address) {
        return 0u;
    }
    return 1u;
}

static uint8_t iap_bytes_equal(const uint8_t *left,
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

/* Invariant guard, not an observable IAP read. */
static uint8_t iap_committed_record_present(const iap_model_t *model)
{
    escupdate_manifest_t decoded;

    if (escupdate_manifest_decode(iap_flash_pointer(
                                      model, IAP_MODEL_MANIFEST_ADDRESS),
                                  ESCUPDATE_MANIFEST_LEN,
                                  &decoded) == ESCUPDATE_OK) {
        return 1u;
    }
    return 0u;
}

static iap_result_t iap_take_read(iap_model_t *model)
{
    if (model->read_calls_before_failure == 0ul) {
        return IAP_ERR_READ;
    }
    if (model->read_calls_before_failure != IAP_MODEL_NO_LIMIT) {
        model->read_calls_before_failure--;
    }
    return IAP_OK;
}

static iap_result_t iap_read_raw(iap_model_t *model,
                                 uint32_t address,
                                 uint8_t *data,
                                 uint16_t length)
{
    iap_result_t result;
    uint32_t index;
    const uint8_t *source;

    if (iap_range_in_flash(address, (uint32_t)length) == 0u) {
        return IAP_ERR_RANGE;
    }
    result = iap_take_read(model);
    if (result != IAP_OK) {
        return result;
    }
    source = iap_flash_pointer(model, address);
    for (index = 0ul; index < (uint32_t)length; index++) {
        data[index] = source[index];
    }
    model->read_calls_ok++;
    return IAP_OK;
}

static iap_result_t iap_erase_page_raw(iap_model_t *model,
                                       uint32_t page_address)
{
    uint32_t index;
    uint32_t offset;

    if (iap_range_in_flash(page_address, IAP_MODEL_PAGE_BYTES) == 0u) {
        return IAP_ERR_RANGE;
    }
    if ((page_address % IAP_MODEL_PAGE_BYTES) != 0ul) {
        return IAP_ERR_ALIGN;
    }
    if (model->erase_pages_before_failure == 0ul) {
        return IAP_ERR_FAULT;
    }
    if (model->erase_pages_before_failure != IAP_MODEL_NO_LIMIT) {
        model->erase_pages_before_failure--;
    }

    offset = (uint32_t)(page_address - IAP_MODEL_FLASH_BASE);
    for (index = 0ul; index < IAP_MODEL_PAGE_BYTES; index++) {
        model->flash[offset + index] = 0xFFu;
    }
    model->erase_pages_ok++;
    if (model->erase_readback_fail_after == 0ul) {
        return IAP_ERR_READBACK;
    }
    if (model->erase_readback_fail_after != IAP_MODEL_NO_LIMIT) {
        model->erase_readback_fail_after--;
    }
    return IAP_OK;
}

static iap_result_t iap_program_raw(iap_model_t *model,
                                    uint32_t address,
                                    const uint8_t *data,
                                    uint16_t length)
{
    uint32_t allowed;
    uint32_t index;
    uint32_t offset;

    if (iap_range_in_flash(address, (uint32_t)length) == 0u) {
        return IAP_ERR_RANGE;
    }
    offset = (uint32_t)(address - IAP_MODEL_FLASH_BASE);
    for (index = 0ul; index < (uint32_t)length; index++) {
        if (model->flash[offset + index] != 0xFFu) {
            /* All-or-nothing precheck: a rejected program changes nothing. */
            return IAP_ERR_PROGRAM;
        }
    }

    allowed = (uint32_t)length;
    if (model->write_bytes_before_failure != IAP_MODEL_NO_LIMIT
        && model->write_bytes_before_failure < allowed) {
        allowed = model->write_bytes_before_failure;
    }
    for (index = 0ul; index < allowed; index++) {
        model->flash[offset + index] = data[index];
        model->programmed_bytes++;
    }
    if (allowed < (uint32_t)length) {
        model->write_bytes_before_failure = 0ul;
        return IAP_ERR_FAULT;
    }
    if (model->write_bytes_before_failure != IAP_MODEL_NO_LIMIT) {
        model->write_bytes_before_failure -= allowed;
    }
    return IAP_OK;
}

void iap_model_reset_ram(iap_model_t *model)
{
    model->erase_pages_ok = 0ul;
    model->programmed_bytes = 0ul;
    model->read_calls_ok = 0ul;
    model->invalidation_confirmed = 0u;
    iap_model_faults_clear(model);
}

void iap_model_init(iap_model_t *model)
{
    uint32_t index;

    for (index = 0ul; index < IAP_MODEL_FLASH_BYTES; index++) {
        model->flash[index] = 0xFFu;
    }
    iap_model_reset_ram(model);
}

void iap_model_faults_clear(iap_model_t *model)
{
    model->erase_pages_before_failure = IAP_MODEL_NO_LIMIT;
    model->erase_readback_fail_after = IAP_MODEL_NO_LIMIT;
    model->write_bytes_before_failure = IAP_MODEL_NO_LIMIT;
    model->read_calls_before_failure = IAP_MODEL_NO_LIMIT;
}

void iap_model_fail_reads_after(iap_model_t *model, uint32_t successful_reads)
{
    model->read_calls_before_failure = successful_reads;
}

void iap_model_cut_erases_after(iap_model_t *model, uint32_t pages)
{
    model->erase_pages_before_failure = pages;
}

void iap_model_fail_erase_readback_after(iap_model_t *model, uint32_t pages)
{
    model->erase_readback_fail_after = pages;
}

void iap_model_cut_writes_after(iap_model_t *model, uint32_t bytes)
{
    model->write_bytes_before_failure = bytes;
}

iap_result_t iap_erase_page(iap_model_t *model, uint32_t page_address)
{
    if (iap_range_in_flash(page_address, IAP_MODEL_PAGE_BYTES) == 0u) {
        return IAP_ERR_RANGE;
    }
    if ((page_address % IAP_MODEL_PAGE_BYTES) != 0ul) {
        return IAP_ERR_ALIGN;
    }
    if (iap_range_in_app(page_address, IAP_MODEL_PAGE_BYTES) == 0u) {
        return IAP_ERR_PROTECTED;
    }
    if (iap_committed_record_present(model) != 0u) {
        return IAP_ERR_MANIFEST;
    }
    if (model->invalidation_confirmed == 0u) {
        return IAP_ERR_NOT_ARMED;
    }
    return iap_erase_page_raw(model, page_address);
}

iap_result_t iap_erase_app(iap_model_t *model)
{
    iap_result_t result;
    uint32_t page_address;

    if ((ESCUPDATE_APP_LIMIT - ESCUPDATE_APP_ORIGIN) % IAP_MODEL_PAGE_BYTES
        != 0ul) {
        return IAP_ERR_RANGE;
    }
    if (iap_committed_record_present(model) != 0u) {
        return IAP_ERR_MANIFEST;
    }
    if (model->invalidation_confirmed == 0u) {
        return IAP_ERR_NOT_ARMED;
    }
    for (page_address = ESCUPDATE_APP_ORIGIN;
         page_address < ESCUPDATE_APP_LIMIT;
         page_address += IAP_MODEL_PAGE_BYTES) {
        result = iap_erase_page_raw(model, page_address);
        if (result != IAP_OK) {
            return result;
        }
    }
    return IAP_OK;
}

iap_result_t iap_write_chunk(iap_model_t *model,
                             uint32_t address,
                             const uint8_t *data,
                             uint16_t length)
{
    if (iap_range_in_flash(address, (uint32_t)length) == 0u) {
        return IAP_ERR_RANGE;
    }
    if (iap_range_in_app(address, (uint32_t)length) == 0u) {
        return IAP_ERR_PROTECTED;
    }
    if (iap_committed_record_present(model) != 0u) {
        return IAP_ERR_MANIFEST;
    }
    if (model->invalidation_confirmed == 0u) {
        return IAP_ERR_NOT_ARMED;
    }
    return iap_program_raw(model, address, data, length);
}

iap_result_t iap_read_crc(iap_model_t *model,
                          uint32_t address,
                          uint16_t length,
                          uint32_t *crc32)
{
    iap_result_t result;

    if (iap_range_in_flash(address, (uint32_t)length) == 0u) {
        return IAP_ERR_RANGE;
    }
    result = iap_take_read(model);
    if (result != IAP_OK) {
        return result;
    }
    *crc32 = escupdate_crc32(iap_flash_pointer(model, address), length);
    model->read_calls_ok++;
    return IAP_OK;
}

iap_result_t iap_read_bytes(iap_model_t *model,
                            uint32_t address,
                            uint8_t *data,
                            uint16_t length)
{
    if (data == 0) {
        return IAP_ERR_RANGE;
    }
    return iap_read_raw(model, address, data, length);
}

iap_result_t iap_manifest_invalidate(iap_model_t *model,
                                     const escupdate_manifest_t *pending)
{
    uint8_t expected[ESCUPDATE_MANIFEST_LEN];
    uint8_t raw[ESCUPDATE_MANIFEST_LEN];
    escupdate_manifest_t decoded;
    escupdate_result_t encode_result;
    iap_result_t result;

    /* Every attempt revokes; only exact readback below can restore it. */
    model->invalidation_confirmed = 0u;

    encode_result = escupdate_manifest_encode_pending(pending, expected,
                                                      ESCUPDATE_MANIFEST_LEN);
    if (encode_result != ESCUPDATE_OK) {
        return IAP_ERR_MANIFEST;
    }
    result = iap_erase_page_raw(model, IAP_MODEL_MANIFEST_ADDRESS);
    if (result != IAP_OK) {
        return result;
    }
    result = iap_program_raw(model, IAP_MODEL_MANIFEST_ADDRESS, expected,
                             ESCUPDATE_MANIFEST_LEN);
    if (result != IAP_OK) {
        return result;
    }
    result = iap_read_raw(model, IAP_MODEL_MANIFEST_ADDRESS, raw,
                          ESCUPDATE_MANIFEST_LEN);
    if (result != IAP_OK) {
        return result;
    }
    if (iap_bytes_equal(raw, expected, ESCUPDATE_MANIFEST_LEN) == 0u) {
        return IAP_ERR_MANIFEST;
    }
    if (escupdate_manifest_decode(raw, ESCUPDATE_MANIFEST_LEN, &decoded)
        == ESCUPDATE_OK) {
        return IAP_ERR_MANIFEST;
    }
    model->invalidation_confirmed = 1u;
    return IAP_OK;
}

iap_result_t iap_manifest_commit(iap_model_t *model,
                                 const escupdate_manifest_t *manifest)
{
    uint8_t pending_expected[ESCUPDATE_MANIFEST_LEN];
    uint8_t committed_expected[ESCUPDATE_MANIFEST_LEN];
    uint8_t raw[ESCUPDATE_MANIFEST_LEN];
    escupdate_manifest_t decoded;
    escupdate_result_t encode_result;
    iap_result_t result;
    uint32_t actual_crc32;

    /* Commit is a boundary: no later app operation may rely on old permission. */
    model->invalidation_confirmed = 0u;

    encode_result = escupdate_manifest_encode_pending(
        manifest, pending_expected, ESCUPDATE_MANIFEST_LEN);
    if (encode_result != ESCUPDATE_OK) {
        return IAP_ERR_MANIFEST;
    }
    encode_result = escupdate_manifest_encode_committed(
        manifest, committed_expected, ESCUPDATE_MANIFEST_LEN);
    if (encode_result != ESCUPDATE_OK) {
        return IAP_ERR_MANIFEST;
    }

    result = iap_read_raw(model, IAP_MODEL_MANIFEST_ADDRESS, raw,
                          ESCUPDATE_MANIFEST_LEN);
    if (result != IAP_OK) {
        return result;
    }
    if (iap_bytes_equal(raw, pending_expected, ESCUPDATE_MANIFEST_LEN) == 0u) {
        return IAP_ERR_MANIFEST;
    }

    /* The marker is written only after the whole declared image checks out. */
    result = iap_read_crc(model, ESCUPDATE_APP_ORIGIN, manifest->image_length,
                          &actual_crc32);
    if (result != IAP_OK) {
        return result;
    }
    if (actual_crc32 != manifest->crc32) {
        return IAP_ERR_CRC;
    }

    result = iap_program_raw(model,
                             IAP_MODEL_MANIFEST_ADDRESS
                                 + ESCUPDATE_MANIFEST_COMMIT_OFFSET,
                             &committed_expected[
                                 ESCUPDATE_MANIFEST_COMMIT_OFFSET],
                             ESCUPDATE_MANIFEST_COMMIT_BYTES);
    if (result != IAP_OK) {
        return result;
    }

    result = iap_read_raw(model, IAP_MODEL_MANIFEST_ADDRESS, raw,
                          ESCUPDATE_MANIFEST_LEN);
    if (result != IAP_OK) {
        return result;
    }
    if (escupdate_manifest_decode(raw, ESCUPDATE_MANIFEST_LEN, &decoded)
        != ESCUPDATE_OK) {
        return IAP_ERR_MANIFEST;
    }
    if (decoded.magic != manifest->magic
        || decoded.abi != manifest->abi
        || decoded.image_length != manifest->image_length
        || decoded.crc32 != manifest->crc32
        || decoded.generation != manifest->generation) {
        return IAP_ERR_MANIFEST;
    }
    if (iap_bytes_equal(raw, committed_expected, ESCUPDATE_MANIFEST_LEN)
        == 0u) {
        return IAP_ERR_MANIFEST;
    }
    return IAP_OK;
}

iap_result_t iap_manifest_valid(iap_model_t *model,
                                escupdate_manifest_t *manifest)
{
    uint8_t raw[ESCUPDATE_MANIFEST_LEN];
    iap_result_t result;

    result = iap_read_raw(model, IAP_MODEL_MANIFEST_ADDRESS, raw,
                          ESCUPDATE_MANIFEST_LEN);
    if (result != IAP_OK) {
        return result;
    }
    if (escupdate_manifest_decode(raw, ESCUPDATE_MANIFEST_LEN, manifest)
        != ESCUPDATE_OK) {
        return IAP_ERR_MANIFEST;
    }
    return IAP_OK;
}

iap_boot_decision_t iap_boot_decision(iap_model_t *model,
                                      escupdate_manifest_t *manifest)
{
    escupdate_manifest_t stored;
    uint32_t actual_crc32;

    if (iap_manifest_valid(model, &stored) != IAP_OK) {
        return IAP_BOOT_STAY_LOADER;
    }
    if (iap_read_crc(model, ESCUPDATE_APP_ORIGIN, stored.image_length,
                     &actual_crc32) != IAP_OK) {
        return IAP_BOOT_STAY_LOADER;
    }
    if (actual_crc32 != stored.crc32) {
        return IAP_BOOT_STAY_LOADER;
    }
    if (manifest != 0) {
        *manifest = stored;
    }
    return IAP_BOOT_RUN_APP;
}
