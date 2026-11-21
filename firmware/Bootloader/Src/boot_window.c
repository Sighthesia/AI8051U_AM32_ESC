/*
 * boot_window.c
 *
 * Startup-window policy.  See boot_window.h for the clock, lock and adapter
 * contracts.  This file performs no I/O and touches no CPU register; the
 * caller injects the page read operations and the monotonic clock.
 */

#include "boot_window.h"

/*
 * One boot decision.  Fresh manifest bytes are decoded with the Task 2
 * decoder and the declared image is read in bounded sequential blocks with
 * the Task 2 CRC.  Zero is an ordinary CRC value because read status is
 * reported separately by the callback.
 */
static boot_window_state_t boot_window_decide(boot_window_t *window)
{
    uint8_t raw[ESCUPDATE_MANIFEST_LEN];
    uint8_t record[ESCUPDATE_IDENTITY_LEN];
    uint8_t reset[3];
    escupdate_manifest_t manifest;
    uint8_t block[BOOT_WINDOW_MAX_READ_BYTES];
    uint32_t crc;
    uint32_t offset;
    uint32_t remaining;
    uint16_t chunk;

    if (window->read == 0) {
        return BOOT_WINDOW_BOOT_LOADER;
    }
    if (window->read(window->read_context, BOOT_WINDOW_MANIFEST_ADDRESS,
                     raw, ESCUPDATE_MANIFEST_LEN)
        != BOOT_WINDOW_READ_OK) {
        return BOOT_WINDOW_BOOT_LOADER;
    }
    if (escupdate_manifest_decode(raw, ESCUPDATE_MANIFEST_LEN, &manifest)
        != ESCUPDATE_OK) {
        return BOOT_WINDOW_BOOT_LOADER;
    }

    /* Identity record and reset target are image bytes, read fresh from
     * flash.  They are not inferred from the manifest or the sender. */
    if (window->read(window->read_context,
                     manifest.target_origin + ESCUPDATE_IDENTITY_OFFSET,
                     record, ESCUPDATE_IDENTITY_LEN)
        != BOOT_WINDOW_READ_OK) {
        return BOOT_WINDOW_BOOT_LOADER;
    }
    if (window->read(window->read_context, manifest.target_origin,
                     reset, 3u) != BOOT_WINDOW_READ_OK) {
        return BOOT_WINDOW_BOOT_LOADER;
    }
    if (escupdate_image_check(&manifest, record, reset) != ESCUPDATE_OK) {
        return BOOT_WINDOW_BOOT_LOADER;
    }

    crc = ESCUPDATE_CRC32_INIT;
    offset = 0ul;
    while (offset < (uint32_t)manifest.image_length) {
        remaining = (uint32_t)manifest.image_length - offset;
        if (remaining > (uint32_t)BOOT_WINDOW_MAX_READ_BYTES) {
            chunk = (uint16_t)BOOT_WINDOW_MAX_READ_BYTES;
        } else {
            chunk = (uint16_t)remaining;
        }
        if (window->read(window->read_context,
                         ESCUPDATE_APP_ORIGIN + offset,
                         block, chunk) != BOOT_WINDOW_READ_OK) {
            return BOOT_WINDOW_BOOT_LOADER;
        }
        crc = escupdate_crc32_update(crc, block, chunk);
        offset += (uint32_t)chunk;
    }

    crc ^= ESCUPDATE_CRC32_XOROUT;
    if (crc != manifest.crc32) {
        return BOOT_WINDOW_BOOT_LOADER;
    }
    return BOOT_WINDOW_BOOT_APP;
}

static uint8_t boot_window_expired(const boot_window_t *window,
                                   boot_window_us_t now_us)
{
    boot_window_us_t elapsed;

    elapsed = (boot_window_us_t)(now_us - window->start_us);
    if (elapsed >= (boot_window_us_t)BOOT_WINDOW_TIMEOUT_US) {
        return 1u;
    }
    return 0u;
}

void boot_window_init(boot_window_t *window,
                      const uint8_t local_uid[7],
                      uint8_t local_node,
                      boot_window_us_t now_us,
                      boot_window_read_fn read,
                      void *read_context)
{
    escupdate_session_init(&window->session, local_uid, local_node);
    window->start_us = now_us;
    window->state = BOOT_WINDOW_WAITING;
    window->read = read;
    window->read_context = read_context;
}

boot_window_state_t boot_window_poll(boot_window_t *window,
                                     boot_window_us_t now_us)
{
    if (window->state != BOOT_WINDOW_WAITING) {
        return window->state;
    }
    if (boot_window_expired(window, now_us) == 0u) {
        return BOOT_WINDOW_WAITING;
    }

    window->state = boot_window_decide(window);
    return window->state;
}

boot_window_state_t boot_window_accept_message(boot_window_t *window,
                                               const escupdate_message_t *msg,
                                               uint16_t issued_token,
                                               boot_window_us_t now_us)
{
    escupdate_action_t action;

    /* The deadline has precedence over any candidate input, including ENTER. */
    (void)boot_window_poll(window, now_us);
    if (window->state != BOOT_WINDOW_WAITING) {
        return window->state;
    }
    if (msg == 0) {
        return BOOT_WINDOW_WAITING;
    }
    /* The startup window has no other operation; forwarding e.g. ABORT would
     * let an unrelated command establish the Task 2 LOCKED state indirectly. */
    if (msg->kind != ESCUPDATE_KIND_LOCK
        && msg->kind != ESCUPDATE_KIND_ENTER) {
        return BOOT_WINDOW_WAITING;
    }

    if (escupdate_session_accept(&window->session, msg, issued_token, &action)
        != ESCUPDATE_OK) {
        return BOOT_WINDOW_WAITING;
    }
    if (action == ESCUPDATE_ACTION_ENTERED) {
        window->state = BOOT_WINDOW_HELD;
    }
    return window->state;
}
