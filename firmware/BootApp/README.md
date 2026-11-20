# BootApp profile (experimental, non-deployable)

`AI8051U_BootApp.uvproj` is a separate C251/UV4 profile for the application
image that is intended to live at `0xFF1000` behind a future bootloader. It is
**not a product build**, is **not deployable**, and creates no archive.

## Status: reset/startup vector resolved; still non-deployable

`START251.A51` is a BootApp-local copy of the installed Keil C251 template
(`C251\LIB\START251.A51`). It is used only as build mechanics and is not
copied from `ref/`; the Keil header and the original configuration EQUs are
preserved. The sole intentional change is the reset segment address:
`CSEG AT 0` becomes `CSEG AT 1000H`.

The file is listed in the profile's `Startup` group as an assembly source
(`FileType 2`). L251 therefore resolves `?C_START` from the local
`START251.obj` instead of `C2SXS.LIB`.

The documented no-flash build now shows:

- reset `LJMP` `02 10 0E` and `?CO?START251?4` at `0xFF1000..0xFF1002`;
- interrupt vector 1 at `0xFF100B`, vector 20 at `0xFF10A3`, vector 21 at
  `0xFF10AB`;
- `?C_C51STARTUP` runtime from `0xFF100E`, followed by application code;
- no `C2SXS.LIB (?C_START)` startup module in the map;
- HEX data range `[0xFF1000, 0xFF52D1]`, accepted by
  `image_manifest.validate_bootapp_hex()`.

Earlier builds linked `?CO?start251?4` at `0xFF0000` with an `LJMP` to
`0xFF100E`, so the HEX contained data below the BootApp window. That blocker is
closed. Do not hand-edit the HEX, do not flash it, and do not treat the 0-error
link as an authorization to install it: the profile is still an experimental,
non-deployable build.

## What this profile does not do

- It does not add BootApp maintenance/update runtime code. The file list is
  only the existing application sources, so the built application still
  inherits DirectApp behavior and has no bootloader update path.
- It does not produce a combined bootloader+BootApp image or an archive.
- It does not change DirectApp, its project, its outputs, its archived images,
  `targets.h`, `ref/`, or the flight-controller/shared protocol.
- `tools/flash/stcgal_flash.py` must not consume this HEX. That tool assumes a
  `0xFF0000` DirectApp image; using it on the BootApp output is unsupported.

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

`verify_boot_profiles.py` checks the project split, the local `START251.A51`
reference and its `CSEG AT 1000H` reset, and, when a build exists, runs the
existing `image_manifest.validate_bootapp_hex()` parser plus the map rules. The
map checks require the reset section at `0xFF1000`, the relocated vectors, the
local startup object instead of `C2SXS.LIB`, and the application below
`0xFFF600`; they do not weaken the original app-range check.
`--static-only` checks only the project and startup source when no build is
available.

The profile is the Task 3 checkbox #2 artifact now that the reset entry is
proven at `0xFF1000` and the HEX passes. It is still not a deployable image.
