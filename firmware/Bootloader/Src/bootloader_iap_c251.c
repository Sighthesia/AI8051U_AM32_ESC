/*
 * bootloader_iap_c251.c
 *
 * Physical C251 IAP backend.  See bootloader_iap_c251.h for the hardware
 * rules and the register sequence.  The range helper is compiled for the host
 * tests as well; the register half exists only in the C251 target.
 *
 * This file writes no manifest, encodes no frame and performs no transport,
 * jump or reset.  It never erases or programs outside
 * [ESCUPDATE_APP_ORIGIN, BOOTLOADER_IAP_PROTECTED_START).
 */

#include "bootloader_iap_c251.h"

uint8_t bootloader_iap_c251_write_range_ok(uint32_t address, uint32_t length)
{
    uint32_t end;

    if (length == 0ul) {
        return 0u;
    }
    /* Only the EEPROM data area is erasable or programmable, and it is the
     * top BOOTLOADER_IAP_C251_EEPROM_BYTES of flash.  Below it is the loader
     * itself, reachable only through a full-chip ISP. */
    if (address < BOOTLOADER_IAP_C251_EEPROM_BASE) {
        return 0u;
    }
    /* 32-bit addition: a request that wraps must be refused, not truncated
     * to 24 bits. */
    end = address + length;
    if (end < address) {
        return 0u;
    }
    /* Upper end is exclusive.  This single comparison also refuses every
     * address at or above 0x01000000, because such a range always ends above
     * the protected start. */
    if (end > 0x01000000ul) {
        return 0u;
    }
    /* The node identity page at 0xFFFA00 must never be written: an IAP erase
     * there stopped this part until a power cycle, and the node number lives in
     * RAM for the session instead.  Refuse any range that overlaps it. */
    if (address < 0x00FFFC00ul && end > 0x00FFFA00ul) {
        return 0u;
    }
    return 1u;
}

#ifndef BOOTLOADER_HOST_TEST

#include "mcu.h"

/* Return the IAP block to its idle, disabled state.  Called after every
 * command, successful or not, so a rejected command cannot leave the
 * controller armed for the next one. */
static void bootloader_iap_c251_disable(void)
{
    /* IAPEN is one bit of IAP_CONTR and the low five bits are the IAP wait-time
     * field the system left for this clock.  Writing the whole byte (0x80 to
     * enable, 0 to disable) clears that field, and the product's proven
     * save_flash_nolib() only ever touches the bit. */
    IAPEN = 0;
    IAP_CMD = 0;
    IAP_TRIG = 0;
}

/* Start one command with a 24-bit address already loaded.  The four NOPs are
 * the manual's settling requirement after the trigger handshake. */
static void bootloader_iap_c251_trigger(void)
{
    IAP_TRIG = BOOTLOADER_IAP_C251_TRIGGER_1;
    IAP_TRIG = BOOTLOADER_IAP_C251_TRIGGER_2;
    _nop_();
    _nop_();
    _nop_();
    _nop_();
}

/* Poll CMD_FAIL after a trigger, the way the product's proven settings
 * writer does (eeprom.c: iap_wait_command()), but with the bound the manual
 * requires: CMD_FAIL is sticky and only software clears it, so an unbounded
 * wait never terminates on a rejected command.  A nonzero return means the
 * controller did not clear the flag inside BOOTLOADER_IAP_C251_FAIL_POLLS and
 * the command is reported as failed. */
static uint8_t bootloader_iap_c251_wait_command(void)
{
    uint16_t polls;

    polls = 0u;
    while (CMD_FAIL != 0) {
        polls++;
        if (polls >= (uint16_t)BOOTLOADER_IAP_C251_FAIL_POLLS) {
            return 0u;
        }
    }
    return 1u;
}

/* The IAP registers take the offset inside the EEPROM data area; manual 18.3.
 * ADDRE stays zero because that area is at most 64 K. */
static void bootloader_iap_c251_set_address(uint32_t address)
{
    const uint32_t offset = address - BOOTLOADER_IAP_C251_EEPROM_BASE;
    IAP_ADDRE = 0u;
    IAP_ADDRH = (uint8_t)(offset >> 8);
    IAP_ADDRL = (uint8_t)offset;
}

static uint8_t bootloader_iap_c251_erase_page(void *context,
                                             uint32_t page_address)
    ESCUPDATE_C251_REENTRANT
{
    uint8_t completed;

    /* C251 reports the standard unused-parameter cast as C138. */
    (void)context;

    EA = 0;
    if ((page_address & (BOOTLOADER_IAP_C251_PAGE_BYTES - 1ul)) != 0ul) {
        return BOOTLOADER_IAP_STEP_GUARD;
    }
    if (bootloader_iap_c251_write_range_ok(page_address,
                                          BOOTLOADER_IAP_C251_PAGE_BYTES)
        == 0u) {
        return BOOTLOADER_IAP_STEP_GUARD;
    }

    /* Byte-for-byte the order of the product's proven save_flash_nolib():
     * IAP_ENABLE() -> CMD_FAIL = 0 -> IAP_ERASE() -> address -> trigger.  The
     * sticky flag is cleared *before* the command register is written, exactly
     * as eeprom.c does; any other order is a guess. */
    IAPEN = 1;
    CMD_FAIL = 0;
    IAP_CMD = BOOTLOADER_IAP_C251_CMD_ERASE;
    bootloader_iap_c251_set_address(page_address);
    bootloader_iap_c251_trigger();
    /* CMD_FAIL set after the trigger is the controller rejecting the command;
     * a flag that never clears inside the bound means it did not finish. */
    if (CMD_FAIL != 0) {
        bootloader_iap_c251_disable();
        return BOOTLOADER_IAP_STEP_ERASE_REJECTED;
    }
    completed = bootloader_iap_c251_wait_command();
    bootloader_iap_c251_disable();
    if (completed == 0u) {
        return BOOTLOADER_IAP_STEP_ERASE_TIMEOUT;
    }
    return BOOTLOADER_IAP_STEP_OK;
}

/* ~1 ms at 40 MHz: a loop count, not a calibrated delay, and only used where a
 * flash operation has just finished. */
static void bootloader_iap_c251_settle(void)
{
    uint16_t outer;
    uint16_t inner;

    for (outer = 0u; outer < 20u; outer++) {
        for (inner = 0u; inner < 1000u; inner++) {
            /* deliberate spin */
        }
    }
}

static uint8_t bootloader_iap_c251_program(void *context, uint32_t address,
                                           const uint8_t *bytes,
                                           uint16_t length)
    ESCUPDATE_C251_REENTRANT
{
    uint16_t index;
    uint8_t completed;
    uint32_t current;

    (void)context;

    EA = 0;
    if (bytes == 0 || length == 0u) {
        return BOOTLOADER_IAP_STEP_GUARD;
    }
    if (bootloader_iap_c251_write_range_ok(address, (uint32_t)length) == 0u) {
        return BOOTLOADER_IAP_STEP_GUARD;
    }

    IAPEN = 1;
    IAP_CMD = BOOTLOADER_IAP_C251_CMD_PROGRAM;
    for (index = 0u; index < length; index++) {
        current = address + (uint32_t)index;
        /* One program command blocks the core for milliseconds; a 22-byte
         * chunk is long enough to outlast the counter the application left
         * running, and the reset arrives while the flight controller is already
         * waiting on the answer. */
        if (bootloader_iap_watchdog_feed != 0) {
            bootloader_iap_watchdog_feed();
        }
        CMD_FAIL = 0;
        bootloader_iap_c251_set_address(current);
        IAP_DATA = bytes[index];
        bootloader_iap_c251_trigger();
        completed = bootloader_iap_c251_wait_command();
        if (completed == 0u) {
            /* A durable prefix must never be reported as a completed write:
             * stop here and fail, so bootloader_iap.c's readback disagrees
             * with the request instead of trusting a partial program. */
            bootloader_iap_c251_disable();
            return BOOTLOADER_IAP_STEP_PROGRAM_FAILED;
        }
    }
    bootloader_iap_c251_disable();
    /* The command-complete flag clears before the cell has finished settling,
     * and the caller reads the block back immediately to compare.  A few
     * microseconds of margin here is the difference between a random
     * PROGRAM_READBACK failure in the middle of an image and a clean write. */
    bootloader_iap_c251_settle();
    return BOOTLOADER_IAP_STEP_OK;
}

static uint8_t bootloader_iap_c251_read(void *context, uint32_t address,
                                        uint8_t *bytes, uint16_t length)
    ESCUPDATE_C251_REENTRANT
{
    const uint8_t volatile far *source;
    uint16_t index;

    (void)context;

    if (bytes == 0) {
        return 0u;
    }
    if (bootloader_iap_flash_range_ok(address, (uint32_t)length) == 0u) {
        return 0u;
    }

    /* C251 far pointers are 24-bit, and the range policy above proved the
     * 32-bit address fits the 24-bit code space, so this cast cannot discard
     * a bank bit for an accepted request.  The explicit byte loop avoids
     * memcpy(), whose 16-bit object-size limit would truncate the length. */
    source = (const uint8_t volatile far *)address;
    for (index = 0u; index < length; index++) {
        bytes[index] = source[index];
    }
    return 1u;
}

static const bootloader_iap_flash_t bootloader_iap_c251_ops = {
    0,
    bootloader_iap_c251_erase_page,
    bootloader_iap_c251_program,
    bootloader_iap_c251_read
};

const bootloader_iap_flash_t *bootloader_iap_c251_flash_ops(void)
{
    return &bootloader_iap_c251_ops;
}

#endif /* BOOTLOADER_HOST_TEST */
