/*
 * boot_window.h
 *
 * Pure C90 startup-window policy for the AI8051U bootloader.
 *
 * The loader opens one bounded window after reset.  During that window only an
 * ENTER that the real Task 2 typed session API accepts may hold the loader for
 * maintenance.  When the deadline is reached without such an accepted ENTER,
 * the policy makes exactly one boot decision from a fresh committed-manifest
 * read and a complete declared-image CRC readback.
 *
 * The ESC Bus field-update path is retired, so in the deployed firmware this
 * window is no longer a maintenance rendezvous: it is only the boot-shim delay
 * before that one decision.  A node with no valid committed manifest stays in
 * the loader instead of booting.
 *
 * This module contains no UART, byte parser, wire command ID, IAP register
 * access, reset, motor or hardware policy:
 *
 *   - The caller/transport hands over already decoded escupdate_message_t
 *     values.  HELLO is a transport identity query and never reaches this
 *     typed layer; a HELLO, a LOCK alone, incomplete/invalid input or a
 *     message for another Node/UID cannot hold the loader.  While WAITING,
 *     only LOCK and ENTER are forwarded to the Task 2 session; any other
 *     kind is ignored so it cannot establish a lock indirectly.
 *   - A read callback supplies manifest and image bytes.  This module never
 *     includes or calls the host IAP model.
 *   - No active-session timeout, link-loss recovery or maintenance exit is
 *     implemented here.  Accepting ENTER ends this window; Task 4/5 own the
 *     active-session timeout and recovery, which must keep outputs safe and
 *     must not re-enter this policy or infer an app-boot decision.
 *   - No state is persistent.  Every reset starts WAITING with an UNLOCKED
 *     Task 2 session; a hold is RAM-only and is not inferred after reset.
 *   - No token is generated.  The caller supplies the random nonzero token
 *     for ENTER, exactly as the Task 2 API requires.
 *   - No delay, sleep or polling loop exists.  The only loop is the bounded,
 *     sequential image-read loop of one boot decision.
 *
 * Clock contract:
 *   now_us is a free-running monotonic 32-bit microsecond counter owned by the
 *   caller.  Elapsed time uses unsigned subtraction, so one counter rollover
 *   is harmless.  Call boot_window_poll() from the main loop on every pass --
 *   including passes with no RX byte and an idle-high bus -- using a fresh
 *   clock.  That scheduled poll is what expires the window; there is no timer
 *   interrupt inside this module.  Deadline resolution is therefore one caller
 *   step.  BOOT_WINDOW_TIMEOUT_US must stay below 2^31 microseconds so the
 *   unsigned difference is unambiguous.
 *
 * Caller/transport responsibilities (provided later, not by this module):
 *   - Decode received bytes into escupdate_message_t values and deliver the
 *     externally produced LOCK and the ENTER to boot_window_accept_message().
 *     HELLO handling, address filtering and the six-node maintenance-lock
 *     barrier remain transport/FC responsibilities.
 *   - Generate the random nonzero ENTER token; this module stores it through
 *     the Task 2 API but never creates one.
 *   - Implement the read callback over the product IAP read path and keep the
 *     requested block at or below BOOT_WINDOW_MAX_READ_BYTES.
 *   - After HELD, use the embedded session for active maintenance and own the
 *     active-session timeout, link-loss recovery and maintenance exit.  That
 *     timeout is distinct from this initial boot deadline and must not call
 *     boot_window_poll() again or infer a boot decision.
 *   - On BOOT_APP jump to the verified app; on BOOT_LOADER remain in the
 *     loader.  Both outcomes are latched until reset.
 *
 * Lock precondition:
 *   ENTER is accepted only in the Task 2 LOCKED state.  This policy never
 *   locks the session itself: an external LOCK message produced by the FC
 *   maintenance-lock sequence must be delivered first.  A rejected ENTER
 *   leaves both the session and the deadline unchanged, so a later valid
 *   ENTER can still hold the loader before expiry.
 *
 * ENTER adapter boundary:
 *   There is deliberately no trusted "ENTER accepted" boolean.  Typed messages
 *   go directly to escupdate_session_accept() on the embedded real Task 2
 *   session, so Node, UID, nonzero nonce, nonzero issued token and state rules
 *   are enforced by that API and are tested against the same code.
 *
 * Boot decision:
 *   At expiry the policy reads the fixed 24-byte manifest from
 *   BOOT_WINDOW_MANIFEST_ADDRESS, decodes it with escupdate_manifest_decode(),
 *   reads the 16-byte identity record at APP_ORIGIN + 0x200 and the reset LJMP
 *   at APP_ORIGIN, requires both to agree with the declared image, and then
 *   computes CRC32/ISO-HDLC over exactly the declared image length using
 *   escupdate_crc32_update().  Read completion is reported separately from
 *   CRC value: a successful read of bytes whose CRC is zero is valid.  Missing,
 *   torn, pending or invalid manifest, any failed/partial read, or a CRC
 *   mismatch latches BOOT_WINDOW_BOOT_LOADER.  The decision is one-shot; later
 *   input and later polls cannot reverse it.
 */

#ifndef BOOT_WINDOW_H
#define BOOT_WINDOW_H

#include "escupdate_protocol.h"

/* Monotonic caller clock in microseconds. */
typedef uint32_t boot_window_us_t;

/*
 * Boot-shim delay before the one-shot boot decision.  This is a host-testable
 * policy constant, not a hardware timing validation.  It is distinct from any
 * active-session timeout.
 *
 * The field-update path that needed a long window -- a ground station
 * connecting and opening a maintenance session -- is retired, so the delay is
 * now only the boot shim's pause before it hands control to a committed
 * application.  Two seconds covers the manifest and image readback of the
 * decision with margin.  Keep the value below 2^31 microseconds so the
 * unsigned elapsed comparison stays unambiguous.
 */
#define BOOT_WINDOW_TIMEOUT_US 2000000ul

/* Manifest page origin from the approved memory map (Task 2 app limit). */
#define BOOT_WINDOW_MANIFEST_ADDRESS ESCUPDATE_APP_LIMIT

/* Upper bound on one manifest or image read request from this policy. */
#define BOOT_WINDOW_MAX_READ_BYTES  32u

/*
 * Reads exactly `length` bytes at `address` into `destination`.
 *
 * Return BOOT_WINDOW_READ_OK only when all requested bytes were obtained.
 * Return BOOT_WINDOW_READ_FAILED for an unavailable, failed or partial read;
 * the policy then discards the buffer.  The result reports transfer
 * completion only -- byte values (including zero) never signal failure.
 */
typedef enum boot_window_read_result {
    BOOT_WINDOW_READ_FAILED = 0,
    BOOT_WINDOW_READ_OK = 1
} boot_window_read_result_t;

typedef boot_window_read_result_t (*boot_window_read_fn)(
    void *context, uint32_t address, uint8_t *destination, uint16_t length)
    ESCUPDATE_C251_REENTRANT;

typedef enum boot_window_state {
    BOOT_WINDOW_WAITING = 0,   /* window open, no accepted ENTER yet */
    BOOT_WINDOW_HELD,          /* ENTER accepted; loader stays for maintenance */
    BOOT_WINDOW_BOOT_APP,      /* expiry latched: committed image verified */
    BOOT_WINDOW_BOOT_LOADER    /* expiry latched: stay in loader */
} boot_window_state_t;

typedef struct boot_window {
    escupdate_session_t session;
    boot_window_us_t start_us;
    boot_window_state_t state;
    boot_window_read_fn read;
    void *read_context;
} boot_window_t;

/*
 * Open a fresh window at now_us.  The Task 2 session starts UNLOCKED, so the
 * first message that can precede ENTER is an externally supplied LOCK.
 * read/read_context may be null; a null reader always yields the loader.
 */
void boot_window_init(boot_window_t *window,
                      const uint8_t local_uid[7],
                      uint8_t local_node,
                      boot_window_us_t now_us,
                      boot_window_read_fn read,
                      void *read_context);

/*
 * Scheduled timeout evaluation.  Call on every main-loop pass even when no
 * byte arrived.  Before the deadline it returns WAITING; at or after the
 * deadline it evaluates the one-shot boot decision once and returns
 * BOOT_WINDOW_BOOT_APP or BOOT_WINDOW_BOOT_LOADER.  A held window is never
 * timed out by this function.
 */
boot_window_state_t boot_window_poll(boot_window_t *window,
                                     boot_window_us_t now_us);

/*
 * Apply one typed Task 2 message at now_us.
 *
 * Timeout evaluation happens first and takes precedence over the message: at
 * or after the deadline a valid ENTER loses to the latched decision.  While
 * WAITING, LOCK and ENTER are forwarded to escupdate_session_accept() so the
 * external LOCK can establish the Task 2 lock precondition; any other kind is
 * ignored and cannot change the session.  Only an accepted ENTER changes the
 * window to HELD.  A rejected message changes neither the window deadline nor
 * the Task 2 state.  While HELD or decided, the message is ignored; the
 * caller then owns the active session.
 */
boot_window_state_t boot_window_accept_message(boot_window_t *window,
                                               const escupdate_message_t *msg,
                                               uint16_t issued_token,
                                               boot_window_us_t now_us);

#endif /* BOOT_WINDOW_H */
