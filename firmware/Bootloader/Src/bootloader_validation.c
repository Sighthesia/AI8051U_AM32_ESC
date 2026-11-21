/*
 * bootloader_validation.c
 *
 * Pure timer/address helpers for the bootloader validation profile plus the
 * hardware-facing primitives (bounded HIRC clock setup, TMR0 and far
 * code-space read).  The pure half is compiled by the host tests under
 * BOOTLOADER_HOST_TEST; the hardware half exists only in the C251 target.
 */

#include "bootloader_validation.h"

#ifndef BOOTLOADER_HOST_TEST
#include "mcu.h"
#endif

void bootloader_timer_seed(bootloader_timer_t *timer, uint16_t raw)
{
    timer->last_raw = raw;
    timer->now_us = 0ul;
}

uint32_t bootloader_timer_advance(bootloader_timer_t *timer, uint16_t raw)
{
    uint16_t delta;

    /* Unsigned 16-bit subtraction is the rollover rule: 0x0001 after 0xFFFE
     * advances by 3 counts, not by a negative number. */
    delta = (uint16_t)(raw - timer->last_raw);
    timer->last_raw = raw;
    timer->now_us += (uint32_t)delta;
    return timer->now_us;
}

void bootloader_clock_poll_init(bootloader_clock_poll_t *poll)
{
    poll->remaining = (uint16_t)BOOTLOADER_HIRC_STABLE_POLLS;
}

bootloader_clock_status_t bootloader_clock_poll_step(
    bootloader_clock_poll_t *poll, uint8_t hirc_stable)
{
    if (hirc_stable != 0u) {
        return BOOTLOADER_CLOCK_OK;
    }
    if (poll->remaining == 0u) {
        return BOOTLOADER_CLOCK_HIRC_TIMEOUT;
    }
    poll->remaining--;
    return BOOTLOADER_CLOCK_PENDING;
}

uint8_t bootloader_clock_status_ok(bootloader_clock_status_t status)
{
    /* Only the explicit success value may unlock the timer; a future status
     * added without updating this predicate stays fail-closed. */
    return (uint8_t)(status == BOOTLOADER_CLOCK_OK);
}

uint8_t bootloader_read_range_ok(uint32_t address, uint16_t length)
{
    uint32_t end;

    if (length == 0u || length > BOOT_WINDOW_MAX_READ_BYTES) {
        return 0u;
    }

    /* The committed manifest is the one record outside the app window that
     * the policy reads, and only as the exact fixed-size record. */
    if (address == BOOT_WINDOW_MANIFEST_ADDRESS
        && length == ESCUPDATE_MANIFEST_LEN) {
        return 1u;
    }

    if (address < ESCUPDATE_APP_ORIGIN || address >= ESCUPDATE_APP_LIMIT) {
        return 0u;
    }

    /* Compute in 32 bits: a wrapped sum must never look like an in-range
     * request, and the upper end is exclusive. */
    end = address + (uint32_t)length;
    if (end < address || end > ESCUPDATE_APP_LIMIT) {
        return 0u;
    }
    return 1u;
}

#ifndef BOOTLOADER_HOST_TEST

bootloader_clock_status_t bootloader_clock_init(void)
{
    bootloader_clock_poll_t poll;
    bootloader_clock_status_t status;

    /* The product disables interrupts for the clock change and re-enables them
     * at the end.  This validation loop never enables one, so EA stays clear
     * and the terminal diagnostic loop cannot be re-entered. */
    __disable_irq();

    /* EAXFR: CLKSEL/CLKDIV/HIRCCR/MCLKOCR/HSCLKDIV/TFPU_CLKDIV live in the
     * 0x7EFExx extension area.  IRCBAND/IRTRIM/VRTRIM/IAP_TPS are direct SFRs
     * and need no EAXFR. */
    P_SW2 |= 0x80;

    /* Run from HIRC before its band changes and keep HSCLK on MCLK:
     * MCKSEL=00 (HIRC), MCK2SEL=00, HSIOCK=0, CKMS=0. */
    CLKSEL = 0x00;

    /* HIRC-only clock tree: no PLL, no 48 MHz USB IRC. */
    USBCLK = 0x00;                 /* ENCKM=0: PLL disabled */
    IRC48MCR = 0x00;               /* ENIRC48M=0: 48 MHz IRC disabled */

    HIRCCR = 0x80;                 /* ENHIRC=1 */

    /* Product waits here without a bound; the poll below gives up instead of
     * hanging the loader. */
    bootloader_clock_poll_init(&poll);
    for (;;) {
        status = bootloader_clock_poll_step(
            &poll, (uint8_t)(HIRCCR & 0x01));   /* HIRCST */
        if (status != BOOTLOADER_CLOCK_PENDING) {
            break;
        }
    }
    if (bootloader_clock_status_ok(status) == 0u) {
        return BOOTLOADER_CLOCK_HIRC_TIMEOUT;
    }

    /* Factory calibration for 40 MHz.  CLKDIV=/4 keeps the core safe while
     * the band changes.  CHIPID18/CHIPID24 are the die's own trim bytes: the
     * product does not validate them and this profile does not invent a
     * sentinel either. */
    CLKDIV = 0x04;
    IRTRIM = CHIPID18;                     /* 40 MHz IRC trim, 44 MHz band */
    VRTRIM = CHIPID24;                     /* VRTRIM of the 44 MHz band */
    IRCBAND = (IRCBAND & 0x3C) | 0x03;     /* USBCKS=00, SEL=11: 44 MHz band */
    CLKDIV = 0x00;                         /* SYSCLK = MCLK/1 */

    HSCLKDIV = 0x00;               /* high-speed peripherals run at SYSCLK */
    TFPU_CLKDIV = 0x00;            /* TFPU runs at SYSCLK (see DMAIR) */
    DMAIR = 0x3E;                  /* TFPU clock source = system clock */

    /* The product writes DIRECT_APP_MCLK_OUTPUT_DIV & 0x7F here, which is 0
     * for the verified configuration: MCLK is not driven onto a pin. */
    MCLKOCR = 0x00;

    /* IAP timing parameter, only after the 40 MHz trim above succeeded.  No
     * IAP command, address, trigger or flash access follows this write. */
    IAP_TPS = (uint8_t)BOOTLOADER_CPU_FREQUENCY_MHZ;

    return BOOTLOADER_CLOCK_OK;
}

uint8_t bootloader_timer_start(bootloader_clock_status_t status)
{
    if (bootloader_clock_status_ok(status) == 0u) {
        return 0u;
    }

    /* TM0PS is an XFR, so EAXFR must be set before writing it.  This does not
     * touch the clock tree; it only enables extended-SFR access. */
    P_SW2 |= 0x80;

    TM0PS = (uint8_t)BOOTLOADER_TIMER_PRESCALER;
    AUXR |= 0x80;                 /* T0x12: timer 0 runs at 1T */
    TMOD &= 0xF0;                 /* GATE=0, C/T=0 */
    TMOD |= 0x01;                 /* mode 1: 16-bit, free-running wrap */
    TH0 = 0;
    TL0 = 0;
    TF0 = 0;
    ET0 = 0;                      /* no timer interrupt in this build */
    TR0 = 1;
    return 1u;
}

uint8_t bootloader_timer_read_raw(uint16_t *raw)
{
    uint8_t high_first;
    uint8_t low;
    uint8_t high_second;
    uint8_t attempt;

    if (raw == 0) {
        return 0u;
    }

    for (attempt = 0u; attempt < BOOTLOADER_TIMER_READ_RETRIES; attempt++) {
        high_first = TH0;
        low = TL0;
        high_second = TH0;
        if (high_first == high_second) {
            *raw = (uint16_t)(((uint16_t)high_first << 8) | (uint16_t)low);
            return 1u;
        }
    }
    return 0u;
}

boot_window_read_result_t bootloader_flash_read(void *context,
                                                uint32_t address,
                                                uint8_t *destination,
                                                uint16_t length)
    ESCUPDATE_C251_REENTRANT
{
    uint8_t volatile far *source;
    uint16_t index;

    /* This validation loop has no per-read state; the policy owns the read
     * status.  C251 reports the standard unused-parameter cast as C138. */
    (void)context;

    if (destination == 0) {
        return BOOT_WINDOW_READ_FAILED;
    }
    if (bootloader_read_range_ok(address, length) == 0u) {
        return BOOT_WINDOW_READ_FAILED;
    }

    /* C251 far pointers are 24-bit (C251 User's Guide, "far").  The range
     * policy above has already proved the 32-bit address fits the 24-bit
     * code space, so this cast cannot silently discard a bank bit for an
     * accepted request.  The explicit byte loop avoids memcpy(), whose
     * 16-bit object-size limit truncates a 32-bit length argument. */
    source = (uint8_t volatile far *)address;
    for (index = 0u; index < length; index++) {
        destination[index] = source[index];
    }
    return BOOT_WINDOW_READ_OK;
}

#endif /* BOOTLOADER_HOST_TEST */
