/*
 * bootloader_runtime.h
 *
 * The C251 loader's main-loop engine, written so the strict host tests compile
 * it unchanged.
 *
 * It is the one place where the separately tested pieces are connected:
 *
 *   escbus_feed() + escupdate_maint_adapter_handle()   bytes -> typed gate
 *   escupdate_maint gate                               session + durability
 *   bootloader_iap                                    manifest + flash policy
 *   boot_window                                       startup deadline decision
 *   bootloader_handoff_mailbox                        warm entry after a reset
 *
 * Every hardware action is injected through bootloader_runtime_io_t, so this
 * file contains no register access, no UART, no delay and no jump.  The C251
 * target supplies the real callbacks in bootloader_target_main.c; the host
 * tests supply a RAM flash fixture, a frame sink and a hand-off counter.
 *
 * Durable callbacks, and why they are not optional:
 *
 *   erase_app        derives the next manifest generation (committed + 1, or 1
 *                    when there is no valid committed record), invalidates the
 *                    manifest, then erases every 512-byte page of
 *                    [ESCUPDATE_APP_ORIGIN, ESCUPDATE_APP_LIMIT).  DURABLE only
 *                    when the invalidation readback and the whole erase
 *                    succeeded.
 *   write_chunk      bootloader_iap_write_chunk(): program plus same-byte
 *                    readback.
 *   verify_app       bootloader_iap_read_crc(): CRC32 over the complete
 *                    declared image, read status reported separately from the
 *                    CRC value.
 *   commit_manifest  bootloader_iap_manifest_commit(): pending-record match,
 *                    image identity record, reset target, whole-image CRC, then
 *                    the two commit bytes and a full decode of the readback.
 *   confirm_run      bootloader_iap_boot_check(): the committed record and the
 *                    complete image are re-read and re-verified.  Only then is
 *                    the run marked pending.
 *   safe_outputs     the injected bootloader_runtime_io_t callback, which must
 *                    confirm zero/disarmed outputs itself.
 *
 * Hand-off ordering, which is the whole point of `run_pending`:
 *
 *   A COMMITTED answer to RUN is transmitted first and the transfer happens
 *   afterwards.  If the transmit fails, the transfer does not happen: the
 *   flight controller must learn that the run was accepted before the loader
 *   stops answering, otherwise a lost ACK is indistinguishable from a rejected
 *   request.
 *
 * Warm entry, and why it is not a shortcut:
 *
 *   bootloader_runtime_init() may be given a mailbox decoded from the previous
 *   power cycle.  When its node, UID and nonzero nonce match this device, the
 *   runtime replays the LOCK and ENTER that the previous cycle accepted through
 *   the ordinary adapter, holds the boot window, and transmits the
 *   MAINT_ACK(ENTER, ACCEPTED, token) the flight controller is still waiting
 *   for, echoing the original request SEQ.  Nothing else is inherited: the new
 *   cycle still has to ERASE, DATA, VERIFY and RUN, and the manifest is read
 *   from flash again.
 *
 * Active-session timeout:
 *
 *   Once a maintenance session holds the loader, an idle period of
 *   BOOTLOADER_MAINT_TIMEOUT_US aborts the session through
 *   escupdate_maint_adapter_timeout() and the loader stays in loader mode.  The
 *   loader never decides to boot an application from a timeout.
 */

#ifndef BOOTLOADER_RUNTIME_H
#define BOOTLOADER_RUNTIME_H

#include "boot_window.h"
#include "bootloader_handoff.h"
#include "bootloader_iap.h"
#include "escbus.h"
#include "escupdate_maint.h"
#include "escupdate_maint_adapter.h"

/*
 * Idle limit of an active maintenance session.  Distinct from
 * BOOT_WINDOW_TIMEOUT_US, which only bounds the startup decision.  Kept below
 * 2^31 microseconds so the unsigned elapsed comparison is unambiguous.
 */
#define BOOTLOADER_MAINT_TIMEOUT_US     30000000ul

/*
 * Injected hardware boundary.  `context` is passed to confirm_outputs_safe,
 * tx_frame and handoff_app unchanged; `flash` is handed to bootloader_iap.
 *
 * confirm_outputs_safe must return 1 only after it forced and read back a
 * zero/disarmed output state.  tx_frame must return 1 only when the whole frame
 * left the device.  handoff_app must not return; if it does, the runtime treats
 * the hand-off as spent and never calls it again.
 *
 * All three are indirect calls with arguments that do not fit in the C251
 * argument registers, so each member and its implementation must spell
 * ESCUPDATE_C251_REENTRANT.
 */
typedef struct bootloader_runtime_io {
    void *context;
    const bootloader_iap_flash_t *flash;
    uint8_t (*confirm_outputs_safe)(void *context) ESCUPDATE_C251_REENTRANT;
    uint8_t (*tx_frame)(void *context, const uint8_t *bytes, uint8_t length)
        ESCUPDATE_C251_REENTRANT;
    void (*handoff_app)(void *context) ESCUPDATE_C251_REENTRANT;
} bootloader_runtime_io_t;

typedef struct bootloader_runtime {
    bootloader_iap_t iap;
    boot_window_t window;
    escbus_rx_t rx;
    escupdate_maint_ops_t ops;
    const bootloader_runtime_io_t *io;

    uint8_t local_uid[7];
    uint8_t local_node;

    uint8_t maintenance;   /* a maintenance session holds the loader */
    uint8_t run_pending;   /* RUN verified; transfer after the ACK is sent */
    uint8_t handoff_done;  /* handoff_app() has been entered or requested */
    uint8_t warm_entry;    /* this cycle resumed a mailbox handshake */
    uint8_t reply_len;     /* encoded MAINT_ACK length, 0 when nothing pending */

    uint16_t generation;   /* manifest generation of the pending update */
    uint32_t last_activity_us;

    /* One encoded MAINT_ACK frame.  Held in the runtime rather than on the
     * stack because the 8051 stack budget is small and this is one frame. */
    uint8_t reply[ESCBUS_MAX_FRAME];
} bootloader_runtime_t;

/*
 * Bring the engine up at now_us.
 *
 * `io` must be non-null and provide `flash`; a null runtime, io or flash leaves
 * the engine unusable and every later call fails closed.  `warm_entry` may be
 * null.  The startup window opens at now_us, so the caller passes 0 for the
 * first cycle and is responsible for the monotonic 32-bit microsecond clock
 * afterwards.
 */
void bootloader_runtime_init(bootloader_runtime_t *runtime, uint8_t local_node,
                            const uint8_t local_uid[7], uint32_t now_us,
                            const bootloader_runtime_io_t *io,
                            const bootloader_handoff_mailbox_t *warm_entry);

/*
 * Feed one received byte at now_us.
 *
 * Returns 1 when exactly one MAINT_ACK frame was handed to io->tx_frame and the
 * transport accepted it, 0 otherwise.  A frame for another node, a broadcast, a
 * malformed MAINT payload, an own-echo frame (src == local node, which
 * escbus_feed already drops) and any byte that does not complete a frame all
 * return 0 without a reply.
 *
 * The transfer to the application happens inside this call, after the COMMITTED
 * RUN acknowledgement has been transmitted.
 */
uint8_t bootloader_runtime_feed_byte(bootloader_runtime_t *runtime,
                                    uint8_t byte, uint32_t now_us);

/*
 * Scheduled poll.  Call on every main-loop pass, including passes with no
 * received byte and an idle-high bus: that scheduled call is what expires the
 * startup window.  Returns the window state, which is also the loader's
 * decision state.
 *
 * A BOOT_APP decision with no maintenance session active invokes
 * io->handoff_app() exactly once.  An active maintenance session that has been
 * idle for BOOTLOADER_MAINT_TIMEOUT_US is aborted and the loader stays in
 * loader mode.
 */
boot_window_state_t bootloader_runtime_poll(bootloader_runtime_t *runtime,
                                            uint32_t now_us);

#endif /* BOOTLOADER_RUNTIME_H */
