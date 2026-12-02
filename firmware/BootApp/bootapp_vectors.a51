;------------------------------------------------------------------------------
;  bootapp_vectors.a51
;
;  Interrupt vector table of the standalone application image.
;
;  The AI8051U fetches the reset vector at 0xFF0000 and takes interrupt n at
;  the fixed address 0xFF0003 + 8n.  Those addresses are absolute: whatever
;  byte sits there is executed, whether or not anybody meant it as code.
;
;  Why this file exists
;  --------------------
;  While the application lived behind the archived loader, the loader emitted
;  32 trampolines at 0xFF0003 + 8n, so the application's own entries were only
;  reachable through them.  The deployed image is now the whole firmware
;  (``firmware/BootApp/START251.A51`` links the reset ``LJMP`` at 0xFF0000 and
;  nothing else at the code-bank base), and L251 filled every slot it had no
;  section for with ordinary relocatable code.  In the image measured before
;  this file existed the map read
;
;      FF0003  ?PR?BOOTLOADER_SOFT_RESET  CLR EA / MOV / SJMP $   (vector 0)
;      FF000B  ?PR?IV?1                   T0                      (vector 1)
;      FF0023  ?PR?IV?4                   UART1                   (vector 4)
;      FF00A3  ?PR?IV?20                  TMR4                    (vector 20)
;      FF00AB  ?PR?IV?21                  CMP                     (vector 21)
;      FF00AE  ?PR?ESCBUS_FINISH          ordinary code to FF01FF
;
;  so vectors 0, 2, 3, 5..19, 22..31, 32.. had no entry at all.  Any enabled
;  interrupt without a handler therefore jumped into the middle of a function.
;  Measured on the bench with the power stage enabled: the ESC entered an
;  endless reset loop (the start-up tune repeated, the motor never turned).
;
;  Why NOINTVECTOR and no INTVECTOR
;  --------------------------------
;  For every ``void f(void) INTERRUPT(n)`` the C251 compiler emits its own
;  three-byte entry in a ``?PR?IV?n`` section at ``INTVECTOR + 3 + 8n``.  Two
;  absolute sections at one address is an overlap, so the compiler's vector
;  generation is disabled for this target with the ``NOINTVECTOR`` control
;  (``firmware/BootApp/AI8051U_BootApp.uvproj``, and the same control in the
;  project ``build_release_images.py`` generates).  C251 rejects
;  ``INTVECTOR(...)`` and ``NOINTVECTOR`` together ("RESPECIFIED OR
;  CONFLICTING CONTROL"), and with vector generation off ``INTVECTOR`` is dead
;  configuration anyway, so it is gone: this file, not a compiler switch, is
;  what places the table.  The ISR bodies keep their ``INTERRUPT(n)``
;  attribute, so they still save the interrupt frame, honour ``USING`` and
;  return with ``RETI``; only the compiler's jump to them is replaced.
;
;  Why the slots are named ?PR?IV?n
;  --------------------------------
;  It is the vocabulary the rest of the tree already reads: the map checks in
;  ``firmware/Bootloader/tools/verify_boot_profiles.py`` find the table through
;  ``?PR?IV?<n>`` at ``APP_ORIGIN + 3 + 8n``, and one slot is one map row of
;  exactly eight bytes, so the map review can assert address and length of
;  every slot instead of trusting this comment.  Only the relocation column
;  changes, ``OFFS..`` (linker-placed, compiler-generated) to ``AT..``
;  (absolute, from this file).
;
;  The operand of ``SEGMENT CODE AT`` is a full 24-bit address, so every slot
;  is written ``AT 0FFxxxxH`` and not ``AT xxxxH``: the four-digit form is a
;  bank offset, which is what ``CSEG AT`` takes, and L251 rejects it here with
;  "ERROR L107: ADDRESS SPACE OVERFLOW" because the offset is below the CODE
;  class base.  ``START251.A51`` writes its identity record the same way
;  (``SEGMENT CODE AT 0FF0200H``).
;
;  Why an LJMP to the C handler and not the handler itself in the slot
;  -------------------------------------------------------------------
;  The hardware entry has eight bytes per vector; the C body does not fit and
;  does not have to.  ``LJMP ?PR?...`` is three bytes, and the rest of the slot
;  is padding that no entry can reach.  The symbol an ``INTERRUPT(n)`` function
;  is published under is its upper-cased name with a ``?_`` suffix -- C251
;  marks a mixed-case C name case-sensitive that way, so ``escbusUartISR`` is
;  ``ESCBUSUARTISR?_`` and the segment is ``?PR?ESCBUSUARTISR?_?UART``.  L251
;  resolves it, and an image that enables a handler this file does not list
;  fails to link (undefined external) rather than silently keeping the RETI
;  stub: a missing handler must be a build error, because the failure mode it
;  hides is an interrupt that never runs.
;
;  Why 63 slots and not more
;  -------------------------
;  Slot n spans ``0xFF0003 + 8n .. 0xFF000A + 8n``.  Slot 62 therefore ends at
;  0xFF01FA, and slot 63 would start at 0xFF01FB and run over the 16-byte G6
;  identity record that ``START251.A51`` places at ``0xFF0200``.  The record
;  stays where the image contract puts it, so the table stops at vector 62.
;  ``firmware/Mcu/8051u/Inc/STC8051U.H`` also names vectors 63..73
;  (DMA_I2ST = 63 .. DMA_PWMAR = 73) whose slots are at or above 0xFF01FB;
;  this firmware enables none of them (no source under ``firmware/`` sets an
;  enable bit for them), and an image that ever needs one has to move the
;  identity record rather than squeeze a ninth byte into this window.
;
;  What an entry does here
;  -----------------------
;  Slot 1  -> TMR0_ISR     timer 0, PeriodElapsedCallback
;  Slot 4  -> escbusUartISR ESC Bus receive (the CN3.2 route)
;  Slot 20 -> TMR4_ISR     the 10 kHz control loop
;  Slot 21 -> CMP_ISR      comparator zero cross (Direct App, B1 closed)
;  Every other slot is a single ``RETI``.  An interrupt nobody handles returns
;  immediately instead of running into the neighbouring entry; it still means
;  an enable bit was left on without a handler, which the release-image check
;  refuses for the four vectors this port enables.
;
;  ESC_VECTOR_HANDLERS
;  -------------------
;  The maintenance-only profile ``AI8051U_BootApp.uvproj`` links no ISR source
;  and enables no interrupt (its validators refuse both), so it cannot resolve
;  the four symbols above; it passes ``DEFINE(ESC_VECTOR_HANDLERS=0)`` in the
;  A251 controls and gets an all-RETI table of the same shape.  The default is
;  1, which is the fail-closed direction: forgetting the switch in an image
;  that does have handlers is a link error, never a silently dead interrupt.
;  Only the four handler slots carry both forms, selected by the preprocessor,
;  and either branch fills exactly eight bytes.
;
;  Bytes: each slot is exactly 8 bytes, LJMP (3) + 5 or RETI (1) + 7 of
;  padding.  The padding is 0xFF -- the erased-flash value, deliberately not a
;  plausible opcode -- and is unreachable from the slot's first byte.  The
;  last segment fills 0xFF01FB..0xFF01FF so the whole window
;  ``[0xFF0003, 0xFF0200)`` is absolute and L251 has no gap left to place an
;  ordinary function in.
;------------------------------------------------------------------------------

#ifndef ESC_VECTOR_HANDLERS
#define ESC_VECTOR_HANDLERS 1
#endif

#if ESC_VECTOR_HANDLERS
        EXTRN   CODE (TMR0_ISR?_, ESCBUSUARTISR?_, TMR4_ISR?_, CMP_ISR?_)
#endif

; vector 0  INT0     0xFF0003  external interrupt 0
?PR?IV?0      SEGMENT CODE AT 0FF0003H
                RSEG    ?PR?IV?0
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 1  TMR0     0xFF000B  timer 0 - PeriodElapsedCallback, TMR0_ISR (stc8051u_it.c)
?PR?IV?1      SEGMENT CODE AT 0FF000BH
                RSEG    ?PR?IV?1
#if ESC_VECTOR_HANDLERS
                LJMP    TMR0_ISR?_          ; 3 bytes, body in the C source
                DB      0FFH,0FFH,0FFH,0FFH,0FFH
#else
                RETI                         ; ESC_VECTOR_HANDLERS=0
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH
#endif

; vector 2  INT1     0xFF0013  external interrupt 1
?PR?IV?2      SEGMENT CODE AT 0FF0013H
                RSEG    ?PR?IV?2
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 3  TMR1     0xFF001B  timer 1
?PR?IV?3      SEGMENT CODE AT 0FF001BH
                RSEG    ?PR?IV?3
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 4  UART1    0xFF0023  ESC Bus receive, escbusUartISR (uart.c)
?PR?IV?4      SEGMENT CODE AT 0FF0023H
                RSEG    ?PR?IV?4
#if ESC_VECTOR_HANDLERS
                LJMP    ESCBUSUARTISR?_          ; 3 bytes, body in the C source
                DB      0FFH,0FFH,0FFH,0FFH,0FFH
#else
                RETI                         ; ESC_VECTOR_HANDLERS=0
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH
#endif

; vector 5  ADC      0xFF002B  ADC
?PR?IV?5      SEGMENT CODE AT 0FF002BH
                RSEG    ?PR?IV?5
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 6  LVD      0xFF0033  low-voltage detect
?PR?IV?6      SEGMENT CODE AT 0FF0033H
                RSEG    ?PR?IV?6
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 7  PCA      0xFF003B  PCA
?PR?IV?7      SEGMENT CODE AT 0FF003BH
                RSEG    ?PR?IV?7
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 8  UART2    0xFF0043  UART2
?PR?IV?8      SEGMENT CODE AT 0FF0043H
                RSEG    ?PR?IV?8
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 9  SPI      0xFF004B  SPI
?PR?IV?9      SEGMENT CODE AT 0FF004BH
                RSEG    ?PR?IV?9
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 10 INT2     0xFF0053  external interrupt 2
?PR?IV?10     SEGMENT CODE AT 0FF0053H
                RSEG    ?PR?IV?10
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 11 INT3     0xFF005B  external interrupt 3
?PR?IV?11     SEGMENT CODE AT 0FF005BH
                RSEG    ?PR?IV?11
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 12 TMR2     0xFF0063  timer 2
?PR?IV?12     SEGMENT CODE AT 0FF0063H
                RSEG    ?PR?IV?12
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 13 USER     0xFF006B  user vector
?PR?IV?13     SEGMENT CODE AT 0FF006BH
                RSEG    ?PR?IV?13
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 14          0xFF0073  reserved
?PR?IV?14     SEGMENT CODE AT 0FF0073H
                RSEG    ?PR?IV?14
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 15          0xFF007B  reserved
?PR?IV?15     SEGMENT CODE AT 0FF007BH
                RSEG    ?PR?IV?15
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 16 INT4     0xFF0083  external interrupt 4
?PR?IV?16     SEGMENT CODE AT 0FF0083H
                RSEG    ?PR?IV?16
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 17 UART3    0xFF008B  UART3
?PR?IV?17     SEGMENT CODE AT 0FF008BH
                RSEG    ?PR?IV?17
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 18 UART4    0xFF0093  UART4
?PR?IV?18     SEGMENT CODE AT 0FF0093H
                RSEG    ?PR?IV?18
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 19 TMR3     0xFF009B  timer 3
?PR?IV?19     SEGMENT CODE AT 0FF009BH
                RSEG    ?PR?IV?19
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 20 TMR4     0xFF00A3  10 kHz control loop, TMR4_ISR (stc8051u_it.c)
?PR?IV?20     SEGMENT CODE AT 0FF00A3H
                RSEG    ?PR?IV?20
#if ESC_VECTOR_HANDLERS
                LJMP    TMR4_ISR?_          ; 3 bytes, body in the C source
                DB      0FFH,0FFH,0FFH,0FFH,0FFH
#else
                RETI                         ; ESC_VECTOR_HANDLERS=0
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH
#endif

; vector 21 CMP      0xFF00AB  comparator / zero cross, CMP_ISR (stc8051u_it.c)
?PR?IV?21     SEGMENT CODE AT 0FF00ABH
                RSEG    ?PR?IV?21
#if ESC_VECTOR_HANDLERS
                LJMP    CMP_ISR?_          ; 3 bytes, body in the C source
                DB      0FFH,0FFH,0FFH,0FFH,0FFH
#else
                RETI                         ; ESC_VECTOR_HANDLERS=0
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH
#endif

; vector 22          0xFF00B3  reserved
?PR?IV?22     SEGMENT CODE AT 0FF00B3H
                RSEG    ?PR?IV?22
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 23          0xFF00BB  reserved
?PR?IV?23     SEGMENT CODE AT 0FF00BBH
                RSEG    ?PR?IV?23
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 24 I2C      0xFF00C3  I2C
?PR?IV?24     SEGMENT CODE AT 0FF00C3H
                RSEG    ?PR?IV?24
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 25 USB      0xFF00CB  USB
?PR?IV?25     SEGMENT CODE AT 0FF00CBH
                RSEG    ?PR?IV?25
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 26 PWMA     0xFF00D3  PWMA
?PR?IV?26     SEGMENT CODE AT 0FF00D3H
                RSEG    ?PR?IV?26
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 27 PWMB     0xFF00DB  PWMB
?PR?IV?27     SEGMENT CODE AT 0FF00DBH
                RSEG    ?PR?IV?27
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 28          0xFF00E3  reserved
?PR?IV?28     SEGMENT CODE AT 0FF00E3H
                RSEG    ?PR?IV?28
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 29          0xFF00EB  reserved
?PR?IV?29     SEGMENT CODE AT 0FF00EBH
                RSEG    ?PR?IV?29
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 30          0xFF00F3  reserved
?PR?IV?30     SEGMENT CODE AT 0FF00F3H
                RSEG    ?PR?IV?30
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 31          0xFF00FB  reserved
?PR?IV?31     SEGMENT CODE AT 0FF00FBH
                RSEG    ?PR?IV?31
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 32          0xFF0103  not encodable by C251 INTERRUPT(n)
?PR?IV?32     SEGMENT CODE AT 0FF0103H
                RSEG    ?PR?IV?32
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 33          0xFF010B  not encodable by C251 INTERRUPT(n)
?PR?IV?33     SEGMENT CODE AT 0FF010BH
                RSEG    ?PR?IV?33
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 34          0xFF0113  not encodable by C251 INTERRUPT(n)
?PR?IV?34     SEGMENT CODE AT 0FF0113H
                RSEG    ?PR?IV?34
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 35          0xFF011B  not encodable by C251 INTERRUPT(n)
?PR?IV?35     SEGMENT CODE AT 0FF011BH
                RSEG    ?PR?IV?35
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 36 RTC      0xFF0123  RTC
?PR?IV?36     SEGMENT CODE AT 0FF0123H
                RSEG    ?PR?IV?36
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 37 P0INT    0xFF012B  port 0 interrupt
?PR?IV?37     SEGMENT CODE AT 0FF012BH
                RSEG    ?PR?IV?37
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 38 P1INT    0xFF0133  port 1 interrupt
?PR?IV?38     SEGMENT CODE AT 0FF0133H
                RSEG    ?PR?IV?38
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 39 P2INT    0xFF013B  port 2 interrupt
?PR?IV?39     SEGMENT CODE AT 0FF013BH
                RSEG    ?PR?IV?39
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 40 P3INT    0xFF0143  port 3 interrupt
?PR?IV?40     SEGMENT CODE AT 0FF0143H
                RSEG    ?PR?IV?40
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 41 P4INT    0xFF014B  port 4 interrupt
?PR?IV?41     SEGMENT CODE AT 0FF014BH
                RSEG    ?PR?IV?41
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 42 P5INT    0xFF0153  port 5 interrupt
?PR?IV?42     SEGMENT CODE AT 0FF0153H
                RSEG    ?PR?IV?42
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 43 P6INT    0xFF015B  port 6 interrupt
?PR?IV?43     SEGMENT CODE AT 0FF015BH
                RSEG    ?PR?IV?43
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 44 P7INT    0xFF0163  port 7 interrupt
?PR?IV?44     SEGMENT CODE AT 0FF0163H
                RSEG    ?PR?IV?44
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 45          0xFF016B  reserved
?PR?IV?45     SEGMENT CODE AT 0FF016BH
                RSEG    ?PR?IV?45
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 46          0xFF0173  reserved
?PR?IV?46     SEGMENT CODE AT 0FF0173H
                RSEG    ?PR?IV?46
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 47 DMA_M2M  0xFF017B  DMA memory to memory
?PR?IV?47     SEGMENT CODE AT 0FF017BH
                RSEG    ?PR?IV?47
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 48 DMA_ADC  0xFF0183  DMA ADC
?PR?IV?48     SEGMENT CODE AT 0FF0183H
                RSEG    ?PR?IV?48
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 49 DMA_SPI  0xFF018B  DMA SPI
?PR?IV?49     SEGMENT CODE AT 0FF018BH
                RSEG    ?PR?IV?49
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 50 DMA_UR1T 0xFF0193  DMA UART1 transmit
?PR?IV?50     SEGMENT CODE AT 0FF0193H
                RSEG    ?PR?IV?50
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 51 DMA_UR1R 0xFF019B  DMA UART1 receive
?PR?IV?51     SEGMENT CODE AT 0FF019BH
                RSEG    ?PR?IV?51
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 52 DMA_UR2T 0xFF01A3  DMA UART2 transmit
?PR?IV?52     SEGMENT CODE AT 0FF01A3H
                RSEG    ?PR?IV?52
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 53 DMA_UR2R 0xFF01AB  DMA UART2 receive
?PR?IV?53     SEGMENT CODE AT 0FF01ABH
                RSEG    ?PR?IV?53
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 54 DMA_UR3T 0xFF01B3  DMA UART3 transmit
?PR?IV?54     SEGMENT CODE AT 0FF01B3H
                RSEG    ?PR?IV?54
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 55 DMA_UR3R 0xFF01BB  DMA UART3 receive
?PR?IV?55     SEGMENT CODE AT 0FF01BBH
                RSEG    ?PR?IV?55
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 56 DMA_UR4T 0xFF01C3  DMA UART4 transmit
?PR?IV?56     SEGMENT CODE AT 0FF01C3H
                RSEG    ?PR?IV?56
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 57 DMA_UR4R 0xFF01CB  DMA UART4 receive
?PR?IV?57     SEGMENT CODE AT 0FF01CBH
                RSEG    ?PR?IV?57
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 58 DMA_LCM  0xFF01D3  DMA LCM
?PR?IV?58     SEGMENT CODE AT 0FF01D3H
                RSEG    ?PR?IV?58
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 59 LCM      0xFF01DB  LCM
?PR?IV?59     SEGMENT CODE AT 0FF01DBH
                RSEG    ?PR?IV?59
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 60 DMA_I2CT 0xFF01E3  DMA I2C transmit
?PR?IV?60     SEGMENT CODE AT 0FF01E3H
                RSEG    ?PR?IV?60
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 61 DMA_I2CR 0xFF01EB  DMA I2C receive
?PR?IV?61     SEGMENT CODE AT 0FF01EBH
                RSEG    ?PR?IV?61
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH

; vector 62 I2S      0xFF01F3  I2S
?PR?IV?62     SEGMENT CODE AT 0FF01F3H
                RSEG    ?PR?IV?62
                RETI
                DB      0FFH,0FFH,0FFH,0FFH,0FFH,0FFH,0FFH
; tail of the slot window 0xFF01FB..0xFF01FF: the five bytes after slot 62 and
; before the identity record at 0xFF0200.  Not a vector; it exists so the whole
; window is absolute and no relocatable section can be placed inside it.
BOOTAPP_VECTOR_TAIL SEGMENT CODE AT 0FF01FBH
                RSEG    BOOTAPP_VECTOR_TAIL
                DB      0FFH,0FFH,0FFH,0FFH,0FFH

                END
