;------------------------------------------------------------------------------
;  bootloader_vectors.a51
;
;  R2 hardware-vector trampoline table for the C251 bootloader.
;
;  The AI8051U fetches its reset vector at 0xFF0000 and its interrupt entries at
;  the fixed addresses 0xFF0003 + 8n.  Those slots are inside the loader window
;  for every application origin the layout proposal can choose, while an
;  application that links its own table with INTVECTOR(offset) has it at
;  APP_ORIGIN + 3 + 8n, which the hardware never fetches.  This file places one
;  3-byte LJMP at each of the 32 C251 interrupt indices so control reaches the
;  application's own relocated entry.
;
;  Why 32 slots: C251 INTERRUPT(n) accepts n = 0..31, so INTVECTOR can place at
;  most 32 entries (firmware/Mcu/8051u/Src/stc8051u_it.c states the same range).
;  The part exposes further vectors above 31 (P4INT = 41, DMA_UR1T = 50,
;  DMA_UR1R = 51) which C251 cannot encode at all.  This table makes no claim
;  about those; an application that needs one requires a different transfer
;  mechanism.
;
;  Why the operand is APP_ORIGIN_OFFSET + 3 + 8n and nothing else: a C251 LJMP
;  carries a 16-bit address inside the current 64 KiB code bank, so the word
;  written at slot n decodes to APP_ORIGIN + 3 + 8n and changes with n.  Using
;  APP_ORIGIN_OFFSET alone (the CSEG AT / INTVECTOR operand) would send every
;  vector to the application's reset entry instead of to its own handler.
;
;  Why CSEG AT and not SEGMENT CODE AT: CSEG AT takes the 16-bit offset from
;  the CODE class base, which is the form this tree has measured --
;  firmware/BootApp/START251.A51's `CSEG AT 1000H` links `?CO?START251?4` to
;  FF1000H with `OFFS..` relocation.  The same operand shape as INTVECTOR is
;  therefore guaranteed, and no 24-bit arithmetic is involved.  L251 prints
;  each slot as its own `?CO?BOOTLOADER_VECTORS?N` section with a 3-byte span,
;  so a map review can assert the address and the length of every slot.
;
;  The loader itself never executes these slots: it runs with EA clear from
;  reset to the hand-off LJMP and enables no interrupt.  The table exists for
;  the application that runs after the hand-off, and it is loader-window bytes
;  that must be counted in the merged map.
;------------------------------------------------------------------------------

$INCLUDE (Inc\bootloader_layout.inc)

; n = 0   -> 0003H, decoded target APP_ORIGIN + 0003H
                CSEG    AT      0003H
                LJMP    APP_ORIGIN_OFFSET + 0003H

; n = 1   -> 000BH, decoded target APP_ORIGIN + 000BH
                CSEG    AT      000BH
                LJMP    APP_ORIGIN_OFFSET + 000BH

; n = 2   -> 0013H, decoded target APP_ORIGIN + 0013H
                CSEG    AT      0013H
                LJMP    APP_ORIGIN_OFFSET + 0013H

; n = 3   -> 001BH, decoded target APP_ORIGIN + 001BH
                CSEG    AT      001BH
                LJMP    APP_ORIGIN_OFFSET + 001BH

; n = 4   -> 0023H, decoded target APP_ORIGIN + 0023H
                CSEG    AT      0023H
                LJMP    APP_ORIGIN_OFFSET + 0023H

; n = 5   -> 002BH, decoded target APP_ORIGIN + 002BH
                CSEG    AT      002BH
                LJMP    APP_ORIGIN_OFFSET + 002BH

; n = 6   -> 0033H, decoded target APP_ORIGIN + 0033H
                CSEG    AT      0033H
                LJMP    APP_ORIGIN_OFFSET + 0033H

; n = 7   -> 003BH, decoded target APP_ORIGIN + 003BH
                CSEG    AT      003BH
                LJMP    APP_ORIGIN_OFFSET + 003BH

; n = 8   -> 0043H, decoded target APP_ORIGIN + 0043H
                CSEG    AT      0043H
                LJMP    APP_ORIGIN_OFFSET + 0043H

; n = 9   -> 004BH, decoded target APP_ORIGIN + 004BH
                CSEG    AT      004BH
                LJMP    APP_ORIGIN_OFFSET + 004BH

; n = 10  -> 0053H, decoded target APP_ORIGIN + 0053H
                CSEG    AT      0053H
                LJMP    APP_ORIGIN_OFFSET + 0053H

; n = 11  -> 005BH, decoded target APP_ORIGIN + 005BH
                CSEG    AT      005BH
                LJMP    APP_ORIGIN_OFFSET + 005BH

; n = 12  -> 0063H, decoded target APP_ORIGIN + 0063H
                CSEG    AT      0063H
                LJMP    APP_ORIGIN_OFFSET + 0063H

; n = 13  -> 006BH, decoded target APP_ORIGIN + 006BH
                CSEG    AT      006BH
                LJMP    APP_ORIGIN_OFFSET + 006BH

; n = 14  -> 0073H, decoded target APP_ORIGIN + 0073H
                CSEG    AT      0073H
                LJMP    APP_ORIGIN_OFFSET + 0073H

; n = 15  -> 007BH, decoded target APP_ORIGIN + 007BH
                CSEG    AT      007BH
                LJMP    APP_ORIGIN_OFFSET + 007BH

; n = 16  -> 0083H, decoded target APP_ORIGIN + 0083H
                CSEG    AT      0083H
                LJMP    APP_ORIGIN_OFFSET + 0083H

; n = 17  -> 008BH, decoded target APP_ORIGIN + 008BH
                CSEG    AT      008BH
                LJMP    APP_ORIGIN_OFFSET + 008BH

; n = 18  -> 0093H, decoded target APP_ORIGIN + 0093H
                CSEG    AT      0093H
                LJMP    APP_ORIGIN_OFFSET + 0093H

; n = 19  -> 009BH, decoded target APP_ORIGIN + 009BH
                CSEG    AT      009BH
                LJMP    APP_ORIGIN_OFFSET + 009BH

; n = 20  -> 00A3H, decoded target APP_ORIGIN + 00A3H
                CSEG    AT      00A3H
                LJMP    APP_ORIGIN_OFFSET + 00A3H

; n = 21  -> 00ABH, decoded target APP_ORIGIN + 00ABH
                CSEG    AT      00ABH
                LJMP    APP_ORIGIN_OFFSET + 00ABH

; n = 22  -> 00B3H, decoded target APP_ORIGIN + 00B3H
                CSEG    AT      00B3H
                LJMP    APP_ORIGIN_OFFSET + 00B3H

; n = 23  -> 00BBH, decoded target APP_ORIGIN + 00BBH
                CSEG    AT      00BBH
                LJMP    APP_ORIGIN_OFFSET + 00BBH

; n = 24  -> 00C3H, decoded target APP_ORIGIN + 00C3H
                CSEG    AT      00C3H
                LJMP    APP_ORIGIN_OFFSET + 00C3H

; n = 25  -> 00CBH, decoded target APP_ORIGIN + 00CBH
                CSEG    AT      00CBH
                LJMP    APP_ORIGIN_OFFSET + 00CBH

; n = 26  -> 00D3H, decoded target APP_ORIGIN + 00D3H
                CSEG    AT      00D3H
                LJMP    APP_ORIGIN_OFFSET + 00D3H

; n = 27  -> 00DBH, decoded target APP_ORIGIN + 00DBH
                CSEG    AT      00DBH
                LJMP    APP_ORIGIN_OFFSET + 00DBH

; n = 28  -> 00E3H, decoded target APP_ORIGIN + 00E3H
                CSEG    AT      00E3H
                LJMP    APP_ORIGIN_OFFSET + 00E3H

; n = 29  -> 00EBH, decoded target APP_ORIGIN + 00EBH
                CSEG    AT      00EBH
                LJMP    APP_ORIGIN_OFFSET + 00EBH

; n = 30  -> 00F3H, decoded target APP_ORIGIN + 00F3H
                CSEG    AT      00F3H
                LJMP    APP_ORIGIN_OFFSET + 00F3H

; n = 31  -> 00FBH, decoded target APP_ORIGIN + 00FBH
                CSEG    AT      00FBH
                LJMP    APP_ORIGIN_OFFSET + 00FBH

; ---------------------------------------------------------------------------
;  Stack
;
;  The loader links no C251 startup module, so the linker synthesised the
;  default 100H ?STACK and the deepest maintenance chain overflowed it: the
;  VERIFY commit needs ~340 bytes, and the overflow landed in the maintenance
;  adapter's file-scope EDATA (Ready/Node/gate), after which every maintenance
;  frame was ignored while provisioning kept working.  Declaring the segment
;  here replaces the default with one that fits every measured chain.
;
                ?STACK  SEGMENT EDATA
                RSEG    ?STACK
                DS      200H

                END
