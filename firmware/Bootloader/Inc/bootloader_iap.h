/*
 * bootloader_iap.h
 *
 * Protected application-update sequencing for the C251 bootloader.
 *
 * This module owns the flash-side rules only.  It contains no UART, no ESC Bus
 * frame, no interrupt, no reset and no jump.  The physical flash commands are
 * injected through bootloader_iap_flash_t, so the same source is exercised by
 * the strict host tests with a RAM flash fixture and, in a later slice, by a
 * C251 backend over the IAP registers.
 *
 * Memory map (all addresses are 24-bit code-flash addresses):
 *
 *   [0x00FF0000, 0x00FF1000)  loader              never erased or programmed
 *   [0x00FF1000, 0x00FFF600)  application         the only erase/program area
 *   [0x00FFF600, 0x00FFF800)  manifest page       one 512-byte page
 *   [0x00FFF800, 0x01000000)  protected tail      never erased or programmed
 *
 * The 24-byte manifest record lives at 0x00FFF600 and is the only part of the
 * manifest page this module writes.  The tail contains the product settings
 * page; this module has no request that can address it.
 *
 * Hard rules enforced here:
 *
 *   - Every address and length is checked in 32 bits before a backend call:
 *     the request must start at or above 0x00FF0000, end at or below
 *     0x01000000, and never wrap.  A 24-bit address outside the flash or an
 *     address+length sum that leaves it is refused.
 *   - Application erases are 512-byte page aligned and wholly inside the
 *     application window.  The loader, manifest page and protected tail are
 *     refused.  The application and manifest ranges are adjacent but disjoint;
 *     a request that would cross a boundary is refused rather than clamped.
 *   - The manifest is invalidated before any application erase and committed
 *     last.  Invalidation erases the manifest page, writes the pending record,
 *     reads it back and requires the exact pending bytes (commit field 0xFFFF,
 *     wire bytes FF FF).  Application erase and program stay locked until that
 *     readback succeeded.
 *   - Every erase and program is followed by a readback of the same bytes
 *     before this module reports success.  A readback failure, a partial
 *     program or a mismatching byte is an error, never a durable ACK.
 *   - Commit reads the pending record, requires it to match the requested
 *     image, reads the identity record and reset target from the declared
 *     image, reads back the complete declared image and compares its
 *     CRC32/ISO-HDLC, and only then programs the last two bytes of the record
 *     (the commit field).  Bytes 0..21 are never reprogrammed.  The committed
 *     record is read back and decoded field for field before success.  A
 *     failure at or after the marker program is reported as an error; the
 *     module never claims the durable state and never retries by itself.
 *   - A zero CRC is an ordinary value.  Read completion is reported by the
 *     result code, never by a CRC value, and the CRC output is left untouched
 *     when the read fails.
 *   - No operation can erase or program [0x00FFF800, 0x01000000) or the
 *     loader window; the host tests assert this against the backend call log.
 *
 * What this module does not do:
 *
 *   - It does not touch an IAP register, set IAP_TPS, disable interrupts or
 *     stall the CPU.  The C251 backend is a later slice and is not linked into
 *     any target yet: the fixed 4 KiB loader window cannot hold the existing
 *     maintenance stack (9,944 measured bytes against a 4,096-byte window), so
 *     wiring it is blocked on the shared APP_ORIGIN contract.  The measurement
 *     and the refusal are recorded in firmware/Bootloader/LOADER_WINDOW_CAPACITY.md.
 *   - It does not decide when an update may run, does not generate a token,
 *     does not encode a wire frame and does not hand off to the application.
 *   - It does not prove physical flash behaviour: page-erase atomicity, torn
 *     page behaviour, endurance, retention or command timing remain unverified
 *     on silicon.
 */

#ifndef BOOTLOADER_IAP_H
#define BOOTLOADER_IAP_H

#include "escupdate_protocol.h"

/* ---- Code-flash address map ---- */
#define BOOTLOADER_IAP_FLASH_BASE           0x00FF0000ul
#define BOOTLOADER_IAP_FLASH_END            0x01000000ul
#define BOOTLOADER_IAP_PAGE_BYTES           512ul
#define BOOTLOADER_IAP_LOADER_LIMIT         ESCUPDATE_APP_ORIGIN
#define BOOTLOADER_IAP_MANIFEST_ADDRESS     ESCUPDATE_APP_LIMIT
#define BOOTLOADER_IAP_MANIFEST_PAGE_BYTES  BOOTLOADER_IAP_PAGE_BYTES
#define BOOTLOADER_IAP_PROTECTED_START      0x00FFF800ul

/* Byte offset of the commit field inside the manifest record.  One shared
 * definition: the protocol encoder, this module and the host model use it. */
#define BOOTLOADER_IAP_COMMIT_OFFSET        ESCUPDATE_MANIFEST_COMMIT_OFFSET
#define BOOTLOADER_IAP_COMMIT_BYTES         ESCUPDATE_MANIFEST_COMMIT_BYTES

/* Largest single program request.  Matches the maintenance DATA chunk limit. */
#define BOOTLOADER_IAP_MAX_CHUNK_BYTES      ESCUPDATE_MAX_CHUNK_BYTES

/*
 * Step code carried by a failed flash command.  The backend's erase_page and
 * program callbacks return one of these values: 0 means the command
 * completed, any other value is the failure reason.  The read callback keeps
 * its 1/0 completion convention.  bootloader_iap_last_flash_error carries
 * the code of the most recent failure to the maintenance ACK's series byte.
 */
#define BOOTLOADER_IAP_STEP_OK              0u
#define BOOTLOADER_IAP_STEP_GUARD           1u  /* local address/range guard */
#define BOOTLOADER_IAP_STEP_ERASE_REJECTED  2u  /* CMD_FAIL set after trigger */
#define BOOTLOADER_IAP_STEP_ERASE_TIMEOUT   3u  /* bounded wait expired */
#define BOOTLOADER_IAP_STEP_ERASE_READBACK  4u  /* erased page did not read 0xFF */
#define BOOTLOADER_IAP_STEP_PROGRAM_FAILED  5u  /* program command failed */
#define BOOTLOADER_IAP_STEP_PROGRAM_READBACK 6u /* programmed bytes differed */
#define BOOTLOADER_IAP_STEP_OTHER           7u  /* any other failure */
/* Diagnostic sub-steps for the application erase, reported in the same
 * series byte.  GUARD alone cannot tell an early return in the runtime from a
 * refused page in the driver, and the erase path has three such places. */
#define BOOTLOADER_IAP_STEP_ERASE_DECLARATION 8u  /* manifest invalidate */
#define BOOTLOADER_IAP_STEP_ERASE_WINDOW      9u  /* erase window refused */
#define BOOTLOADER_IAP_STEP_ERASE_SLICE      10u  /* one page slice failed */
/* Base of the diagnostic codes for a refused pending-manifest write; the
 * IAP result code is added to it. */
#define BOOTLOADER_IAP_STEP_ERASE_INVALIDATE_BASE 20u
/* Bench probe: 40 + page_index * 4 + step. */
#define BOOTLOADER_IAP_STEP_ERASE_PROBE_BASE 40u

/* Readback block used for CRC and erase verification.  Small enough for the
 * 8051 data/edata budget, large enough to keep the call count bounded. */
#define BOOTLOADER_IAP_READ_BLOCK_BYTES     32u

/*
 * ERASE progress on the wire, and why it shares the ACK's series byte.
 *
 * A whole-window erase is 83 page commands, so the loader runs it one page per
 * poll and answers after each page instead of going silent until the last one.
 * The maintenance ACK's existing `series` byte carries that progress; no new
 * TYPE and no new status code exists for it.  The two meanings never collide
 * because they are separated by `status`:
 *
 *   status ACCEPTED, series 1..BOOTLOADER_IAP_APP_PAGES
 *       pages erased so far since this ERASE began; the window is not yet
 *       fully erased and the next poll erases the next page.
 *   status ACCEPTED, series 0
 *       terminal: every page of the window was erased and read back.
 *   status MAINT_ERR_IO, series BOOTLOADER_IAP_STEP_*
 *       terminal: the page named by the step code failed; the session is
 *       locked down and no further page is erased.
 *
 * Counting pages (rather than naming the next page) keeps "0" free for the
 * terminal ACK, which is what the flight controller's ERASE matcher keys on.
 * The counter is 8 bits because the window is 83 pages; the value is written
 * through BOOTLOADER_IAP_ERASE_SERIES().
 */
#define BOOTLOADER_IAP_APP_PAGES             \
    ((uint16_t)((ESCUPDATE_APP_LIMIT - ESCUPDATE_APP_ORIGIN) \
                / BOOTLOADER_IAP_PAGE_BYTES))
#define BOOTLOADER_IAP_ERASE_SERIES(pages_done)  ((uint8_t)((pages_done) & 0xFFu))

typedef enum bootloader_iap_result {
    BOOTLOADER_IAP_OK = 0,
    BOOTLOADER_IAP_ERR_ARGUMENT,   /* null pointer or missing backend callback */
    BOOTLOADER_IAP_ERR_RANGE,      /* outside the flash, zero length or overflow */
    BOOTLOADER_IAP_ERR_ALIGN,      /* page address is not 512-byte aligned */
    BOOTLOADER_IAP_ERR_PROTECTED,  /* loader, manifest page or protected tail */
    BOOTLOADER_IAP_ERR_NOT_ARMED,  /* no confirmed invalidation since init */
    BOOTLOADER_IAP_ERR_MANIFEST,   /* pending record missing, torn or mismatched */
    BOOTLOADER_IAP_ERR_IO,         /* backend erase/program command failed */
    BOOTLOADER_IAP_ERR_READBACK,   /* readback failed or did not match */
    BOOTLOADER_IAP_ERR_CRC         /* full-image readback CRC does not match */
} bootloader_iap_result_t;

/*
 * Physical flash backend.
 *
 * erase_page and program return BOOTLOADER_IAP_STEP_OK (0) only when the
 * command completed; every other value is the failure step code above.  A
 * program callback that stops early must return a nonzero step code; the
 * caller treats that as a failed command and still reads back, so a durable
 * prefix cannot be mistaken for a complete write.  read keeps the original
 * 1/0 completion convention because it has no step code.  The callbacks
 * perform no address policy of their own: the sequencing module checks every
 * request first, and the backend is expected to refuse anything outside the
 * flash.
 *
 * Every member is declared with ESCUPDATE_C251_REENTRANT because this module
 * calls it indirectly with arguments that do not fit in the C251 argument
 * registers.  Any implementation assigned here must spell the same macro.
 */
typedef struct bootloader_iap_flash {
    void *context;
    uint8_t (*erase_page)(void *context, uint32_t page_address)
        ESCUPDATE_C251_REENTRANT;
    uint8_t (*program)(void *context, uint32_t address,
                       const uint8_t *bytes, uint16_t length)
        ESCUPDATE_C251_REENTRANT;
    uint8_t (*read)(void *context, uint32_t address,
                    uint8_t *bytes, uint16_t length)
        ESCUPDATE_C251_REENTRANT;
} bootloader_iap_flash_t;

/*
 * Optional watchdog hook, called by a backend immediately before each flash
 * command it issues.  One program command blocks the core for milliseconds and
 * a data chunk is long enough to outlast the counter the previous image left
 * running; the reset then arrives while the flight controller is already
 * waiting on the answer.  NULL everywhere except the C251 target, so the host
 * fixtures exercise the same code with the hook absent.
 */
extern void (*bootloader_iap_watchdog_feed)(void);

typedef struct bootloader_iap {
    const bootloader_iap_flash_t *flash;
    /* Set only by a successful manifest invalidation readback; cleared by
     * init, by every invalidation attempt and by every commit attempt. */
    uint8_t armed;
    /* Staged whole-window erase: the next application page to erase and
     * whether one is in progress.  Both are cleared by any failure, so a
     * half-erased window is never resumed by a later request. */
    uint8_t erasing;
    uint32_t erase_page;
} bootloader_iap_t;

/* ---- Pure address policy (no backend access) ---- */

/*
 * 1 only for a nonzero length whose whole range is inside
 * [0x00FF0000, 0x01000000).  The sum is computed in 32 bits, so a wrapped
 * request is refused instead of truncated to 24 bits.
 */
uint8_t bootloader_iap_flash_range_ok(uint32_t address, uint32_t length);

/*
 * 1 only for a range wholly inside [ESCUPDATE_APP_ORIGIN, ESCUPDATE_APP_LIMIT).
 * The length may be a complete image; zero length and a crossing of either
 * boundary are refused.
 */
uint8_t bootloader_iap_app_range_ok(uint32_t address, uint32_t length);

/* 1 only for 1..BOOTLOADER_IAP_MAX_CHUNK_BYTES inside the application window. */
uint8_t bootloader_iap_app_write_ok(uint32_t address, uint16_t length);

/*
 * 1 only for a 512-byte aligned page wholly inside the application window.
 * The manifest page, protected tail and loader window are refused, and a page
 * that would cross ESCUPDATE_APP_LIMIT is refused.
 */
uint8_t bootloader_iap_app_erase_page_ok(uint32_t page_address);

/* 1 only for the exact 24-byte manifest record start. */
uint8_t bootloader_iap_manifest_record_ok(uint32_t address, uint16_t length);

/* 1 only for the manifest page origin; no other page may be erased for it. */
uint8_t bootloader_iap_manifest_page_ok(uint32_t page_address);

/* ---- Sequencing ---- */

/* Store the backend and clear the invalidation latch. */
void bootloader_iap_init(bootloader_iap_t *iap,
                         const bootloader_iap_flash_t *flash);

/* 1 only after a confirmed invalidation readback. */
uint8_t bootloader_iap_armed(const bootloader_iap_t *iap);

/* Last BOOTLOADER_IAP_STEP_* failure code.  Written only by the sequencing
 * module and read by the loader runtime for the ERASE ACK's series byte: it is
 * what a refused (status MAINT_ERR_IO) ERASE answer carries, while an ACCEPTED
 * answer carries the progress count above.  The loader window is full, so this
 * is one shared byte instead of an accessor call. */
extern uint8_t bootloader_iap_last_flash_error;

/*
 * Invalidate: erase the manifest page, program the pending record, read it
 * back and require the exact pending bytes.  The record must not decode as
 * committed.  OK is the only result that arms application erase/program; the
 * latch is revoked at entry, so every failure leaves the module unarmed.
 */
bootloader_iap_result_t bootloader_iap_manifest_invalidate(
    bootloader_iap_t *iap, const escupdate_manifest_t *pending);

/*
 * Erase every application page in ascending order, reading each page back and
 * requiring 0xFF before continuing.  Requires the invalidation latch.  Stops
 * at the first failed erase or readback and revokes the latch: a partially
 * erased window must not be written until a new invalidation is confirmed.
 * A request refused by the address policy did not reach the flash and leaves
 * the latch unchanged.
 *
 * This is the blocking form, kept for callers that do not need progress; it is
 * exactly begin() followed by step() until *more is 0.
 */
bootloader_iap_result_t bootloader_iap_erase_app(bootloader_iap_t *iap);

/*
 * Staged form of the same erase.  begin() only sets the cursor to the first
 * application page and touches no flash, so the caller can report progress
 * between pages; it requires the invalidation latch and clears the cursor of
 * any earlier attempt (a stale cursor must never be resumed).
 *
 * step() erases the single page under the cursor, reads it back and requires
 * 0xFF, then advances.  *more is 1 while at least one page is still to be
 * erased.  A failed erase or readback clears `erasing` and revokes the latch
 * exactly like the blocking form, so no further page is erased.
 */
bootloader_iap_result_t bootloader_iap_erase_app_begin(bootloader_iap_t *iap);
bootloader_iap_result_t bootloader_iap_erase_app_step(bootloader_iap_t *iap,
                                                      uint8_t *more);

/* Pages already erased by the staged erase in progress: 0 before the first
 * page and BOOTLOADER_IAP_APP_PAGES once the window is complete.  This is the
 * value the ERASE ACK's series byte carries (see above). */
uint16_t bootloader_iap_erase_pages_done(const bootloader_iap_t *iap);

/*
 * Program exactly `length` application bytes and read them back.  Requires the
 * invalidation latch.  OK means the same bytes were read back; a failed
 * command, a durable prefix or any mismatching byte is an error and revokes
 * the latch.  A request refused by the address policy did not reach the flash
 * and leaves the latch unchanged.
 */
bootloader_iap_result_t bootloader_iap_write_chunk(bootloader_iap_t *iap,
                                                   uint32_t address,
                                                   const uint8_t *bytes,
                                                   uint16_t length);

/*
 * Read `length` bytes at `address`, compute CRC32/ISO-HDLC over exactly that
 * range and write the value to *crc32.  The range must be inside the
 * application window.  On any error *crc32 is untouched.  A successful read
 * whose CRC happens to be zero returns OK; zero is not a failure sentinel.
 */
bootloader_iap_result_t bootloader_iap_read_crc(bootloader_iap_t *iap,
                                                uint32_t address,
                                                uint16_t length,
                                                uint32_t *crc32);

/*
 * Commit last: require the pending record on flash to match `manifest`, check
 * the image identity record at APP_ORIGIN + 0x200, the reset target and the
 * manifest declaration, verify the complete declared image by readback CRC,
 * program only the two commit bytes, then read back and decode the full
 * record.  The latch is revoked at entry and is never restored here.
 */
bootloader_iap_result_t bootloader_iap_manifest_commit(
    bootloader_iap_t *iap, const escupdate_manifest_t *manifest);

/* Read and decode the 24-byte record.  Pending or torn bytes are refused. */
bootloader_iap_result_t bootloader_iap_manifest_valid(
    bootloader_iap_t *iap, escupdate_manifest_t *manifest);

/*
 * Boot decision, independent of any live session: 1 only when the record
 * decodes as committed, the identity record and reset target agree with the
 * declared image and a full declared-image readback CRC matches.  Any read
 * failure, pending/torn record, identity mismatch or CRC mismatch returns 0
 * and the caller must stay in the loader.  When `manifest` is non-null it
 * receives the decoded committed record on success.
 */
uint8_t bootloader_iap_boot_check(bootloader_iap_t *iap,
                                  escupdate_manifest_t *manifest);

#endif /* BOOTLOADER_IAP_H */

#ifndef ESCUPDATE_BENCH_SKIP_COMMIT_WRITE
#define ESCUPDATE_BENCH_SKIP_COMMIT_WRITE 0
#endif
