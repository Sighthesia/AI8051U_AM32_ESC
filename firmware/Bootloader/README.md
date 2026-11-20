# Bootloader validation profile (non-deployable)

`AI8051U_Bootloader.uvproj` is a standalone C251/UV4 validation target for the
future AI8051U bootloader. It is **not a product build**, is **not
deployable**, and must never be flashed. It exists to prove one software-only
increment: the existing pure startup policy can be driven by a real MCU timer
and a bounded read-only code-flash reader while still fitting below
`0xFF1000`.

The Task 1 settings gate remains NO-GO for every install/recovery, and the
Task 3 clock-trim, transport and handoff items remain open. No archived image,
DirectApp output, BootApp output, `ref/` file or flash tool was touched. The
source is an independent adaptation: the Task 1 licence finding remains "no
code copy" from `ref/Icey7122_AM32_AI8051U`.

## What this target does

Target `BootloaderValidation`, one build:

- uses the toolchain-provided C251 startup (`LIB\STARTUP251.ASM`, linked as
  `C2SXS.LIB (?C_START)`), so the reset `LJMP` is at `0xFF0000`;
- links only `bootloader_main.c`, `bootloader_validation.c`, `boot_window.c`
  and the shared `escupdate_protocol.c`;
- reserves `0xFF1000-0xFFFFFF` in L251, so app, manifest and settings pages
  cannot be linked into this image;
- starts TMR0 as a free-running 16-bit mode-1 timer at 1T with
  `TM0PS = 39` (nominal 1 us per count from the product's 40 MHz HIRC
  configuration), reads `TH0/TL0/TH0` with bounded retries, and accumulates
  unsigned 16-bit deltas into the policy's 32-bit monotonic microsecond clock;
- calls `boot_window_poll()` on every pass with no RX/transport path at all;
- reads code flash only through a `uint8_t volatile far *` byte loop, accepting
  exactly the 16-byte committed manifest at `0xFFF600`, or a request wholly
  inside `[0xFF1000, 0xFFF600)` with length 1..32;
- never jumps, resets, enables interrupts, drives GPIO/PWM/gates, uses IAP,
  transmits/receives UART, or exposes an update handler.

The boot decision is a RAM diagnostic (`bootloader_diag_mode`,
`bootloader_diag_decision`, `bootloader_diag_now_us`,
`bootloader_diag_samples`). A failed coherent timer read, or 8,000,000 poll
samples without a policy decision, selects
`BOOTLOADER_DIAG_TIME_UNAVAILABLE`; no fake deadline sample is fed to the
policy.

No target identity is discovered or synthesized. The policy is initialized
with an all-`0xFF` reserved placeholder UID and Node because this increment has
no HELLO/CHIPID or transport path; no registry output exists.

## Clock assumption and unverified runtime behavior

`BOOTLOADER_CPU_FREQUENCY_MHZ` is 40, equal to `CPU_FREQUENCY_MHZ` in
`firmware/Inc/targets.h` and to the `TM0PS = CPU_FREQUENCY_MHZ - 1` setting in
`firmware/Mcu/8051u/Src/peripherals.c`. **This validation build does not
calibrate the IRC.** The Task 3 CHIPID18/CHIPID24 trim item is still open, so
the tick is 1 us only after the system clock is the product's 40 MHz; wall
clock time, the 2 s policy deadline, and the timer sample bound are static
code assumptions here, not measured results. A stopped/unreadable timer is
handled as a fail-closed diagnostic, but a wrong-but-running clock cannot be
detected by this code.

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
IAP/UART/PWM/GPIO/transport identifiers, and the timer/clock assumption. It
also parses the optional HEX/map pair with the existing Task 2a HEX record
decoder and requires every data byte to stay inside `[0xFF0000, 0xFF1000)`.
It reads the C251 assembly listing for the far-read pointer/load sequence.
The app, manifest and settings ranges are absent from both artifacts.

Current evidence from the clean rebuild:

| Item | Observed |
|---|---|
| HEX | `firmware/Bootloader/Objects/Bootloader/AI8051U_Bootloader.hex` |
| HEX SHA256 | `48688720c8e27610880e3a6c8988a3f33fec0c6913cdb3ae62c65ddf55bc268b` |
| map | `firmware/Bootloader/Listings/Bootloader/AI8051U_Bootloader.map` |
| HEX data range | `0xFF0000..0xFF0C38` (excludes `0xFF1000..0xFFFFFF`) |
| map code/constants | `?CO?start251?4` at `0xFF0000..0xFF0002`, highest `0xFF0C38` |
| reset bytes | `02 0B CA` -> `0xFF0BCA` (`?C_C51STARTUP`) |
| Program Size | `data=8.0 edata+hdata=268 xdata=0 const=7 code=3122` |
| map modules | four validation/shared objects + `C2SXS.LIB` only |
| interrupt vectors | none (`?PR?IV?` absent) |
| free below `0xFF1000` | 967 bytes (`0x3C7`) |

The validator was negatively checked by mutation (temporary copies only):
`UseTarget=1`, missing default startup, shrunken reserve, wrong output name,
app-page HEX data, a non-`LJMP` reset byte, a map segment at/above `0xFF1000`,
a swapped startup module, an extra `eeprom.obj`, an injected `?PR?IV?1`
section, and a listing without the far byte load each made the corresponding
check FAIL; the unmodified artifacts then returned all 22 checks PASS.

## Shared-code integration note

`firmware/Inc/escupdate_protocol.h` / `.c` used `data` and `bit` as parameter
and local names. C251 treats both as memory-space keywords, so the CRC
parameters/local were renamed to `bytes` and `bit_index`; the algorithm and
all host-test behavior are unchanged. This was required for any C251 target to
compile the Task 2 code at all.

## Open gates

- **Runtime**: no hardware run, no measured wall-clock, no measured CRC time,
  no boot handoff and no timer calibration. The six-node transport, HELLO/NODE
  handling and Task 4 maintenance contract are not implemented in this build.
- **Build provenance**: the map records C251 V5.60.0, A251 V4.69.6.0 and
  L251 V4.66.93.0; the HEX/map hashes identify this exact build only. Do not
  read them as a deployable-image provenance or version claim.
- **Deployment**: the settings/ISP gate still blocks every loader-only,
  app-only and combined install. This target must not be flashed, archived as
  a field image, or treated as a bootloader replacement.
