/*
 * iap_model.h
 *
 * Host-only RAM model of the AI8051U code-flash IAP surface used by the
 * bootloader.  It exists so the update sequencing rules can be exercised
 * deterministically before any C251 target, hardware or ISP operation exists.
 *
 * The model is NOT product code and is not compiled into a firmware target.
 * It uses the real Task 2 module for every byte layout and checksum:
 *
 *   - escupdate_manifest_encode_pending() / encode_committed() produce the
 *     expected manifest bytes; this file never spells an endian layout.
 *   - escupdate_manifest_decode() decides whether a record is committed.
 *   - escupdate_crc32() computes the full-image readback CRC.
 *
 * App erase/write permission is a latch: it is set only by a successful
 * iap_manifest_invalidate() readback and revoked by every invalidation and
 * commit attempt.  This models the loader's sequencing rule; the separate
 * committed-record check remains in force for raw/injected records.
 *
 * Address map, taken from the approved design and Task 2 constants:
 *
 *   [0x00FF0000, 0x00FF1000)  bootloader (conceptually; init leaves it blank)
 *   [0x00FF1000, 0x00FFF600)  app / BootApp                 (512-byte pages)
 *   [0x00FFF600, 0x00FFF800)  manifest page                 (512-byte page)
 *   [0x00FFF800, 0x01000000)  protected tail, incl. settings page
 *
 * APP_ORIGIN/APP_LIMIT come from escupdate_protocol.h, so this model cannot
 * silently drift from the Task 2 window.
 *
 * What the RAM model assumes:
 *
 *   - A page erase makes that 512-byte page read back 0xFF.  Erases are
 *     atomic per page except for the injected cut counter, which stops before
 *     a page erase or between page erases; the model never represents a
 *     half-erased page.
 *   - A program operation requires every target byte to be erased (0xFF).
 *     A non-erased target is rejected with no change.  A real NOR cell may
 *     partially program in that situation; the model deliberately does not
 *     claim to reproduce it.
 *   - Programmed bytes become exactly the requested data bits.  Cut writes
 *     stop at a byte boundary and leave the programmed prefix durable.
 *   - Reads return the array contents and can fail only at whole-call
 *     granularity through the injected read counter.
 *   - A reset boundary keeps every flash byte and loses the permission latch,
 *     the counters and any injected fault.  iap_model_reset_ram() models that
 *     reboot; only iap_model_init() blanks the array.
 *   - Addresses are 32-bit values; the model rejects arithmetic that leaves
 *     [0x00FF0000, 0x01000000) instead of relying on 24-bit truncation.
 *
 * What it does not prove:
 *
 *   - Physical torn-page, brown-out, endurance, retention, ECC, charge-pump or
 *     timing behavior of the real flash controller.
 *   - C251 pointer width, memory-space qualifiers, IAP register sequencing,
 *     interrupt interaction, watchdog behavior or linker placement.
 *   - That the settings page is preserved on silicon; that needs ISP/hardware
 *     evidence under a separately authorized gate.  The model only proves
 *     that the modeled bootloader operations do not address the tail.
 */

#ifndef IAP_MODEL_H
#define IAP_MODEL_H

#ifndef ESCUPDATE_HOST_TEST
#error "iap_model.h is host-test only; define ESCUPDATE_HOST_TEST"
#endif

#include "escupdate_protocol.h"

#define IAP_MODEL_FLASH_BASE        0x00FF0000ul
#define IAP_MODEL_FLASH_END         0x01000000ul
#define IAP_MODEL_FLASH_BYTES       (IAP_MODEL_FLASH_END - IAP_MODEL_FLASH_BASE)
#define IAP_MODEL_PAGE_BYTES        512ul
#define IAP_MODEL_MANIFEST_ADDRESS  ESCUPDATE_APP_LIMIT
#define IAP_MODEL_PROTECTED_ADDRESS 0x00FFF800ul
#define IAP_MODEL_NO_LIMIT          0xFFFFFFFFul

typedef enum iap_result {
    IAP_OK = 0,
    IAP_ERR_RANGE,      /* outside the modeled flash, zero length or overflow */
    IAP_ERR_ALIGN,      /* page address is not 512-byte aligned */
    IAP_ERR_PROTECTED,  /* valid flash, but not the app region this API owns */
    IAP_ERR_NOT_ARMED,  /* no successful invalidation readback since boundary */
    IAP_ERR_MANIFEST,   /* committed record present, or record bytes mismatch */
    IAP_ERR_PROGRAM,    /* target bytes were not erased; nothing changed */
    IAP_ERR_READ,       /* injected read failure; output is not valid */
    IAP_ERR_READBACK,   /* erase command completed but readback did not verify */
    IAP_ERR_CRC,        /* full declared image readback CRC does not match */
    IAP_ERR_FAULT       /* injected erase/write cut; durable prefix may remain */
} iap_result_t;

typedef enum iap_boot_decision {
    IAP_BOOT_STAY_LOADER = 0,
    IAP_BOOT_RUN_APP
} iap_boot_decision_t;

typedef struct iap_model {
    uint8_t flash[IAP_MODEL_FLASH_BYTES];
    uint32_t erase_pages_ok;
    uint32_t programmed_bytes;
    uint32_t read_calls_ok;
    uint32_t erase_pages_before_failure;
    uint32_t erase_readback_fail_after;
    uint32_t write_bytes_before_failure;
    uint32_t read_calls_before_failure;
    /*
     * Permission latch: reset on init, revoked at the start of every
     * invalidation attempt and every commit attempt, set only by a successful
     * invalidation whose exact pending record was read back.  It is volatile
     * because this models a flag the real loader must re-check after IAP
     * calls; fault clearing never sets it.
     */
    volatile uint8_t invalidation_confirmed;
} iap_model_t;

/* Blank flash (all 0xFF) followed by iap_model_reset_ram(): zero counters, no
 * injected faults, app operations unarmed. */
void iap_model_init(iap_model_t *model);

/*
 * Model a reboot: flash[] is unchanged, while the permission latch, all three
 * counters and any injected fault return to their post-init values.  Durable
 * pending records, erased pages and written prefixes therefore survive, but
 * the new session must confirm a fresh invalidation before it may erase or
 * write again.
 */
void iap_model_reset_ram(iap_model_t *model);

/*
 * Fault injection.  Each limit counts operations from the call onwards and
 * leaves the counter exhausted after the failure; nothing re-arms implicitly.
 * iap_model_faults_clear() restores all three to IAP_MODEL_NO_LIMIT.  It does
 * not arm app operations or change the invalidation latch.
 */
void iap_model_faults_clear(iap_model_t *model);
/* The next successful_reads read calls succeed; later calls return READ. */
void iap_model_fail_reads_after(iap_model_t *model, uint32_t successful_reads);
/* The next pages page erases succeed; the following one changes nothing. */
void iap_model_cut_erases_after(iap_model_t *model, uint32_t pages);
/* The next pages page erases complete, but their readback reports a mismatch.
 * This models a command that returned success and a verification that did
 * not confirm the erased value. */
void iap_model_fail_erase_readback_after(iap_model_t *model, uint32_t pages);
/* The next program calls may write this many bytes in total; a longer
 * call writes the prefix and then fails. */
void iap_model_cut_writes_after(iap_model_t *model, uint32_t bytes);

/*
 * Erase one 512-byte page.  Range, alignment and protection errors take
 * precedence.  A committed manifest refuses app erases; otherwise the
 * invalidation latch must be set.  The caller must first make
 * iap_manifest_invalidate() confirm that no committed record remains.
 */
iap_result_t iap_erase_page(iap_model_t *model, uint32_t page_address);

/*
 * Erase every app page, in ascending order, stopping at the first failure.
 * Requires the same confirmed invalidation as iap_erase_page().
 */
iap_result_t iap_erase_app(iap_model_t *model);

/*
 * Program application bytes.  The range must lie wholly inside the app window;
 * loader, manifest and tail are refused with IAP_ERR_PROTECTED.  A committed
 * manifest refuses ordinary writes; otherwise the invalidation latch must be
 * set or IAP_ERR_NOT_ARMED is returned.  programmed_bytes counts durable
 * bytes, including a prefix left by an injected cut.
 */
iap_result_t iap_write_chunk(iap_model_t *model,
                             uint32_t address,
                             const uint8_t *data,
                             uint16_t length);

/*
 * Read completion and CRC value are separate outputs.  On IAP_OK, *crc32 is
 * the product CRC of exactly `length` bytes and may legitimately be zero.  On
 * any error, *crc32 is untouched.
 */
iap_result_t iap_read_crc(iap_model_t *model,
                          uint32_t address,
                          uint16_t length,
                          uint32_t *crc32);

/*
 * Raw readback of `length` bytes into `data`.  This is the byte-level read the
 * startup-window policy needs for the manifest record and the declared image;
 * completion is reported by the return value and the bytes are only valid on
 * IAP_OK.  It consumes the injected read-fault counter exactly like
 * iap_read_crc(), so a failed or partial read is observable.
 */
iap_result_t iap_read_bytes(iap_model_t *model,
                            uint32_t address,
                            uint8_t *data,
                            uint16_t length);

/*
 * Invalidate: erase the manifest page, write the pending 24-byte record,
 * read it back and require that it is not decodable as committed.  OK is the
 * confirmation the caller needs before the first app erase.  The permission
 * latch is revoked at entry and set only after the exact pending bytes are
 * read back successfully, so a failed erase, torn write or failed readback
 * leaves app operations refused even after fault injection is cleared.  A
 * failure before the page erase leaves the old committed record (and old app)
 * intact; a failure after it leaves no committed record, so the loader stays
 * in place.
 */
iap_result_t iap_manifest_invalidate(iap_model_t *model,
                                     const escupdate_manifest_t *pending);

/*
 * Commit: requires the pending record on flash to match this manifest, then
 * verifies the full declared image by readback CRC, then programs only the
 * commit field (the last two bytes).  OK is returned only after a successful
 * readback that decodes to the complete committed record.  The permission
 * latch is revoked at entry and is never restored here: a failed commit
 * leaves app operations refused until a new confirmed invalidation, and a
 * durable commit is protected by the committed-record check.  If marker bytes
 * became durable but the readback failed, this returns an error even though a
 * later reboot may accept the image; the live session must not acknowledge it.
 */
iap_result_t iap_manifest_commit(iap_model_t *model,
                                 const escupdate_manifest_t *manifest);

/* Decode the 24-byte record.  IAP_ERR_MANIFEST covers pending/torn bytes. */
iap_result_t iap_manifest_valid(iap_model_t *model,
                                escupdate_manifest_t *manifest);

/*
 * Reboot policy, independent of any live session: a committed, decodable
 * record plus a successful full declared-image readback CRC permits the app.
 * Anything else, including a read failure or CRC mismatch, stays in loader.
 */
iap_boot_decision_t iap_boot_decision(iap_model_t *model,
                                      escupdate_manifest_t *manifest);

#endif /* IAP_MODEL_H */
