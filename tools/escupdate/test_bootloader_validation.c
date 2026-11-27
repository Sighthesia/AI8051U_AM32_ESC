/*
 * Host tests for the bootloader validation helpers.
 *
 * firmware/Bootloader/Src/bootloader_validation.c is compiled directly.  Only
 * its pure half exists under BOOTLOADER_HOST_TEST: the timer accumulator, the
 * bounded HIRC-stability poll/status decision and the read address policy.  No
 * MCU header, register, clock or flash access is part of this test.
 */

#include <stdio.h>

#include "bootloader_validation.h"

static int checks;
static int failures;

static void check_impl(int condition, const char *text, int line)
{
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL line %d: %s\n", line, text);
    }
}

#define CHECK(condition) check_impl((condition) != 0, #condition, __LINE__)

static void check_u32(uint32_t actual, uint32_t expected, int line)
{
    checks++;
    if (actual != expected) {
        failures++;
        printf("FAIL line %d: 0x%08lX, expected 0x%08lX\n",
               line, (unsigned long)actual, (unsigned long)expected);
    }
}

#define CHECK_U32(actual, expected) check_u32((actual), (expected), __LINE__)

static void test_timer_sequence(void)
{
    bootloader_timer_t timer;

    bootloader_timer_seed(&timer, 0x1000u);
    CHECK_U32(timer.now_us, 0ul);
    CHECK(timer.last_raw == 0x1000u);

    CHECK_U32(bootloader_timer_advance(&timer, 0x1000u), 0ul);
    CHECK_U32(bootloader_timer_advance(&timer, 0x1001u), 1ul);
    CHECK_U32(bootloader_timer_advance(&timer, 0x1005u), 5ul);
    CHECK(timer.last_raw == 0x1005u);
}

static void test_timer_rollover(void)
{
    bootloader_timer_t timer;

    /* 0xFFFE -> 0x0001 is three counts across the 16-bit boundary, not a
     * negative or huge delta. */
    bootloader_timer_seed(&timer, 0xFFFEu);
    CHECK_U32(bootloader_timer_advance(&timer, 0x0001u), 3ul);
    CHECK_U32(bootloader_timer_advance(&timer, 0x0002u), 4ul);
}

static void test_timer_wide_delta(void)
{
    bootloader_timer_t timer;

    /* A full-period-minus-one gap still advances monotonically.  A caller
     * that waits longer than 65536 counts cannot distinguish missing periods;
     * that is why the poll loop has a separate sample bound. */
    bootloader_timer_seed(&timer, 0x0000u);
    CHECK_U32(bootloader_timer_advance(&timer, 0xFFFFu), 65535ul);
    CHECK_U32(bootloader_timer_advance(&timer, 0x0000u), 65536ul);
}

static void test_timer_32bit_wrap(void)
{
    bootloader_timer_t timer;

    /* The accumulator is allowed to wrap modulo 2^32; elapsed-time checks use
     * unsigned subtraction, so the reset is harmless. */
    timer.last_raw = 0x0010u;
    timer.now_us = 0xFFFFFFFEul;
    CHECK_U32(bootloader_timer_advance(&timer, 0x0013u), 1ul);
    CHECK_U32((uint32_t)(timer.now_us - 0xFFFFFFFEul), 3ul);
}

static void test_read_range_manifest(void)
{
    /* The fixed committed-manifest record is the only read at APP_LIMIT. */
    CHECK(bootloader_read_range_ok(0x00FFF600ul,
                                   ESCUPDATE_MANIFEST_LEN) == 1u);
    CHECK(bootloader_read_range_ok(
              0x00FFF600ul, (uint16_t)(ESCUPDATE_MANIFEST_LEN - 1u)) == 0u);
    CHECK(bootloader_read_range_ok(
              0x00FFF600ul, (uint16_t)(ESCUPDATE_MANIFEST_LEN + 1u)) == 0u);
    CHECK(bootloader_read_range_ok(0x00FFF600ul, 32u) == 0u);
    CHECK(bootloader_read_range_ok(
              0x00FFF601ul, ESCUPDATE_MANIFEST_LEN) == 0u);
    CHECK(bootloader_read_range_ok(
              0x00FFF5FFul, ESCUPDATE_MANIFEST_LEN) == 0u);
    CHECK(bootloader_read_range_ok(0x00FFF60Ful, 1u) == 0u);
}

static void test_read_range_app_window(void)
{
    CHECK(bootloader_read_range_ok(0x00FF5000ul, 1u) == 1u);
    CHECK(bootloader_read_range_ok(0x00FF5000ul, 32u) == 1u);
    CHECK(bootloader_read_range_ok(0x00FFF5FFul, 1u) == 1u);
    CHECK(bootloader_read_range_ok(0x00FFF5E0ul, 32u) == 1u);

    /* Exclusive upper bound: one byte past the app window is refused, as is
     * any request that straddles the boundary. */
    CHECK(bootloader_read_range_ok(0x00FFF5E0ul, 31u) == 1u);
    CHECK(bootloader_read_range_ok(0x00FFF5E1ul, 32u) == 0u);
    CHECK(bootloader_read_range_ok(0x00FFF5FFul, 2u) == 0u);
    CHECK(bootloader_read_range_ok(0x00FFF600ul, 1u) == 0u);
}

static void test_read_range_rejects(void)
{
    /* Length edges. */
    CHECK(bootloader_read_range_ok(0x00FF5000ul, 0u) == 0u);
    CHECK(bootloader_read_range_ok(0x00FF5000ul, 33u) == 0u);
    CHECK(bootloader_read_range_ok(0x00FF5000ul, 0xFFFFu) == 0u);

    /* Below the app window and outside the 24-bit code bank.  The last byte of
     * the loader window and the pre-0xFF5000 application origin are both
     * outside the application range. */
    CHECK(bootloader_read_range_ok(0x00000000ul, 1u) == 0u);
    CHECK(bootloader_read_range_ok(0x00FF0FFFul, 1u) == 0u);
    CHECK(bootloader_read_range_ok(0x00FF4FFFul, 1u) == 0u);
    CHECK(bootloader_read_range_ok(0x00FF1000ul, 1u) == 0u);
    CHECK(bootloader_read_range_ok(0x01000000ul, 1u) == 0u);
    CHECK(bootloader_read_range_ok(0xFFFFFFFFul, 1u) == 0u);

    /* Settings and protected tail pages. */
    CHECK(bootloader_read_range_ok(0x00FFF800ul, 1u) == 0u);
    CHECK(bootloader_read_range_ok(0x00FFF800ul, 16u) == 0u);
    CHECK(bootloader_read_range_ok(0x00FFFFFFul, 1u) == 0u);

    /* 32-bit sum overflow must never be accepted. */
    CHECK(bootloader_read_range_ok(0xFFFFFFF0ul, 32u) == 0u);
    CHECK(bootloader_read_range_ok(0xFFFFFFFEul, 2u) == 0u);
}

static void test_clock_poll_reports_stable(void)
{
    bootloader_clock_poll_t poll;

    /* Bound is a real bound, not zero and not an unbounded sentinel. */
    CHECK(BOOTLOADER_HIRC_STABLE_POLLS != 0u);

    bootloader_clock_poll_init(&poll);
    CHECK(poll.remaining == (uint16_t)BOOTLOADER_HIRC_STABLE_POLLS);

    /* Already stable: success on the first poll and no budget consumed. */
    CHECK(bootloader_clock_poll_step(&poll, 1u) == BOOTLOADER_CLOCK_OK);
    CHECK(poll.remaining == (uint16_t)BOOTLOADER_HIRC_STABLE_POLLS);

    /* Stability observed after the bound is spent is still success: the flag
     * is the hardware condition, the bound only limits waiting. */
    bootloader_clock_poll_init(&poll);
    poll.remaining = 0u;
    CHECK(bootloader_clock_poll_step(&poll, 1u) == BOOTLOADER_CLOCK_OK);

    /* Stability observed on the last pending poll is success, not timeout. */
    bootloader_clock_poll_init(&poll);
    poll.remaining = 1u;
    CHECK(bootloader_clock_poll_step(&poll, 1u) == BOOTLOADER_CLOCK_OK);
}

static void test_clock_poll_times_out(void)
{
    bootloader_clock_poll_t poll;
    uint32_t polled;
    uint32_t pending;

    bootloader_clock_poll_init(&poll);

    /* Exactly BOOTLOADER_HIRC_STABLE_POLLS unstable polls report PENDING; the
     * next one fails closed instead of spinning. */
    pending = 0ul;
    for (polled = 0ul; polled < (uint32_t)BOOTLOADER_HIRC_STABLE_POLLS;
         polled++) {
        if (bootloader_clock_poll_step(&poll, 0u)
            == BOOTLOADER_CLOCK_PENDING) {
            pending++;
        }
    }
    CHECK(pending == (uint32_t)BOOTLOADER_HIRC_STABLE_POLLS);
    CHECK(poll.remaining == 0u);
    CHECK(bootloader_clock_poll_step(&poll, 0u)
          == BOOTLOADER_CLOCK_HIRC_TIMEOUT);

    /* Still unstable and still failed after the bound: the timeout is
     * latched in the zero budget, never reported as success. */
    CHECK(bootloader_clock_poll_step(&poll, 0u)
          == BOOTLOADER_CLOCK_HIRC_TIMEOUT);
}

static void test_clock_status_gate(void)
{
    /* Only the explicit success value may unlock the timer start.  PENDING
     * never escapes bootloader_clock_init() and must not be accepted if it
     * ever did. */
    CHECK(bootloader_clock_status_ok(BOOTLOADER_CLOCK_OK) == 1u);
    CHECK(bootloader_clock_status_ok(BOOTLOADER_CLOCK_PENDING) == 0u);
    CHECK(bootloader_clock_status_ok(BOOTLOADER_CLOCK_HIRC_TIMEOUT) == 0u);
}

int main(void)
{
    test_timer_sequence();
    test_timer_rollover();
    test_timer_wide_delta();
    test_timer_32bit_wrap();
    test_read_range_manifest();
    test_read_range_app_window();
    test_read_range_rejects();
    test_clock_poll_reports_stable();
    test_clock_poll_times_out();
    test_clock_status_gate();

    if (failures != 0) {
        printf("%d check(s), %d failure(s)\n", checks, failures);
        return 1;
    }
    printf("%d check(s), 0 failure(s)\n", checks);
    return 0;
}
