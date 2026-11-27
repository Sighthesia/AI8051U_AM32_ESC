# Bootloader validation profile (non-deployable)

`AI8051U_Bootloader.uvproj` is a standalone C251/UV4 validation target for the
future AI8051U bootloader. It is **not a product build**, is **not
deployable**, and must never be flashed. It exists to prove one software-only
increment: the existing pure startup policy can be driven by a real MCU timer
and a bounded read-only code-flash reader while still fitting below
`0xFF1000`.

The Task 1 settings gate remains NO-GO for every install/recovery, and the
Task 3 transport and handoff items remain open. The clock-trim item is now
implemented *in this validation image only*: the product HIRC 40 MHz sequence
(CHIPID18/CHIPID24) runs before the timer and `IAP_TPS` follows it. No archived
image, DirectApp output, BootApp output, `ref/` file or flash tool was touched.
The source is an independent adaptation: the Task 1 licence finding remains "no
code copy" from `ref/Icey7122_AM32_AI8051U`.

## What this target does

Target `BootloaderValidation`, one build:

- uses the toolchain-provided C251 startup (`LIB\STARTUP251.ASM`, linked as
  `C2SXS.LIB (?C_START)`), so the reset `LJMP` is at `0xFF0000`;
- links only `bootloader_main.c`, `bootloader_validation.c`, `boot_window.c`
  and the shared `escupdate_protocol.c`;
- reserves `0xFF1000-0xFFFFFF` in L251, so app, manifest and settings pages
  cannot be linked into this image;
- runs `bootloader_clock_init()` first: the product's own HIRC 40 MHz trim
  sequence (`configSystemClock()`), with `IRTRIM = CHIPID18`,
  `VRTRIM = CHIPID24`, `IRCBAND.SEL = 11`, SYSCLK back to `/1`, PLL and the
  48 MHz IRC off, `MCLKOCR = 0`, and `IAP_TPS = 40` written only after the
  trim sequence returns success. The product's unbounded HIRC-stability wait is
  replaced by a bounded poll (`BOOTLOADER_HIRC_STABLE_POLLS`) that reports
  `BOOTLOADER_CLOCK_HIRC_TIMEOUT`. Interrupts stay disabled throughout;
- starts TMR0 as a free-running 16-bit mode-1 timer, 1T, `TM0PS = 39`
  (nominal 1 us per count) **only when the clock setup returned success**,
  reads `TH0/TL0/TH0` with bounded retries, and accumulates unsigned 16-bit
  deltas into the policy's 32-bit monotonic microsecond clock;
- calls `boot_window_poll()` on every pass with no RX/transport path at all;
- reads code flash only through a `uint8_t volatile far *` byte loop, accepting
  exactly the 16-byte committed manifest at `0xFFF600`, or a request wholly
  inside `[0xFF1000, 0xFFF600)` with length 1..32;
- never jumps, resets, enables interrupts, drives GPIO/PWM/gates, uses IAP,
  transmits/receives UART, or exposes an update handler.

The boot decision is a RAM diagnostic (`bootloader_diag_mode`,
`bootloader_diag_decision`, `bootloader_diag_now_us`,
`bootloader_diag_samples`). A failed clock setup selects
`BOOTLOADER_DIAG_CLOCK_UNAVAILABLE` and TMR0 is never started, so no
"microseconds" are produced. A failed coherent timer read, or 8,000,000 poll
samples without a policy decision, selects
`BOOTLOADER_DIAG_TIME_UNAVAILABLE`; no fake deadline sample is fed to the
policy.

No target identity is discovered or synthesized. The policy is initialized
with an all-`0xFF` reserved placeholder UID and Node because this increment has
no HELLO, UID-discovery or transport path (the CHIPID reads above are factory
trim bytes, not identity); no registry output exists.

## Clock setup and what is still unverified

`bootloader_clock_init()` copies the product sequence from
`firmware/Mcu/8051u/Src/peripherals.c::configSystemClock()` value for value and
in order, and `verify_bootloader_validation.py` (BL-16) parses both functions
and compares the ordered register/value lists, so the two cannot drift apart
silently. The listing shows the actual instruction evidence:

```text
CLR   EA                 ; interrupts off for the clock change, never re-enabled
ORL   P_SW2,#080H        ; EAXFR for the 0x7EFExx registers
MOV   @DR4,R11           ; CLKSEL = 0 (WR6 = 0x0FE00)
MOV   USBCLK,#00H
MOV   @DR4,R11           ; IRC48MCR = 0 (WR6 = 0x0FE07)
MOV   A,#080H
MOV   @DR4,R11           ; HIRCCR = 0x80 ENHIRC (WR6 = 0x0FE02)
MOV   R11,@DR4 / ANL A,#01H   ; bounded HIRCST poll (DEC DR60 budget)
MOV   A,#04H / MOV @DR4,R11  ; CLKDIV = /4 (WR6 = 0x0FE01)
MOV   WR2,#0FDF2H / MOV R11,@DR0 / MOV IRTRIM,A   ; IRTRIM = CHIPID18
MOV   WR2,#0FDF8H / MOV R11,@DR0 / MOV VRTRIM,A   ; VRTRIM = CHIPID24
MOV   A,IRCBAND / ANL A,#03CH / ORL A,#03H / MOV IRCBAND,A
CLR   A / MOV @DR4,R11    ; CLKDIV = /1
MOV   @DR4,R11           ; HSCLKDIV = 0 (WR6 = 0x0FE0B)
MOV   @DR4,R11           ; TFPU_CLKDIV = 0 (WR6 = 0x0FE93)
MOV   DMAIR,#03EH
MOV   @DR4,R11           ; MCLKOCR = 0, no MCLK pin output (WR6 = 0x0FE05)
MOV   IAP_TPS,#028H      ; 40, only after the trim sequence above
```

The trim values are the die's own factory bytes, so this image needs no
board-calibrated constant. **The product defines no verified validity sentinel
for CHIPID18/CHIPID24, and this profile does not invent one**: an unknown or
erased CHIPID is applied exactly as the product applies it. There is
no physical clock measurement in this repo: no register readback, scope capture
or frequency counter proves that the die runs at 40 MHz, and this document does
not claim it. Every statement about 1 us per tick, the 2 s policy deadline and
the timer sample bound remains a static code assumption until a bench
measurement exists.

One deliberate difference from the product: `configSystemClock()` re-enables
interrupts at its end and writes `MCLKOCR = DIRECT_APP_MCLK_OUTPUT_DIV & 0x7F`,
whose default is 0. This profile keeps `EA` clear (it never enables any
interrupt) and writes `MCLKOCR = 0` directly, which is the same register value
as the verified product default. The product also sets `IAP_TPS` in
`initAfterReset()` *before* the trim; here it is set *after* the trim succeeds,
because a loader must not publish an IAP timing parameter it has not
configured. No IAP command, address, trigger or flash access follows that
write in this image.

The timer poll path has no blocking call, so it samples far more often than
the 65536-count rollover period. The 32-bit accumulator handles one rollover
through `(uint16_t)(raw - last_raw)`. A single wait iteration can still
under-count if it ever exceeded that period; that case is covered by the
sample bound, not by a hardware measurement.

The policy read is statically bounded too: at most
`ESCUPDATE_MAX_IMAGE_BYTES = 0xE600` (58,880) bytes are read in 32-byte
blocks, i.e. at most 1,840 image reads plus one 16-byte manifest read. No
duration is claimed for that sequence.

## Reproducible build

From `firmware/Bootloader` (the object/listing directories are unique to this
profile and ignored by git; `-r` rebuilds only this project):

```bash
UV4=~/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe
mkdir -p /tmp/am32_bootloader_build
WINEPREFIX=~/.local/share/c251-wine wine "$UV4" \
  -r AI8051U_Bootloader.uvproj -t BootloaderValidation -j0 \
  -o /tmp/am32_bootloader_build/build.log
```

The observed build is `0 Error(s), 9 Warning(s)`:

- 1 x C138 (`(void)context;` in the unused read-callback context; the standard
  C90 way to mark an unused parameter, which C251 reports at level 3);
- 8 x L16 uncalled-segment warnings for Task 2 session/manifest entry points
  that this no-transport loop does not call. They are still linked into the
  image; the map proves the module set below.

The map is generated with assembly listing enabled (`CODE` in the C251 misc
controls), so the listing shows the actual far read:

```text
MOV DR4,DR12          ; source = 32-bit address
MOV DR8,DR4
ADD WR10,WR2          ; index added to the low word
MOV R1,@DR8           ; far code-space byte load
```

The C251 User's Guide (`far`) defines this 24-bit address space and the
16-bit object index limit; the explicit byte loop avoids `memcpy()`'s 16-bit
length truncation (`C188` in the product `read_flash_bin()`).

## Static evidence

```bash
python3 -B firmware/Bootloader/tools/verify_bootloader_validation.py
python3 -B tools/escupdate/run_host_tests.py --strict
```

`verify_bootloader_validation.py` checks the project split, the default
startup, the reserved tail, the exact source/module set, the absence of
IAP-command/UART/PWM/GPIO/transport identifiers in this profile's own sources,
and the timer/clock assumption. For the clock it additionally proves that only
`bootloader_validation.c` may name `CHIPID18`, `CHIPID24` or `IAP_TPS`, that the
trim writes precede the `IAP_TPS` write and the bounded HIRC poll replaces the
product's unbounded wait, that `EA` is disabled and never re-enabled, that
`TMR0` starts only from a successful clock status, and that the validation
register sequence equals the product `configSystemClock()` sequence value for
value and in order. It also parses the optional HEX/map pair with the existing
Task 2a HEX record decoder and requires every data byte to stay inside
`[0xFF0000, 0xFF1000)`. It reads the C251 assembly listing for the far-read
pointer/load sequence. The app, manifest and settings ranges are absent from
both artifacts.

The register prohibitions have two scopes. `BL-11` and `BL-14` are claims about
the `BootloaderValidation` profile's own sources; the C251 target runtime
(`bootloader_iap_c251.c`, `bootloader_hw_c251.c`, `bootloader_target_main.c`,
`bootloader_runtime.c`, `bootloader_handoff_mailbox.c`) is exactly where those
registers belong and is not linked into this profile. Its no-write proof is
code rather than a scan: `bootloader_iap_c251_write_range_ok()` refuses the
loader window, the protected tail and any wrapped request, and the
`test_bootloader_runtime` suite covers its boundaries. `BL-29` is the
tree-wide invariant and stays unscoped: no `.c`/`.h` below
`firmware/Bootloader` may declare an `interrupt n` handler or set `EA = 1`.

Current evidence from the clean rebuild:

| Item | Observed |
|---|---|
| HEX | `firmware/Bootloader/Objects/Bootloader/AI8051U_Bootloader.hex` |
| HEX SHA256 | `319eb3a70ca9a4bb076827b709457d1e2f8fad96d7925834a1f0ac55071dd17a` |
| map | `firmware/Bootloader/Listings/Bootloader/AI8051U_Bootloader.map` |
| HEX data range | `0xFF0000..0xFF0D2F` (excludes `0xFF1000..0xFFFFFF`) |
| map code/constants | `?CO?start251?4` at `0xFF0000..0xFF0002`, highest `0xFF0D2F` |
| reset bytes | `02 0C AB` -> `0xFF0CAB` (`?C_C51STARTUP`) |
| clock setup | `?PR?BOOTLOADER_CLOCK_INIT?_?BOOTLOADER_VALIDATION` `0xFF072E..0xFF07D6` (169 bytes) |
| Program Size | `data=8.0 edata+hdata=268 xdata=0 const=7 code=3369` |
| map modules | four validation/shared objects + `C2SXS.LIB` only |
| interrupt vectors | none (`?PR?IV?` absent) |
| free below `0xFF1000` | 720 bytes (`0x2D0`) |

Build result: `0 Error(s), 9 Warning(s)` — the same 1 x C138 (unused
read-callback context) and 8 x L16 (uncalled Task 2 session/manifest entries)
as the previous increment.

The validator was negatively checked by mutation (temporary copies only):
`UseTarget=1`, missing default startup, shrunken reserve, wrong output name,
app-page HEX data, a non-`LJMP` reset byte, a map segment at/above `0xFF1000`,
a swapped startup module, an extra `eeprom.obj`, an injected `?PR?IV?1`
section, and a listing without the far byte load each made the corresponding
check FAIL; the unmodified artifacts then returned all 27 checks PASS.

## Shared-code integration note

`firmware/Inc/escupdate_protocol.h` / `.c` used `data` and `bit` as parameter
and local names. C251 treats both as memory-space keywords, so the CRC
parameters/local were renamed to `bytes` and `bit_index`; the algorithm and
all host-test behavior are unchanged. This was required for any C251 target to
compile the Task 2 code at all.

## Open gates

- **Capacity — measured, refused**: the fixed `[0xFF0000, 0xFF1000)` window
  cannot hold the update stack. The loader image of this profile occupies 3,376
  of the 4,096 bytes (720 free), while the BootApp maintenance boundary alone
  measures 9,944 bytes — 5,848 bytes more than the whole window, before any
  loader-only glue, UART driver or C251 IAP backend exists. The refusal, the
  arithmetic and the layout decision it needs are recorded in
  `LOADER_WINDOW_CAPACITY.md` and checked by `BC-01`..`BC-08` in
  `tools/verify_boot_profiles.py`. No layout constant was changed and no
  functional loader was linked.
- **Runtime**: no hardware run, no measured wall-clock, no measured CRC time,
  no measured interrupt latency, no boot handoff and **no physical clock
  measurement**. The trim sequence is the product's verified sequence, but a
  running image is still not proof that the die sits at exactly 40 MHz; the
  residual requirement is a bench measurement (MCLK output on a spare pin or a
  scope/frequency-counter capture) before any wall-clock claim is made. The
  six-node transport, HELLO/NODE handling and Task 4 maintenance contract are
  not implemented in this build.
- **Build provenance**: the map records C251 V5.60.0, A251 V4.69.6.0 and
  L251 V4.66.93.0; the HEX/map hashes identify this exact build only. Do not
  read them as a deployable-image provenance or version claim.
- **Deployment**: the settings/ISP gate still blocks every loader-only,
  app-only and combined install. This target must not be flashed, archived as
  a field image, or treated as a bootloader replacement.
