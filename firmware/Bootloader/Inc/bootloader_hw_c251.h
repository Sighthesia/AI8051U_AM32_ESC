/*
 * bootloader_hw_c251.h
 *
 * Board-level services the C251 loader needs that no existing product module
 * provides safely for a loader:
 *
 *   - a safe-output state for the six MOSFET gates and the gate-driver enable,
 *     reached without starting the motor stack;
 *   - the CHIPID UID bytes the maintenance handshake compares;
 *   - a polled UART1 on the CN3 pins, including the one electrical rule the
 *     product's UART driver does not implement for the loader;
 *   - a quiesce step that hands a quiet device to the application.
 *
 * Why the product's firmware/Mcu/8051u/Src/uart.c is not reused: it installs a
 * UART1 receive interrupt under ESC_BUS_EXTERNAL_RX, drives the ESC Bus ring
 * buffer, and leaves P1.7 configured by whichever route is compiled in.  The
 * loader must enable no interrupt at all (EA stays clear from reset to the
 * hand-off) and must drive P1.7 only for the duration of one frame.  Those two
 * rules cannot be expressed as a flag on that driver, so this module is written
 * independently for the loader.
 *
 * CTRL_TX electrical rule (CN3.1 / P1.7):
 *
 *   P1.7 leaves the MCU through a 33 ohm resistor into the cathode of a
 *   BAT54WS whose other side is the flight controller's transmit line.  The two
 *   MCUs share one wire through that diode-OR.  Driving P1.7 push-pull would
 *   fight the other driver whenever the flight controller transmits, so:
 *
 *     - at rest, and again immediately after a frame, P1.7 is a
 *       high-impedance input (P1M1=1, P1M0=0): it neither drives nor loads;
 *     - only while this loader is sending a frame is P1.7 an open-drain output
 *       (P1M1=1, P1M0=1), which can pull the line low but can never pull it
 *       high against the other side.
 *
 *   Note the asymmetry with the receive pin: P1.7 is also the UART1 TXD pin,
 *   so the open-drain window is what makes polled transmission possible without
 *   a permanently driven pin.  Nothing in this module proves the resulting
 *   bus behaviour on hardware; see the header of bootloader_hw_c251.c.
 *
 * UART settings: 500 000 baud, 9-bit frame with odd parity (SCON mode 3 plus
 * USARTCR2 parity enable), i.e. 8-O-1, timer 2 as the baud generator at 1T --
 * the same frame format the product's UART1_Init applies, which is also why the
 * ESC Bus protocol document's 8N1 wording is still an open mismatch.
 *
 * Nothing here is compiled for the host tests: every function touches an MCU
 * register.
 */

#ifndef BOOTLOADER_HW_C251_H
#define BOOTLOADER_HW_C251_H

#include "bootloader_validation.h"
#include "escbus.h"

/* ---- Safe output state ---- */

/* DRV_ENABLE is P3.5 (firmware/Inc/targets.h). */
#define BOOTLOADER_HW_DRV_ENABLE_MASK   0x20u
/* The six low-side/high-side gate signals are P0.0..P0.5. */
#define BOOTLOADER_HW_MOSFET_MASK       0x3Fu

/* Counted diagnostic blink on P4.1; the loader owns the pin. */
void bootloader_hw_blink(uint8_t toggles);
uint8_t bootloader_hw_blink_poll(uint32_t now_us);
/* CN3 uses P1.6 (RX) and P1.7 (TX) together. */
#define BOOTLOADER_HW_CN3_MASK          0xC0u
#define BOOTLOADER_HW_TX_PIN_MASK       0x80u

/*
 * Identification LED: P4.1 (targets.h STATUS_LED_PIN, LED1 via R25 to GND).
 * Push-pull, high = ON.  The pin is CMPO_2 in the reference design and only an
 * ordinary GPIO once the comparator is off, which bootloader_hw_safe_outputs()
 * already guarantees.
 */
#define BOOTLOADER_HW_LED_MASK          0x02u

/* ---- UID ---- */

#define BOOTLOADER_HW_UID_LEN           7u

/* ---- UART1 on CN3 ---- */

#define BOOTLOADER_HW_UART_BAUD         500000ul
/* Mode 3: 9-bit frame, variable baud, receive enabled. */
#define BOOTLOADER_HW_UART_SCON         0xD0u
/* S1BRT (timer 2 is the baud generator) + T2x12 (timer 2 at 1T). */
#define BOOTLOADER_HW_UART_AUXR_SET     0x05u
/* 0x10000 - 40 000 000 / 4 / 500 000 = 0xFFEC. */
#define BOOTLOADER_HW_UART_T2L          0xECu
#define BOOTLOADER_HW_UART_T2H          0xFFu
/* T2R: start timer 2. */
#define BOOTLOADER_HW_UART_AUXR_START   0x10u
/* Parity enable plus odd parity: the 9th bit carries odd parity (8-O-1). */
#define BOOTLOADER_HW_UART_CR2          0x06u
/* S1_S = 10 selects the P1.6 RX / P1.7 TX route (CN3). */
#define BOOTLOADER_HW_UART_S1_MASK      0x3Fu
#define BOOTLOADER_HW_UART_S1_VALUE     0x80u

/* ---- Timing bounds ---- */

/*
 * Bound on the polled TI wait for one byte.  One byte is 22 us at 500 000 baud;
 * a loop iteration is a handful of clocks at 40 MHz, so this bound is more than
 * an order of magnitude larger than one byte and still finite.  Exceeding it
 * means the UART is not running, which is a failure, not something to wait out.
 */
#define BOOTLOADER_HW_TI_POLL_LIMIT     4096u

/*
 * Stop-bit settling after the last TI.  TI is raised at the start of the stop
 * bit, so the last byte is still on the wire when the transmit poll returns.
 * Two microseconds are the nominal stop bit; this is a deliberate margin, and
 * it is the reason the pin is not released on the TI edge.
 */
#define BOOTLOADER_HW_STOP_BIT_US       30u

/* Bound on one microsecond wait.  A 30 us wait needs well under a tenth of
 * this; reaching the bound means TMR0 is not counting. */
#define BOOTLOADER_HW_DELAY_POLL_LIMIT  4096ul

#define BOOTLOADER_HW_TX_MAX_BYTES      ESCBUS_MAX_FRAME

#ifndef BOOTLOADER_HOST_TEST
/*
 * Force every motor-side output to a non-driving state and stop the blocks
 * that could override the port latches: DRV_ENABLE low, all six gate signals
 * low, both PWM counter blocks and their pin enables off, comparator off.
 * Interrupts are cleared first and stay clear.  Idempotent.
 */
void bootloader_hw_safe_outputs(void);


/*
 * Copy the seven factory CHIPID bytes into `uid`.  A null pointer is ignored.
 * An all-zero CHIPID is possible only on a part that does not respond, and the
 * maintenance gate refuses an all-zero identity on its own.
 */
void bootloader_hw_read_uid(uint8_t uid[BOOTLOADER_HW_UID_LEN]);

/*
 * Drive the identification LED (P4.1) push-pull: 1 = on, 0 = off.  This pin is
 * never part of the motor-side safe state, so it is not touched by
 * bootloader_hw_safe_outputs().
 */

/*
 * Clear the watchdog counter.
 *
 * The application starts the watchdog with a ~315 ms budget at 40 MHz
 * (direct_app.c IWDG_Init, DirectApp README 5.6).  The loader is entered by a
 * software reset from that application and cannot assume the counter stopped:
 * one maintenance session outlives the budget several times over (the
 * application erase alone is one flash command per 512-byte page, and the
 * flight controller's next request waits for a ground-station round trip).
 * A reset in the middle of a session destroys the mailbox-backed handshake and
 * the node then answers the next request with ERR_STATE.
 *
 * Only the loader's own loops feed the counter; nothing else in
 * firmware/Bootloader/ writes WDT_CONTR.  A parked loader deliberately stops
 * feeding, so a watchdog that is running still recovers a parked boot.
 */
void bootloader_hw_blink_now(uint8_t toggles);
uint8_t bootloader_hw_take_reset_cause(void);
void bootloader_hw_watchdog_relax(void);
void bootloader_hw_watchdog_feed(void);

/*
 * Configure UART1 for 500 000 baud 8-O-1 on CN3, polled, with no interrupt
 * enabled, and release both CN3 pins as high-impedance inputs.
 */
void bootloader_hw_uart_init(void);

/*
 * Poll for one received byte.  Returns 1 and writes *byte when a byte was
 * available, 0 otherwise.  Never blocks.
 */
uint8_t bootloader_hw_uart_poll_rx(uint8_t *byte);

/*
 * Transmit one complete frame with polled TI, holding P1.7 in open-drain only
 * for the duration of the frame and returning it to high-impedance before
 * returning.
 *
 * `timer` must be the caller's running TMR0 accumulator: it is the proof that
 * a 1 us tick exists, without which the stop-bit delay cannot be measured, and
 * a null pointer therefore refuses the frame.  The accumulator itself is not
 * advanced here.
 *
 * Returns 1 only when every byte was handed to SBUF, TI was observed for each
 * one, and the stop-bit delay elapsed.  Any failure releases the pin and
 * returns 0; a partially transmitted frame is possible in that case and the
 * caller must treat it as a failed send.
 */
uint8_t bootloader_hw_uart_send_frame(const uint8_t *bytes, uint8_t length,
                                      bootloader_timer_t *timer);

/*
 * Put every loader-owned peripheral back to a state the application does not
 * have to repair: interrupts off, TMR0 stopped, UART1 off with its baud
 * generator stopped, P1.7 released, IAP disabled, DRV_ENABLE still low.  This
 * runs immediately before bootloader_handoff_jump().
 */
void bootloader_hw_quiesce_for_handoff(void);
#endif

#endif /* BOOTLOADER_HW_C251_H */
