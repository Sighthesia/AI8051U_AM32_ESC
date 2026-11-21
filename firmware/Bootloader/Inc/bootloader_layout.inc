;------------------------------------------------------------------------------
;  bootloader_layout.inc
;
;  The one layout constant the A251 sources need: the application's base
;  offset inside the 64 KiB code bank.
;
;  Why an include file and not the C header: A251 cannot read a C header, and
;  the R2 trampoline table (bootloader_vectors.a51) and the hand-off LJMP
;  (bootloader_handoff.a51) must name exactly the offset the C code uses.
;
;  Why an OFFSET and not the absolute address: CSEG AT and the C251
;  INTVECTOR(...) control both take a 16-bit offset from the CODE class base,
;  which is 0xFF0000 in every linked map of this tree.  The operand written at
;  a hardware slot must therefore be APP_ORIGIN_OFFSET + 3 + 8n, not the
;  24-bit absolute address.  ESCUPDATE_APP_ORIGIN is 0x00FF1000, so the offset
;  is 1000H.
;
;  This file is NOT a place to change the application origin.  Moving it is a
;  shared two-repository contract that first needs the merged C251 loader
;  measurement recorded in firmware/Bootloader/LOADER_WINDOW_CAPACITY.md and
;  LOADER_LAYOUT_PROPOSAL.md; until then this value must stay equal to
;  ESCUPDATE_APP_ORIGIN - 0xFF0000.
;
;  Include path: A251 resolves $INCLUDE relative to the directory µVision runs
;  it in, which is this project's directory (firmware/Bootloader).  The two
;  consumers are in Src/ and therefore include "Inc\bootloader_layout.inc".
;------------------------------------------------------------------------------

APP_ORIGIN_OFFSET       EQU     1000H
