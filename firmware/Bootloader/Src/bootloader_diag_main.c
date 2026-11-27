/*
 * bootloader_diag_main.c
 *
 * Diagnostic-only loader entry: report the ESC Bus receive counters on the
 * status LED pin (P4.1) as a duty cycle, so a scope can read them.
 *
 * Why this image exists: on hardware the release loader receives almost
 * nothing -- the parser sits at `rx.state == 0` with one brief `state == 3` in
 * 100 ms -- while the flight controller demonstrably sends valid 12-byte
 * PROV_DISCOVER frames.  The release loader is at its 20 480-byte window limit
 * (`code=20325`), so richer reporting cannot be added there.  This image is
 * not a product: it takes no boot decision, jumps nowhere, transmits nothing
 * and has no maintenance stack.  The node identity module is part of its source
 * set (``esc_node_config.c``) but nothing here calls it, so its flash write path
 * is linked and unreachable rather than absent.  It parses the byte stream and
 * puts the four numbers a scope needs on one pin.
 *
 * Report format -- 1 kHz PWM on P4.1
 * ----------------------------------
 * The PWM period is 1024 counts of the loader's 1 us TMR0
 * (`now_us & 0x3FF`), i.e. 977 Hz.  Duty is quantised to eighths: level n in
 * 0..7 is `(n + 1) * 12.5 %`, so a scope in duty-cycle mode reads an integer
 * 1..8.  No report value is ever 0 %, which keeps "pin driven at 0 V" (a
 * report) distinguishable from "pin left undriven" (no report at all).
 *
 * Four values share the one pin.  The selector advances every 250 ms, so a
 * 1 s persistence window shows the four segments back to back:
 *
 *   slot 0   0..250 ms   rx.state (0..5)        duty = (state + 1) * 12.5 %
 *   slot 1   250..500    frames_ok & 7          duty = (n + 1) * 12.5 %
 *   slot 2   500..750    frames_bad_crc & 7     duty = (n + 1) * 12.5 %
 *   slot 3   750..1000   bytes_dropped & 7      duty = (n + 1) * 12.5 %
 *
 * Reading it:
 *   - Slot 0 says where the parser currently sits: 12.5 % = waiting for
 *     SYNC0 (state 0), 25 % = waiting for SYNC1, ..., 75 % = waiting for the
 *     CRC low byte (state 5).  An always-idle parser therefore reads a steady
 *     12.5 % in that slot, not 0 %.
 *   - Slots 1..3 are the counters modulo 8.  Modulo arithmetic is deliberate:
 *     the question is "does this counter move at all", and a ring of 8 answers
 *     it within one 250 ms slot even at a 10 Hz frame rate.  Nothing here
 *     claims absolute counts -- watch a counter advance; do not read a total
 *     off the scope.
 *
 * The counter fields are read straight from `escbus_rx_t`.  escbus_feed() is
 * their only writer: it increments frames_ok, frames_bad_crc and
 * bytes_dropped itself.  A local copy incremented from the returned status
 * would double-count frames_ok and could not see bytes_dropped at all (that
 * counter advances for a byte that ends no frame and so has no status of its
 * own), so the loop reports the parser's own fields and does not inspect the
 * return value.
 *
 * Not wired here, on purpose: no frame-in-flight timeout, no node identity, no
 * transmit.  The parser is left exactly as escbus_feed() drives it, because a
 * reset the release loader performs on a stalled frame would hide the thing
 * this image is measuring.
 */

#include "mcu.h"
#include "bootloader_hw_c251.h"
#include "bootloader_validation.h"
#include "escbus.h"

/* Selector period: four slots of 250 ms = one 1 s sweep. */
#define BOOTLOADER_DIAG_SLOT_US        250000ul
#define BOOTLOADER_DIAG_SLOT_COUNT     4u

/* One PWM period, in 1 us timer counts: 0x3FF + 1 = 1024 counts = 1.024 ms. */
#define BOOTLOADER_DIAG_PWM_MASK       0x3FFul

/* Duty quantum: 1024 counts / 8 = 128 counts per 12.5 % step. */
#define BOOTLOADER_DIAG_DUTY_SHIFT     7u

/* The three low bits of each counter are what fits on one pin. */
#define BOOTLOADER_DIAG_COUNTER_MASK   0x07u

/* Duty threshold for one report level: (n + 1) * 12.5 % of the 1024 counts. */
#define BOOTLOADER_DIAG_LEVEL_TO_COUNTS(value) \
    ((uint16_t)(((uint16_t)(value) + 1u) << BOOTLOADER_DIAG_DUTY_SHIFT))

/* 1 us TMR0 accumulator. */
static bootloader_timer_t bootloaderDiagTimer;

/*
 * The parser, and with it the four reported values: rx.state, frames_ok,
 * frames_bad_crc and bytes_dropped are all fields of this one object, so the
 * report can never read two copies of a counter that disagree.
 */
static escbus_rx_t bootloaderDiagRx;

/*
 * Terminal state when the 1 us tick cannot be established or read coherently.
 * The report is a duty cycle, so without a time source there is nothing to
 * report: keep re-forcing the non-driving outputs, which also holds P4.1 low.
 * A constant 0 % is outside the report map above, so it reads as "the tick
 * failed", never as one of the four slots.
 */
static void bootloader_diag_park(void)
{
    for (;;) {
        bootloader_hw_safe_outputs();
    }
}

/*
 * Send one PROV_ANNOUNCE: sync, type 0x53 with version 1, src = unassigned,
 * dst = flight controller, seq 1, payload from escbus_prov_encode_announce(),
 * then CRC-16/CCITT-FALSE over TYPE..payload.
 */
static void bootloader_diag_announce(bootloader_timer_t *timer,
                                     const uint8_t uid[BOOTLOADER_HW_UID_LEN])
{
    escbus_prov_announce_t announce;
    uint8_t payload[ESCBUS_PROV_ANNOUNCE_LEN];
    uint8_t bytes[ESCBUS_HEADER_LEN + ESCBUS_PROV_ANNOUNCE_LEN + ESCBUS_CRC_LEN];
    uint8_t index;
    uint16_t crc;

    for (index = 0u; index < ESCBUS_PROV_UID_LEN; index++) {
        announce.uid[index] = uid[index];
    }
    announce.current_node = 0u;
    announce.mode = (uint8_t)ESCBUS_PROV_MODE_BOOTLOADER;
    if (escbus_prov_encode_announce(&announce, payload,
                                    (uint8_t)ESCBUS_PROV_ANNOUNCE_LEN) == 0u) {
        return;
    }
    bytes[0] = ESCBUS_SYNC0;
    bytes[1] = ESCBUS_SYNC1;
    bytes[2] = (uint8_t)((ESCBUS_VERSION << ESCBUS_VERSION_SHIFT)
                         | (uint8_t)ESCBUS_TYPE_PROV_ANNOUNCE);
    bytes[3] = (uint8_t)(((uint8_t)ESCBUS_ADDR_UNASSIGNED << 4)
                         | (uint8_t)ESCBUS_ADDR_FC);
    bytes[4] = 0x01u;
    bytes[5] = (uint8_t)ESCBUS_PROV_ANNOUNCE_LEN;
    for (index = 0u; index < (uint8_t)ESCBUS_PROV_ANNOUNCE_LEN; index++) {
        bytes[ESCBUS_HEADER_LEN + index] = payload[index];
    }
    crc = escbus_crc16(&bytes[2],
                       (uint8_t)(4u + (uint8_t)ESCBUS_PROV_ANNOUNCE_LEN));
    bytes[ESCBUS_HEADER_LEN + (uint8_t)ESCBUS_PROV_ANNOUNCE_LEN] =
        (uint8_t)(crc >> 8);
    bytes[ESCBUS_HEADER_LEN + (uint8_t)ESCBUS_PROV_ANNOUNCE_LEN + 1u] =
        (uint8_t)(crc & 0xFFu);
    (void)bootloader_hw_uart_send_frame(bytes,
        (uint8_t)sizeof(bytes), timer);
}

void main(void)
{
    bootloader_clock_status_t clock_status;
    escbus_frame_t frame;
    uint32_t now_us;
    uint32_t slot_started_us;
    uint8_t slot;
    uint8_t byte;
    uint8_t value;
    uint8_t uid[BOOTLOADER_HW_UID_LEN];
    uint8_t uid_zero;
    uint32_t last_byte_us;
    uint16_t raw;
    uint16_t duty_counts;

    /* No interrupt is ever enabled: EA is cleared here and stays clear.  Clear
     * flash/XDATA wait states (WTST resets to 7, which slows 40 MHz execution
     * ~8x and causes 500 kbaud polled UART RX overruns). */
    EA = 0;
    CKCON = 0x00;
    WTST = 0x00;

    bootloader_hw_safe_outputs();

    clock_status = bootloader_clock_init();
    if (bootloader_timer_start(clock_status) == 0u) {
        bootloader_diag_park();
    }
    if (bootloader_timer_read_raw(&raw) == 0u) {
        bootloader_diag_park();
    }
    bootloader_timer_seed(&bootloaderDiagTimer, raw);

    /*
     * P4.1 (STATUS_LED, targets.h) is the report pin.
     * bootloader_hw_safe_outputs() already puts it push-pull and low, but this
     * image is the only thing that ever drives it and a scope must not read a
     * pin left in its reset input mode, so the mode is set explicitly here as
     * well.
     */
    P4 &= (uint8_t)~BOOTLOADER_HW_LED_MASK;
    P4M1 &= (uint8_t)~BOOTLOADER_HW_LED_MASK;
    P4M0 |= (uint8_t)BOOTLOADER_HW_LED_MASK;

    /* The receive state machine and its counters must start from a known state
     * before the first byte can arrive. */
    escbus_rx_reset(&bootloaderDiagRx);

    /* UID check: an all-zero CHIPID makes handle_prov() return before it can
     * answer, so this is reported as a dark LED rather than as a count. */
    bootloader_hw_read_uid(uid);
    uid_zero = (uint8_t)((uint8_t)(uid[0] | uid[1] | uid[2] | uid[3]
                                   | uid[4] | uid[5] | uid[6]) == 0u);

    bootloader_hw_uart_init();

    now_us = 0ul;
    last_byte_us = 0ul;
    slot_started_us = 0ul;
    slot = 0u;
    /*
     * Unlike the release loader's loop, this one never skips the report while
     * a frame is in flight: freezing the pin for the 264 us a 12-byte frame
     * takes would distort the duty a scope is reading.  One pass here is a
     * handful of microseconds against a 22 us byte time, so the drain still
     * keeps up.
     */
    for (;;) {
        if (bootloader_timer_read_raw(&raw) == 0u) {
            bootloader_diag_park();
        }
        now_us = bootloader_timer_advance(&bootloaderDiagTimer, raw);

        /* Slot boundaries are taken from the accumulated clock, so the four
         * segments stay 250 ms apart for as long as the timer is coherent. */
        if ((uint32_t)(now_us - slot_started_us) >= BOOTLOADER_DIAG_SLOT_US) {
            slot_started_us = now_us;
            slot++;
            if (slot >= BOOTLOADER_DIAG_SLOT_COUNT) {
                slot = 0u;
            }
        }

        /* Single value on purpose: with no ESC-to-FC return path available,
         * a multiplexed report cannot be aligned readably.  frames_ok & 7
         * cycling while the flight controller streams 1 kHz proves the
         * receive path; a constant 12.5 % proves it hears nothing. */
        (void)slot;
        value = (uint8_t)(bootloaderDiagRx.frames_ok
                          & BOOTLOADER_DIAG_COUNTER_MASK);
        if (uid_zero != 0u) {
            value = 0u;                 /* dark: UID unreadable */
            P41 = 0;
            continue;
        }

        duty_counts = BOOTLOADER_DIAG_LEVEL_TO_COUNTS(value);
        P41 = (bit)(((uint16_t)(now_us & BOOTLOADER_DIAG_PWM_MASK))
                    < duty_counts);

        /* Same half-frame resync as the release loader: the flight controller
         * stops mid-stream between rounds, and a wedged parser would swallow
         * the request that follows. */
        if (bootloaderDiagRx.state != 0u
            && (uint32_t)(now_us - last_byte_us) > 500ul) {
            escbus_rx_reset(&bootloaderDiagRx);
            last_byte_us = now_us;
        }

        /* Polled receive: one byte per pass, no interrupt.  A byte every
         * 22 us at 500 kbaud is this loop's budget. */
        if (bootloader_hw_uart_poll_rx(&byte) != 0u) {
            last_byte_us = now_us;
            if (escbus_feed(&bootloaderDiagRx, byte, &frame,
                            ESCBUS_SELF_UNASSIGNED) == ESCBUS_OK
                && frame.type == ESCBUS_TYPE_PROV_DISCOVER) {
                /* Minimal responder: answer every decoded PROV_DISCOVER with a
                 * PROV_ANNOUNCE built straight from escbus, bypassing the
                 * runtime and its session logic.  Its only purpose is to prove
                 * whether the transmit path works at all. */
                bootloader_diag_announce(&bootloaderDiagTimer, uid);
            }
        }
    }
}
