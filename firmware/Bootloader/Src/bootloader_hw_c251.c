/*
 * bootloader_hw_c251.c
 *
 * Board-level services for the C251 loader.  See bootloader_hw_c251.h for the
 * safe-output state, the CTRL_TX electrical rule and the UART settings.
 *
 * This file is target-only: every statement below reads or writes an MCU
 * register, so nothing here is compiled for the host tests.
 *
 * What this file does NOT prove, and must not be read as proving:
 *
 *   - that the diode-OR on CN3.1 behaves as described.  The open-drain window
 *     is the code's rule, derived from the netlist; no bench measurement of bus
 *     contention or of the return path exists;
 *   - that 500 000 baud 8-O-1 is reached.  The reload value is arithmetic from
 *     the 40 MHz trim, and the trim itself is a static assumption (see
 *     bootloader_validation.h);
 *   - that releasing P1.7 before the stop bit finishes can never truncate a
 *     frame.  The 30 us wait is a margin over the 2 us stop bit, not a
 *     measurement;
 *   - that the gate driver is actually disabled.  bootloader_hw_outputs_are_safe
 *     reads back the port latches only.
 */

#include "bootloader_hw_c251.h"

#ifndef BOOTLOADER_HOST_TEST

#include "mcu.h"

/* ---- Safe output state ---- */

void bootloader_hw_safe_outputs(void)
{
    P35 = 0;
    P3M1 &= (uint8_t)~BOOTLOADER_HW_DRV_ENABLE_MASK;
    P3M0 |= (uint8_t)BOOTLOADER_HW_DRV_ENABLE_MASK;

    P0 &= (uint8_t)~BOOTLOADER_HW_MOSFET_MASK;
    P0M1 &= (uint8_t)~BOOTLOADER_HW_MOSFET_MASK;
    P0M0 |= (uint8_t)BOOTLOADER_HW_MOSFET_MASK;

    /* The PWM blocks can re-drive those pins from their own enable registers,
     * so stopping the counters is part of making the latches above stick.
     * PWMA/PWMB are XFR registers: EAXFR must be set to reach them. */
    P_SW2 |= 0x80u;
    PWMA_ENO = 0u;
    PWMB_ENO = 0u;
    PWMA_CR1 = 0u;
    PWMB_CR1 = 0u;

    /* Comparator off (CMPEN and CMPOE both clear).  B1 is already closed in the
     * product, so this net is a plain GPIO there; clearing the block removes
     * the one remaining way the loader could be re-entered asynchronously. */
    CMPCR1 = 0u;

    /* P4.1 LED push-pull, initially off. */
    P4 &= (uint8_t)~BOOTLOADER_HW_LED_MASK;
    P4M1 &= (uint8_t)~BOOTLOADER_HW_LED_MASK;
    P4M0 |= (uint8_t)BOOTLOADER_HW_LED_MASK;
}

/* ---- UID ---- */

void bootloader_hw_read_uid(uint8_t uid[BOOTLOADER_HW_UID_LEN])
{
    uint8_t index;

    for (index = 0u; index < BOOTLOADER_HW_UID_LEN; index++) {
        uid[index] = CHIPID[index];
    }
}

/* ---- Identification LED ---- */

/* ---- Watchdog ---- */

/* RSTFLAG lives in the extended SFR area, so it needs EAXFR and a far
 * pointer.  Bits are write-1-to-clear; reading them at boot is the only way to
 * tell a watchdog reset from a brown-out one after the fact. */
#define BOOTLOADER_HW_RST_ADDR  0x7EFE99ul
#define BOOTLOADER_HW_RST_LVD   0x10u
#define BOOTLOADER_HW_RST_WDT   0x08u
#define BOOTLOADER_HW_RST_SW    0x04u
#define BOOTLOADER_HW_RST_ROMOV 0x02u
#define BOOTLOADER_HW_RST_EXT   0x01u

/* Blocking blink, used before the scheduler-free main loop exists: the loader
 * hands control to a valid application within milliseconds, so anything queued
 * for the loop never gets shown.  The delay is a loop count, not a calibrated
 * timeout - the only requirement is that a human can count the pulses. */
void bootloader_hw_blink_now(uint8_t toggles)
{
    uint8_t index;
    uint16_t outer;
    uint16_t inner;

    for (index = 0u; index < toggles; index++) {
        P41 = (bit)(P41 ? 0 : 1);
        for (outer = 0u; outer < 120u; outer++) {
            for (inner = 0u; inner < 5000u; inner++) {
                /* deliberate spin: ~250 ms at 40 MHz with WTST = 0 */
            }
        }
    }
    P41 = 1;
}

uint8_t bootloader_hw_take_reset_cause(void)
{
    unsigned char far *rstflag;
    uint8_t rst_flags;
    uint8_t cause;

    /* EAXFR stays set: the UART setup below sets it for the same reason and
     * never clears it, so there is nothing to restore here. */
    P_SW2 |= 0x80u;
    rstflag = (unsigned char far *)BOOTLOADER_HW_RST_ADDR;
    rst_flags = *rstflag;
    /* Deliberately not cleared: the flags accumulate, so a cause that only
     * shows up mid-session can still be read after a deliberate power cycle
     * instead of having to be caught at the instant it happened. */

    /* Ordered by what the bring-up needs to distinguish: a supply dip while a
     * flash command runs looks exactly like a watchdog reset until this
     * register is read. */
    if ((rst_flags & BOOTLOADER_HW_RST_LVD) != 0u) {
        cause = 5u;
    } else if ((rst_flags & BOOTLOADER_HW_RST_WDT) != 0u) {
        cause = 4u;
    } else if ((rst_flags & BOOTLOADER_HW_RST_ROMOV) != 0u) {
        cause = 2u;
    } else if ((rst_flags & BOOTLOADER_HW_RST_SW) != 0u) {
        cause = 3u;
    } else if ((rst_flags & BOOTLOADER_HW_RST_EXT) != 0u) {
        cause = 1u;
    } else {
        cause = 0u;
    }
    return cause;
}

void bootloader_hw_watchdog_relax(void)
{
    /* The application picks the prescaler for its own loop (IWDG_Init() uses
     * PS=100) and EN_WDT cannot be cleared again once set, so the only lever
     * left is the period.  One IAP erase plus a full-page readback can outlast a
     * budget sized for a control loop, and the reset that follows lands in the
     * middle of an ERASE and throws the session away - measured as "BEGIN then
     * ERASE never answers, and the node ID is gone afterwards".  Slow the
     * counter to its longest period before any flash work. */
    if (EN_WDT) {
        WDT_CONTR = (uint8_t)(0x20u | 0x08u | 0x07u);   /* EN_WDT|IDL_WDT|PS=7 */
        CLR_WDT = 1;
    }
}

void bootloader_hw_watchdog_feed(void)
{
    /* CLR_WDT is self-clearing.  Writing it while EN_WDT is clear is harmless,
     * so this needs no branch on whether the previous image enabled the
     * counter; the loader never changes EN_WDT itself. */
    CLR_WDT = 1;
}

/* ---- UART1 on CN3, polled ---- */

void bootloader_hw_uart_init(void)
{
    /* EAXFR must be set for the USARTCR2 write below; do not rely on a caller
     * having left it set, an XFR write silently goes nowhere otherwise. */
    P_SW2 |= 0x80u;
    SCON = BOOTLOADER_HW_UART_SCON;
    AUXR |= (uint8_t)(BOOTLOADER_HW_UART_AUXR_SET
                      | BOOTLOADER_HW_UART_AUXR_START);
    T2L = BOOTLOADER_HW_UART_T2L;
    T2H = BOOTLOADER_HW_UART_T2H;
    USARTCR2 = BOOTLOADER_HW_UART_CR2;

    /* No UART interrupt: the loader polls RI, and EA stays clear. */
    RI = 0;
    TI = 0;

    /* CN3 route; both pins released as high-impedance inputs.  P1IE is left at
     * its reset value (all digital inputs enabled): writing it here makes C251
     * emit an XFR read-modify-write through DR4 whose 24-bit high byte is not
     * re-established for that access, and the measured result was garbage on
     * the shared line while no frame decoded. */
    P_SW1 = (uint8_t)((P_SW1 & BOOTLOADER_HW_UART_S1_MASK)
                      | BOOTLOADER_HW_UART_S1_VALUE);
    P1M1 |= (uint8_t)BOOTLOADER_HW_CN3_MASK;
    P1M0 &= (uint8_t)~BOOTLOADER_HW_CN3_MASK;
    P1 |= (uint8_t)BOOTLOADER_HW_CN3_MASK;
}

uint8_t bootloader_hw_uart_poll_rx(uint8_t *byte)
{
    uint8_t value;

    if (RI == 0) {
        return 0u;
    }
    value = SBUF;
    RI = 0;
    *byte = value;
    return 1u;
}

/* Put P1.7 back into high-impedance input: the at-rest state of CTRL_TX. */
static void bootloader_hw_release_tx(void)
{
    P1M1 |= (uint8_t)BOOTLOADER_HW_TX_PIN_MASK;
    P1M0 &= (uint8_t)~BOOTLOADER_HW_TX_PIN_MASK;
    P1 |= (uint8_t)BOOTLOADER_HW_TX_PIN_MASK;
}

/* Wait `microseconds` counts of the free-running 1 us TMR0.  Returns 0 when the
 * timer cannot be read coherently or the bound is exhausted, which means the
 * tick source is not usable and an elapsed time must not be guessed. */
static uint8_t bootloader_hw_wait_us(uint16_t microseconds)
{
    uint16_t start;
    uint16_t current;
    uint16_t polls;

    if (bootloader_timer_read_raw(&start) == 0u) {
        return 0u;
    }
    polls = 0u;
    for (;;) {
        if (bootloader_timer_read_raw(&current) == 0u) {
            return 0u;
        }
        /* Unsigned 16-bit subtraction: one counter rollover is harmless. */
        if ((uint16_t)(current - start) >= microseconds) {
            return 1u;
        }
        polls++;
        if (polls >= BOOTLOADER_HW_DELAY_POLL_LIMIT) {
            return 0u;
        }
    }
}

uint8_t bootloader_hw_uart_send_frame(const uint8_t *bytes, uint8_t length,
                                      bootloader_timer_t *timer)
{
    uint8_t index;
    uint16_t polls;

    if (timer == 0 || bytes == 0 || length == 0u
        || length > (uint8_t)BOOTLOADER_HW_TX_MAX_BYTES) {
        return 0u;
    }

    EA = 0;

    /* Drive P1.7 for this frame only: open-drain (M1=1, M0=1) pulls the shared
     * CTRL_TX line low without ever driving it high against the other side. */
    P1 |= (uint8_t)BOOTLOADER_HW_TX_PIN_MASK;
    P1M1 |= (uint8_t)BOOTLOADER_HW_TX_PIN_MASK;
    P1M0 |= (uint8_t)BOOTLOADER_HW_TX_PIN_MASK;

    for (index = 0u; index < length; index++) {
        SBUF = bytes[index];
        polls = 0u;
        while (TI == 0) {
            polls++;
            if (polls >= (uint16_t)BOOTLOADER_HW_TI_POLL_LIMIT) {
                /* The byte never finished: do not leave the pin driven. */
                TI = 0;
                bootloader_hw_release_tx();
                return 0u;
            }
        }
        TI = 0;
    }

    /* TI rises at the start of the stop bit, so the last byte is still on the
     * wire.  Wait the frame out before the open-drain driver disappears. */
    if (bootloader_hw_wait_us((uint16_t)BOOTLOADER_HW_STOP_BIT_US) == 0u) {
        bootloader_hw_release_tx();
        return 0u;
    }
    bootloader_hw_release_tx();
    return 1u;
}

/* ---- Diagnostic blink ----
 *
 * P4.1 is owned by the loader and forced low by safe_outputs(), so a counted
 * blink is the only way to report a reason while the bus is the thing under
 * test.  A quarter of a second per toggle makes 1..8 blinks countable.
 */
static uint8_t blink_left;
static uint32_t blink_next_us;

void bootloader_hw_blink(uint8_t toggles)
{
    blink_left = toggles;
    blink_next_us = 0ul;
}

uint8_t bootloader_hw_blink_poll(uint32_t now_us)
{
    if (blink_left == 0u) {
        return 0u;
    }
    if ((uint32_t)(now_us - blink_next_us) < 250000ul) {
        return;
    }
    blink_next_us = now_us;
    blink_left--;
    P41 = (uint8_t)(blink_left & 1u);
    if (blink_left == 0u) {
        /* Steady on is the resting state: any change of the lamp is then a
         * marker, instead of a 1 Hz heartbeat that hides them. */
        P41 = 1;
    }
    return 1u;
}

/* ---- Hand-off quiesce ---- */

void bootloader_hw_quiesce_for_handoff(void)
{
    EA = 0;
    /* The identification LED is loader-owned: leave it off rather than hand an
     * application a lit marker it did not ask for. */
    P41 = 0;
    /* TMR0 first: the application reconfigures it for commutation timing, and
     * a running 1T counter would otherwise keep counting into its setup. */
    TR0 = 0;
    /* UART1 off: SCON mode 0 clears REN, so no start bit can be received, and
     * T2R stops the baud generator. */
    SCON = 0;
    bootloader_hw_release_tx();
    /* DRV_ENABLE stays low across the jump. */
    bootloader_hw_safe_outputs();
}

#endif /* BOOTLOADER_HOST_TEST */
