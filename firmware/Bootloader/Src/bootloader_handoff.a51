;------------------------------------------------------------------------------
;  bootloader_handoff.a51
;
;  The single control transfer from the C251 loader into the application.
;
;  Export name: the C251 compiler does not call `bootloader_handoff_jump`; it
;  calls the public symbol `bootloader_handoff_jump?_`, which is the name form
;  every C function has in a linked map of this tree (for example
;  `bootloader_clock_init?_` in
;  firmware/Bootloader/Listings/Bootloader/AI8051U_Bootloader.map and the
;  generated call `LCALL bootloader_clock_init?_` in
;  .../bootloader_main.lst).  The C side declares the ordinary prototype in
;  bootloader_handoff.h and gets exactly this symbol.
;
;  What it does, and only this:
;
;     CLR  EA        interrupts stay off across the transfer, so no loader
;                    vector or loader ISR can run after the application's
;                    reset code has started clearing its own state.
;     LJMP APP_ORIGIN_OFFSET
;                    jump to the application's own reset LJMP at APP_ORIGIN,
;                    never into the middle of an image.
;
;  What it deliberately does NOT do:
;
;   - It does not reload SP.  The application's own startup (its START251)
;     resets the stack; a loader-chosen SP value would be a second, unproven
;     contract between two independently linked images.
;   - It does not touch IAP, UART, timers or port modes.  The caller quiesces
;     those first (bootloader_hw_quiesce_for_handoff), because a jump helper
;     that also reconfigures hardware hides which side owns each register.
;   - It never returns, so it is not called as a function that can fail.
;
;  The operand is the 16-bit offset from the CODE class base, exactly like
;  the reset vector the hardware fetches.  It is the same value the
;  trampoline table uses as its base, from bootloader_layout.inc.
;------------------------------------------------------------------------------

$INCLUDE (Inc\bootloader_layout.inc)

; Serial/interrupt enable bit, IE.7.  Declared here rather than relying on an
; assembler SFR include, so this file is self-contained.
EA                      BIT     0AFH

?PR?BOOTLOADER_HANDOFF?BOOTLOADER_HANDOFF SEGMENT CODE
                        RSEG    ?PR?BOOTLOADER_HANDOFF?BOOTLOADER_HANDOFF
                        PUBLIC  bootloader_handoff_jump?_

bootloader_handoff_jump?_:
                        CLR     EA
                        LJMP    APP_ORIGIN_OFFSET

                        END
