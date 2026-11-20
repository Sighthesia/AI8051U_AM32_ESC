# BootApp profile (experimental, non-deployable)

`AI8051U_BootApp.uvproj` is a separate C251/UV4 profile for the application
image that is intended to live at `0xFF1000` behind a future bootloader. It is
**not a product build**, is **not deployable**, and creates no archive.

## Status: maintenance compile boundary only

The profile no longer links the DirectApp motor application. It now compiles
the C251-side maintenance boundary: the local BootApp entry, the real legacy
ESC Bus parser, the real typed maintenance adapter and gate, the Task 2
protocol layer and the loader boot window. That is the same non-host source
set the host-tested `tools/escupdate/loader_transaction.c` composes, so the
compiler and linker prove the boundary on C251 instead of only on the host.

The entry is deliberately fail-closed in this slice:

- `bootapp_main()` starts the gate with the all-zero placeholder identity and
  then idles. The gate refuses LOCK/ENTER/ERASE/DATA/VERIFY/RUN/EXIT for an
  invalid identity, and no output, timer, watchdog, UART or flash path exists.
- `bootapp_maintenance_init()` passes null durable callbacks, so the adapter's
  own stubs return `FAILED` for the safe-output confirmation and every flash
  operation. No update operation can be acknowledged as accepted.
- The entry returns the typed `escbus_maint_ack_t` to its caller and encodes
  no reply bytes. Transport, ACK encoding, identity provisioning, durable IAP
  callbacks and the reset/jump decision are later slices.

A host test compiles `firmware/BootApp/Src/bootapp_maintenance.c` itself with
the real parser/adapter/gate/protocol sources and feeds real wire bytes. It
proves that the entry stays LOCKED, keeps `force_zero()` set, drops corrupt
and compact frames, and never produces a success status for an update
operation (`364 checks, 0 failures` in the strict suite).

## What the profile compiles

| Group | Files | Purpose |
|---|---|---|
| `Startup` | `START251.A51` | local C251 startup with the reset segment at `1000H` |
| `BootApp` | `Src\bootapp_main.c`, `Src\bootapp_maintenance.c` | fail-closed entry and maintenance boundary |
| `Maintenance` | `..\Src\escbus.c`, `..\Src\escupdate_protocol.c`, `..\Src\escupdate_maint.c`, `..\Src\escupdate_maint_adapter.c` | real parser, protocol and typed gate |
| `LoaderCompileOnly` | `..\Bootloader\Src\boot_window.c` | compile coverage for the loader-transaction source set; the entry does not call it |
| `Lib` | `AI8051U_32_MDU32.LIB`, `AI8051U_32_TFPU.LIB` | toolchain math libraries, unchanged |

The C251 `Define` field is exactly `ESC_BUS_ENABLED=1`; that enables the
legacy parser body. The profile does not define `DIRECT_APP_BENCH_RUN`,
`DIRECT_APP_MOTOR_ENABLE_ACK`, `ESC_BUS_COMPACT_CTRL`, the receive-only routes
or any other bench/motor macro, and it does not link `main.c`, `direct_app*.c`,
`bench_run.c`, `escbus_app.c`, `escbus_tx.c` or any `firmware/Mcu/8051u/Src`
motor source.

The host RAM IAP model (`tools/escupdate/iap_model.c`) and the host-only
loader transaction (`tools/escupdate/loader_transaction.c`) must not enter a
C251 build; the profile validator rejects both, and
`loader_transaction.h` still `#error`s without `ESCUPDATE_HOST_TEST`.

### C251 keyword rename in the shared adapter

`firmware/Src/escupdate_maint_adapter.c` used `data` as the local decoded-DATA
variable. C251 V5.60 treats `data` as a memory-space keyword and rejected the
declaration (`ERROR C25: syntax error near ';'`). The local is renamed to
`block` (declaration and the references inside the DATA case only); behaviour
is unchanged and the host suites still pass. This is the same constraint that
previously required the `data`/`bit` renames in `escupdate_protocol.c`.

## What this profile does not do

- It does not add IAP, flash programming, manifest writes, settings-page access,
  UART RX/TX, interrupts, a timer, PWM/GPIO output, a reset or a jump. The
  BootApp image cannot update itself and cannot start an application.
- It does not provision a Node identity or a UID. The placeholder identity is
  all zero, which the gate refuses; reading `CHIPID0..6` is a later decision.
- It does not encode or transmit a MAINT ACK. The typed ACK is the seam.
- It does not produce a combined bootloader+BootApp image or an archive.
- It does not change DirectApp, its project, its outputs, its archived images,
  `targets.h`, `ref/`, or the flight-controller/shared protocol.
- `tools/flash/stcgal_flash.py` must not consume this HEX. That tool assumes a
  `0xFF0000` DirectApp image; using it on the BootApp output is unsupported.

## Startup and reset vector

`START251.A51` is a BootApp-local copy of the installed Keil C251 template
(`C251\LIB\START251.A51`). It is used only as build mechanics and is not
copied from `ref/`; the Keil header and the original configuration EQUs are
preserved. The sole intentional change is the reset segment address:
`CSEG AT 0` becomes `CSEG AT 1000H`.

The file is listed in the profile's `Startup` group as an assembly source
(`FileType 2`). L251 therefore resolves `?C_START` from the local
`START251.obj` instead of `C2SXS.LIB`.

The documented no-flash build shows:

- reset `LJMP` `02 34 9C` at `0xFF1000..0xFF1002` targeting `main`;
- no `C2SXS.LIB (?C_START)` startup module in the map;
- no `?PR?IV?` sections, because this profile links no interrupt handler. The
  `INTVECTOR(0x1000)` control is still present, and the validator requires
  every vector that does appear to match that formula and to stay at or above
  `0xFF1000`;
- HEX data range `[0xFF1000, 0xFF36D7]`, accepted by
  `image_manifest.validate_bootapp_hex()`.

Earlier builds linked `?CO?start251?4` at `0xFF0000` with an `LJMP` to
`0xFF1000`, so the HEX contained data below the BootApp window. That blocker
is closed. Do not hand-edit the HEX, do not flash it, and do not treat the
0-error link as an authorization to install it: the profile is still an
experimental, non-deployable build.

## Static checks and evidence

No-flash build command (from this directory; pre-create the log directory and
remove only this profile's own ignored `Objects/BootApp` and
`Listings/BootApp` before a clean build):

```bash
UV4=~/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe
mkdir -p /tmp/opencode_bootapp
WINEPREFIX=~/.local/share/c251-wine wine "$UV4" \
  -r AI8051U_BootApp.uvproj -t BootApp -j0 \
  -o /tmp/opencode_bootapp/build_bootapp.log
```

Inspect the generated map and HEX with:

```bash
python3 firmware/Bootloader/tools/verify_boot_profiles.py
python3 firmware/Bootloader/tools/test_verify_boot_profiles.py
```

`verify_boot_profiles.py` checks the project split, the maintenance source set,
the parser-only define, the include path, the local `START251.A51` reference
and its `CSEG AT 1000H` reset, and, when a build exists, runs the existing
`image_manifest.validate_bootapp_hex()` parser plus the map rules. The map
checks require the reset section at `0xFF1000`, the exact maintenance object
set, no interrupt vector below `0xFF1000`, and the application below
`0xFFF600`; they do not weaken the original app-range check.
`--static-only` checks only the project and startup source when no build is
available.

Observed build from the clean no-flash run:

| Item | Observed |
|---|---|
| Build result | `0 Error(s), 72 Warning(s)` |
| Warnings | 16 x C138 (`(void)param;` stubs and one `escbus.c` expression) + 56 x L16 uncalled segments |
| Program Size | `data=8.0 edata+hdata=382 xdata=0 const=16 code=9928` |
| HEX | `firmware/BootApp/Objects/BootApp/AI8051U_BootApp.hex` |
| HEX SHA256 | `443cac7c9700a21c5e34fa3db86058ecce6feb2e08a45ff9d00f5c319622c7f1` |
| HEX data range | `0xFF1000..0xFF36D7` (9,944 bytes) |
| map code/constants | `?CO?START251?4` at `0xFF1000..0xFF1002`; highest code segment `0xFF36D7` |
| reset bytes | `02 34 9C` -> `0xFF349C` (`main`) |
| interrupt vectors | none (`?PR?IV?` absent) |
| map objects | `START251`, `bootapp_main`, `bootapp_maintenance`, `escbus`, `escupdate_protocol`, `escupdate_maint`, `escupdate_maint_adapter`, `boot_window` + `C2SXS.LIB` |
| free below `0xFFF600` | 48,936 bytes (`0xBF28`) |
| validator | 31 checks, 0 failures (BP-01..BP-19, DP-01..DP-04, BH-01..BH-08) |

The L16 warnings are expected: the compile boundary links the full parser,
adapter, gate and loader window, while the fail-closed entry calls only the
init/feed/policy subset. They are still linked into the image; the map proves
the module set.

The validator was negatively checked by mutation (temporary copies only): a
DirectApp motor source, a missing maintenance source, a bench define, a
`DIRECT_APP_MOTOR_ENABLE_ACK` define, a compact-CTRL define, a missing
Bootloader include, `uart.c`, `eeprom.c`, `loader_transaction.c` and
`iap_model.c` mix-ins, a map with an extra motor object and a map without the
boot-window object each made the corresponding check FAIL. The unmodified
profile and artifacts return all 31 checks PASS.

## Open gates

- **Settings/ISP**: the Task 1 gate still blocks every install and recovery.
  This profile must not be flashed, archived as a field image, or treated as a
  bootloader replacement.
- **Runtime**: no hardware run, no measured timing, no transport, no identity
  provisioning, no durable IAP callback and no boot handoff exist in this
  slice. A future slice must add them behind the same validator, and must not
  weaken the parser-only define or the source-set check.
- **Build provenance**: the map records C251 V5.60.0.0, A251 V4.69.6.0 and
  L251 V4.66.93.0; the HEX/map hashes identify this exact build only. Do not
  read them as a deployable-image provenance or version claim.
