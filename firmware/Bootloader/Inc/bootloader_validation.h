/*
 * bootloader_validation.h
 *
 * Non-deployable read-only validation profile for the C251 bootloader.
 *
 * This module wires the pure startup policy (boot_window.c) to one 16-bit MCU
 * timer and one bounded code-flash reader.  It contains no transport, no IAP
 * register access, no flash write, no GPIO/PWM/UART setup and no jump or
 * reset.  The boot decision is a RAM diagnostic only.
 *
 * Clock/timer contract:
 *   bootloader_clock_init() applies the product's own 40 MHz HIRC trim
 *   sequence (firmware/Mcu/8051u/Src/peripherals.c configSystemClock()):
 *   HIRC selected, PLL and the 48 MHz IRC off, IRTRIM = CHIPID18,
 *   VRTRIM = CHIPID24, IRCBAND.SEL = 11 and SYSCLK restored to /1.  The
 *   product's unbounded HIRC-stability wait is replaced by a bounded poll
 *   that reports BOOTLOADER_CLOCK_HIRC_TIMEOUT instead of spinning forever.
 *   IAP_TPS is written only after that sequence returns success.
 *
 *   The trim values come from the device's factory CHIPID bytes, so nothing
 *   here needs a constant the board would have to calibrate.  The product has
 *   no verified validity sentinel for CHIPID18/CHIPID24 and this profile does
 *   not invent one: an unknown or erased CHIPID is applied exactly as the
 *   product applies it.  Consequently "1 tick = 1 us" is still a static
 *   assumption; no register read proves the physical clock and this build
 *   makes no such claim.
 *
 *   TMR0 runs as a free-running 16-bit timer in mode 1 (not auto-reload), 1T
 *   clock, with TM0PS = BOOTLOADER_CPU_FREQUENCY_MHZ - 1.  That is the same
 *   1 us tick configuration the product uses in the same file's TMR0_Init(),
 *   and the frequency must stay equal to firmware/Inc/targets.h
 *   CPU_FREQUENCY_MHZ.  TMR0 can only be started by passing a successful
 *   bootloader_clock_init() status to bootloader_timer_start().
 *
 *   The two-byte read is made coherent (TH0/TL0/TH0 with bounded retries) and
 *   the 32-bit caller clock is accumulated from unsigned 16-bit deltas, so a
 *   counter rollover cannot produce a backwards step.  A failed coherent
 *   read, or a poll loop that never reaches the policy deadline, ends in a
 *   RAM diagnostic state instead of guessing a time or booting.
 *
 * Read contract:
 *   The reader below is the only code that touches code flash.  It accepts
 *   either the exact 24-byte committed-manifest start at
 *   ESCUPDATE_APP_LIMIT, or a request wholly inside
 *   [ESCUPDATE_APP_ORIGIN, ESCUPDATE_APP_LIMIT) with length 1..
 *   BOOT_WINDOW_MAX_READ_BYTES.  Everything else, including the settings and
 *   tail pages, is refused before any pointer is formed.  The read status is
 *   independent of the returned bytes: read completion never uses a CRC value
 *   as a failure sentinel.
 */

#ifndef BOOTLOADER_VALIDATION_H
#define BOOTLOADER_VALIDATION_H

#include "boot_window.h"

/*
 * Nominal HIRC frequency selected by the trim sequence below, used for the
 * TMR0 prescaler and the IAP_TPS clock parameter.  Kept equal to
 * firmware/Inc/targets.h CPU_FREQUENCY_MHZ by the build-evidence validator.
 */
#define BOOTLOADER_CPU_FREQUENCY_MHZ    40u

/* 40 MHz / (39 + 1) = 1 MHz => one TMR0 count per microsecond. */
#define BOOTLOADER_TIMER_PRESCALER      (BOOTLOADER_CPU_FREQUENCY_MHZ - 1u)

/*
 * Bound on the HIRC-stability poll.  The product waits in an unbounded
 * `while (!(HIRCCR & 0x01));`; a loader must not be able to hang there, so
 * this profile polls at most this many times and then fails closed.  It is a
 * software bound only: no datasheet start-up time calibration is claimed.
 */
#define BOOTLOADER_HIRC_STABLE_POLLS    0xFFFFu

/* Bounded retries while TH0/TL0/TH0 disagree because a carry landed inside
 * the read.  At 1 us per count a carry is rare, so a run of failures means
 * the time source is not usable. */
#define BOOTLOADER_TIMER_READ_RETRIES   8u

/*
 * Absolute bound on the wait loop.  The policy deadline is 2 000 000 us; this
 * limit exists only so a stopped clock cannot stay in the wait loop forever.
 * Reaching it selects the diagnostic state without a boot decision.
 */
#define BOOTLOADER_POLL_SAMPLE_LIMIT    8000000ul

/* Reserved RAM diagnostic values; never a transport state or a boot action. */
typedef enum bootloader_diagnostic {
    BOOTLOADER_DIAG_RUNNING = 0,
    BOOTLOADER_DIAG_DECIDED,
    BOOTLOADER_DIAG_TIME_UNAVAILABLE,
    BOOTLOADER_DIAG_CLOCK_UNAVAILABLE
} bootloader_diagnostic_t;

/*
 * Clock-setup outcome.  PENDING is only produced by the poll step below; a
 * finished bootloader_clock_init() reports OK or HIRC_TIMEOUT.
 */
typedef enum bootloader_clock_status {
    BOOTLOADER_CLOCK_OK = 0,
    BOOTLOADER_CLOCK_PENDING,
    BOOTLOADER_CLOCK_HIRC_TIMEOUT
} bootloader_clock_status_t;

/* Remaining polls of the bounded HIRC-stability wait. */
typedef struct bootloader_clock_poll {
    uint16_t remaining;
} bootloader_clock_poll_t;

void bootloader_clock_poll_init(bootloader_clock_poll_t *poll);

/*
 * One poll of the bounded wait.  Returns OK as soon as the stability flag is
 * observed, PENDING while the bound has polls left, and HIRC_TIMEOUT once the
 * bound is exhausted.  Pure so the fail-closed decision is host-testable; the
 * register read is done by the caller.
 */
bootloader_clock_status_t bootloader_clock_poll_step(
    bootloader_clock_poll_t *poll, uint8_t hirc_stable);

/* 1 only for BOOTLOADER_CLOCK_OK: every other outcome forbids using the clock
 * and therefore the timer. */
uint8_t bootloader_clock_status_ok(bootloader_clock_status_t status);

/* Caller-side 32-bit monotonic microsecond accumulator. */
typedef struct bootloader_timer {
    uint16_t last_raw;
    uint32_t now_us;
} bootloader_timer_t;

/*
 * Seed a fresh accumulator.  The first coherent timer sample becomes the zero
 * point, so elapsed microseconds start at zero and the policy can be opened
 * with now_us == 0.
 */
void bootloader_timer_seed(bootloader_timer_t *timer, uint16_t raw);

/*
 * Advance the accumulator with one coherent 16-bit sample.  The unsigned
 * 16-bit difference handles one counter rollover without a high word; the
 * caller must sample more often than one full 65536-count period.  Returns
 * the new 32-bit microsecond value.  The 32-bit addition wraps modulo 2^32,
 * which is harmless because every elapsed-time comparison uses unsigned
 * subtraction.
 */
uint32_t bootloader_timer_advance(bootloader_timer_t *timer, uint16_t raw);

/*
 * Pure address policy for one code-flash read.  Returns 1 only for the exact
 * 24-byte manifest start or for a request wholly inside the app window with
 * length 1..BOOT_WINDOW_MAX_READ_BYTES.  The address+length sum is computed
 * in 32 bits and a wrapped sum is refused.
 */
uint8_t bootloader_read_range_ok(uint32_t address, uint16_t length);

#ifndef BOOTLOADER_HOST_TEST
/*
 * Apply the product HIRC 40 MHz trim sequence and set IAP_TPS.  Interrupts
 * stay disabled (this profile never enables one).  Returns OK only after the
 * full sequence, including the CHIPID18/CHIPID24 trim, has been applied.
 */
bootloader_clock_status_t bootloader_clock_init(void);

/*
 * Start TMR0 as the free-running 1 us tick source.  No interrupt is enabled.
 * Returns 0 without touching TMR0 unless the clock setup reported OK, so a
 * failed trim cannot produce "microseconds".
 */
uint8_t bootloader_timer_start(bootloader_clock_status_t status);

/*
 * Read one coherent 16-bit TMR0 sample.  Returns 0 when the bounded retry
 * budget is exhausted; the caller must fail closed rather than use a torn
 * value.
 */
uint8_t bootloader_timer_read_raw(uint16_t *raw);

/*
 * Boot-window read callback over the physical C251 far code space.  This is a
 * byte loop rather than memcpy() so the 16-bit index limit of a far object
 * cannot truncate the request length.  No IAP register is touched.
 */
boot_window_read_result_t bootloader_flash_read(void *context,
                                                uint32_t address,
                                                uint8_t *destination,
                                                uint16_t length)
    ESCUPDATE_C251_REENTRANT;
#endif

#endif /* BOOTLOADER_VALIDATION_H */
