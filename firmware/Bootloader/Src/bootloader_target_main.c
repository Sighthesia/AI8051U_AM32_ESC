/*
 * bootloader_target_main.c
 *
 * The C251 loader's reset entry point.
 *
 * Order, and why each step is where it is:
 *
 *   1. bootloader_hw_safe_outputs() first, before the clock, the UART or any
 *      flash access.  Whatever the previous cycle left in the PWM/port
 *      registers, the six gate signals and DRV_ENABLE are non-driving before
 *      the loader does anything that could take time.
 *   1a. bootloader_hw_watchdog_feed(): the application may have left the
 *      watchdog running with a ~315 ms budget and reset into this loader with
 *      almost none of it left.  One maintenance session outlives that budget,
 *      and a reset inside one drops the mailbox-backed handshake.
 *   1b. bootloader_hw_led_set(0): the identification LED is loader-owned and
 *      starts off, so a stale "on" from the previous cycle cannot be read as a
 *      node that has been identified.
 *   2. bootloader_clock_init() + bootloader_timer_start(): the 1 us TMR0 tick.
 *      A failed trim or a failed timer start parks the loader with the outputs
 *      safe -- a loader without a time source cannot evaluate a deadline, so it
 *      must not decide to boot.
 *   3. bootloader_hw_read_uid() then bootloader_hw_uart_init(): identity
 *      before transport, so no frame is ever answered with a placeholder UID.
 *   4. bootloader_handoff_mailbox_take(): consume the warm-hand-off mailbox
 *      once.  This is a hint from the previous reset, never an authorisation.
 *   5. esc_node_config_load(): this node's address from the identity page at
 *      0x00FFFA00.  There is no compile-time BOOTLOADER_NODE_ID any more: one
 *      universal image serves every node, and a blank record means "unassigned",
 *      which keeps the loader in loader mode until PROV_ASSIGN writes one.
 *   6. bootloader_runtime_init(): the engine, with the real C251 IAP backend and
 *      the real hardware callbacks.
 *   7. the main loop: TMR0 -> now_us, bootloader_runtime_poll() every pass
 *      (that scheduled call is what expires the startup window and drives the
 *      slot-delayed PROV_ANNOUNCE and the identification blink), then one
 *      polled UART1 byte if there is one.  Every pass feeds the watchdog, and
 *      so does every injected flash call, because one application erase is one
 *      flash command per 512-byte page and one session is hundreds of them.
 *
 * Where the mailbox is written (the half that is not in this image):
 *
 *   The loader only consumes the warm-hand-off mailbox.  The writer runs in the
 *   BootApp image: firmware/Src/escbus_app.c calls
 *   bootloader_handoff_mailbox_write() after an accepted ENTER and then
 *   bootloader_soft_reset(), under ESC_BUS_BOOTAPP_MAINT (the profile
 *   build_release_images.py builds).  That is why step 4 above can find an
 *   entry at all: the BootApp answered ENTER, armed the mailbox and reset into
 *   this loader, and the replay here re-sends the ENTER acknowledgement the
 *   flight controller is still waiting for.  Neither half is optional -- a
 *   loader that ignored the record would turn every BootApp->loader reset into
 *   a lost handshake.
 *
 * What is deliberately NOT wired here yet:
 *
 *   - Nothing in THIS image calls bootloader_handoff_mailbox_write() or
 *     bootloader_soft_reset().  The loader either transfers to a verified
 *     application or stays in the loader; it does not reset itself.
 *   - The R2 trampoline table (bootloader_vectors.a51) is not referenced from
 *     here.  It is placed by the linker at the fixed hardware slots and is only
 *     reachable once the application runs with interrupts enabled; the loader
 *     itself keeps EA clear and takes no interrupt.
 */

#include "mcu.h"
#include "bootloader_handoff.h"
#include "bootloader_hw_c251.h"
#include "bootloader_iap_c251.h"
#include "bootloader_runtime.h"
#include "escupdate_maint.h"
#include "esc_node_config.h"

/* 1 us TMR0 accumulator, shared by the main loop and the frame transmitter. */
static bootloader_timer_t bootloaderTargetTimer;

/*
 * The engine is EDATA, not XDATA and not the default space.
 *
 *   - The default space is DATA (0x00..0x7F, 128 bytes) and C251 refuses the
 *     ~190-byte object with C172 "segment too big".
 *   - XDATA is a different memory space, and every bootloader_runtime_*
 *     parameter is a default-model pointer; C251 reports an xdata object handed
 *     to one as C150 ('xdata' pointer converted to 'edata' pointer), which is a
 *     real pointer-width conversion rather than a cosmetic warning.
 *
 * EDATA (0x00..0x7FF on this part) matches the default pointer space and has
 * room.  Its cost is part of what the merged loader measurement has to show
 * before any application origin is chosen.
 */
static bootloader_runtime_t edata bootloaderTargetRuntime;

/*
 * Terminal safe state.  Reached when the loader cannot obtain a time source or
 * cannot read it coherently: it keeps re-forcing the non-driving output state
 * and never makes a boot decision.
 */
static void bootloader_target_park(void)
{
    for (;;) {
        bootloader_hw_safe_outputs();
    }
}

/* ---- Injected hardware callbacks ---- */

static uint8_t bootloader_target_confirm_outputs_safe(void *context)
    ESCUPDATE_C251_REENTRANT
{
    (void)context;
    bootloader_hw_safe_outputs();
    return (uint8_t)(P35 == 0 && (P0 & (uint8_t)BOOTLOADER_HW_MOSFET_MASK) == 0u);
}

static uint8_t bootloader_target_tx_frame(void *context, const uint8_t *bytes,
                                          uint8_t length)
    ESCUPDATE_C251_REENTRANT
{
    (void)context;
    return bootloader_hw_uart_send_frame(bytes, length,
                                         &bootloaderTargetTimer);
}

static void bootloader_target_handoff_app(void *context)
    ESCUPDATE_C251_REENTRANT
{
    (void)context;
    bootloader_hw_quiesce_for_handoff();
    /* Never returns.  If it somehow did, the loader must not resume: park with
     * the outputs safe rather than keep servicing a session whose application
     * has already been started once. */
    bootloader_handoff_jump();
    bootloader_target_park();
}

/* ---- Flash with a fed watchdog ---- */

/*
 * The loader's flash operations are the only calls that run for longer than the
 * application's watchdog budget: one erase command per 512-byte page plus a
 * full-page readback, and one program command per byte.  Feeding the counter at
 * the hardware boundary covers them all, including a session whose data phase
 * spans hundreds of pages, without teaching bootloader_iap.c about WDT_CONTR.
 */
static const bootloader_iap_flash_t *bootloaderTargetFlashBackend;

static uint8_t bootloader_target_flash_erase_page(void *context,
                                                  uint32_t page_address)
    ESCUPDATE_C251_REENTRANT
{
    uint8_t completed;
    bootloader_hw_watchdog_feed();
    /* One toggle on entry to the flash backend, driven straight onto the pin:
     * the queued blink would be overwritten by the next page milliseconds
     * later and show nothing.  Zero toggles during an ERASE means the request
     * never reached any flash command; a single toggle followed by the
     * three-toggle boot marker means the reset happens inside that one erase. */
    P41 = (bit)(P41 ? 0 : 1);
    completed = bootloaderTargetFlashBackend->erase_page(context, page_address);
    return completed;
}

static uint8_t bootloader_target_flash_program(void *context, uint32_t address,
                                               const uint8_t *bytes,
                                               uint16_t length)
    ESCUPDATE_C251_REENTRANT
{
    uint16_t index;
    uint8_t completed;

    /* One byte per backend call, feeding the inherited watchdog between them.
     * A single program command blocks the core, and a 22-byte chunk is long
     * enough to outlast the counter the application left behind: the reset that
     * follows arrives after the flight controller has already queued the next
     * chunk, which is why the failure showed up as "no answer to chunk 2" and a
     * node ID that had gone back to unassigned. */
    for (index = 0u; index < length; index++) {
        bootloader_hw_watchdog_feed();
        completed = bootloaderTargetFlashBackend->program(
            context, (uint32_t)(address + index), &bytes[index], 1u);
        if (completed == 0u) {
            return 0u;
        }
    }
    return 1u;
}

static uint8_t bootloader_target_flash_read(void *context, uint32_t address,
                                            uint8_t *bytes, uint16_t length)
    ESCUPDATE_C251_REENTRANT
{
    bootloader_hw_watchdog_feed();
    return bootloaderTargetFlashBackend->read(context, address, bytes, length);
}

static const bootloader_iap_flash_t bootloaderTargetFlashOps = {
    0,
    bootloader_target_flash_erase_page,
    bootloader_target_flash_program,
    bootloader_target_flash_read
};

void main(void)
{
    bootloader_clock_status_t clock_status;
    bootloader_handoff_mailbox_t warm_entry;
    bootloader_runtime_io_t io;
    uint8_t uid[BOOTLOADER_HW_UID_LEN];
    uint8_t local_node;
    uint8_t warm_ok;
    uint32_t polled_us;
    uint32_t last_byte_us;
    uint8_t spin;
    uint8_t byte;
    uint16_t raw;
    uint32_t now_us;

    /* The application that reset into this loader may have left the watchdog
     * running with a ~315 ms budget, and the reset is issued from inside its
     * own ENTER handler, so this loader can inherit as little as no budget at
     * all.  A maintenance session is far longer than that, and a reset in the
     * middle of one drops the mailbox-backed handshake: the node then answers
     * the flight controller's next request with ERR_STATE.  Feed first, then
     * feed on every loop pass and around every flash command. */
    bootloader_hw_watchdog_feed();
    bootloader_hw_watchdog_relax();
    /* Reset detector: three quick toggles mean this image has just started and
     * nothing before them survived.  A reset that lands in the middle of a
     * maintenance session is otherwise indistinguishable from a hung loop. */
    P41 = 1;
    bootloader_hw_blink(3u);

    /* No interrupt is ever enabled: EA is cleared here and again by every
     * module that must not be preempted.  Clear flash/XDATA wait states
     * (WTST resets to 7, which slows 40 MHz execution ~8x and causes 500 kbaud
     * polled UART RX overruns; matches peripherals.c). */
    EA = 0;
    CKCON = 0x00;
    WTST = 0x00;

    bootloader_hw_safe_outputs();

    clock_status = bootloader_clock_init();
    if (bootloader_timer_start(clock_status) == 0u) {
        bootloader_target_park();
    }
    if (bootloader_timer_read_raw(&raw) == 0u) {
        bootloader_target_park();
    }
    bootloader_timer_seed(&bootloaderTargetTimer, raw);

    /* CHIPID read fills all seven bytes; there is no zero fallback in
     * firmware.  An unreadable UID becomes all-zero, which the maintenance
     * gate refuses for every operation. */
    bootloader_hw_read_uid(uid);

    bootloader_hw_uart_init();

    /* One universal image: the node address is a flash record, not a build
     * define.  A blank or invalid page yields 0 ("unassigned"), which keeps the
     * loader in loader mode and answers only broadcast provisioning frames. */
    local_node = esc_node_config_load();

    warm_ok = bootloader_handoff_mailbox_take(&warm_entry);

    bootloaderTargetFlashBackend = bootloader_iap_c251_flash_ops();
    io.context = 0;
    io.flash = &bootloaderTargetFlashOps;
    io.confirm_outputs_safe = bootloader_target_confirm_outputs_safe;
    io.tx_frame = bootloader_target_tx_frame;
    io.handoff_app = bootloader_target_handoff_app;
    /* PROV_ASSIGN binds the address for this session only; nothing here writes
     * the identity page.  The node id used to be written through
     * esc_node_config_save(), which hung this part (see the ASSIGN comment in
     * bootloader_runtime.c) and was left wired here while the runtime stopped
     * calling it.  The field stays null so the 675-byte identity-page writer is
     * not linked into a 20 480-byte window that cannot hold it. */
    io.save_node_id = 0;
    io.led_set = 0;

    bootloader_runtime_init(&bootloaderTargetRuntime, local_node, uid, 0ul, &io,
                            (warm_ok != 0u) ? &warm_entry : 0);

    now_us = 0ul;
    polled_us = 0ul;
    last_byte_us = 0ul;
    spin = 0u;
    for (;;) {
        /* Poll the receive flag first, every pass, with no function call in
         * front of it: SBUF holds one byte and has no FIFO while consecutive
         * bytes arrive every 22 us at 500 kbaud. */
        if (RI != 0u) {
            byte = SBUF;
            RI = 0u;
            last_byte_us = now_us;
            (void)bootloader_runtime_feed_byte(&bootloaderTargetRuntime, byte,
                                              now_us);
            continue;
        }
        /* Everything below costs microseconds, so run it only every eighth
         * pass; the policy only needs a ~1 ms cadence. */
        spin++;
        if (spin < 8u) {
            continue;
        }
        spin = 0u;
        /* The application's watchdog is not this loader's to time out: while a
         * maintenance session is open the loader must not reset, and this block
         * is reached every eighth pass between received bytes, so the counter
         * also survives the ground-station delay between two requests. */
        bootloader_hw_watchdog_feed();
        if (bootloader_timer_read_raw(&raw) == 0u) {
            bootloader_target_park();
        }
        now_us = bootloader_timer_advance(&bootloaderTargetTimer, raw);
        /* A frame in flight must be drained before anything else runs: SBUF
         * holds one byte and has no FIFO while consecutive bytes arrive every
         * 22 us, so a 500 us gap while a frame is incomplete can only mean the
         * sender stopped mid-frame (the flight controller pauses its stream
         * between rounds).  Without this the parser stays wedged and swallows
         * the next request as the tail of the truncated frame. */
        if (bootloaderTargetRuntime.rx.state != 0u) {
            if ((uint32_t)(now_us - last_byte_us) > 500ul) {
                escbus_rx_reset(&bootloaderTargetRuntime.rx);
                last_byte_us = now_us;
            }
            continue;
        }
        if ((uint32_t)(now_us - polled_us) < 100ul) {
            continue;
        }
        polled_us = now_us;
        (void)bootloader_runtime_poll(&bootloaderTargetRuntime, now_us);
        /* A refused or ignored maintenance frame is reported as a counted
         * blink: with the bus itself under test there is no other channel that
         * does not need the flight controller to relay it. */
        if (escupdate_maint_last_reject != 0u) {
            /* 11..13 (a frame was ignored) become 1..3, 101..104 (an ERASE was
             * refused) become 5..8.  A count that can be read by eye beats a
             * code that needs the flight controller to relay it. */
            const uint8_t reason = escupdate_maint_last_reject;
            const uint8_t count = (uint8_t)(reason >= 100u ? reason - 96u
                                                           : reason - 10u);
            bootloader_hw_blink(count);
            escupdate_maint_last_reject = 0u;
        }
        /* No heartbeat: the lamp rests at steady on, so every diagnostic toggle
         * stands out instead of competing with a 1 Hz blink. */
        (void)bootloader_hw_blink_poll(now_us);
    }
}
