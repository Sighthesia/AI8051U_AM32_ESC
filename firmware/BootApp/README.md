# BootApp profile (experimental, non-deployable)

`AI8051U_BootApp.uvproj` is a separate C251/UV4 profile for the application
image that is intended to live at `0xFF1000` behind a future bootloader. It is
**not a product build**, is **not deployable**, and creates no archive.

## Status: blocked on the reset/startup vector

The profile uses `INTVECTOR(0x1000)` and `CodeBaseAddress=0xFF1000`, and the
L251 reserve is `0xFF0000-0xFF0FFF,0xFFF600-0xFFFFFF`. A no-flash build shows:

- interrupt vectors move correctly to `0xFF100B` (vector 1), `0xFF10A3`
  (vector 20) and `0xFF10AB` (vector 21);
- application code starts at `0xFF1000`;
- `?CO?start251?4` still links at `0xFF0000..0xFF0002` with
  `LJMP 0xFF100E`, overlapping the bootloader reserve region.

Because the reset LJMP remains at `0xFF0000`, the generated HEX contains data
below `0xFF1000` and is rejected by
`firmware/DirectApp/tools/image_manifest.py:validate_bootapp_hex()` with
`data range [0xFF0000, 0xFF0003) is outside the BootApp window`. Suppressing
that startup section is not solved here; the profile remains blocked until the
reset entry is proven at `0xFF1000` and the HEX passes the existing validator.
Do not hand-edit the HEX, do not flash it, and do not treat the 0-error link as
an acceptable image.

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

`verify_boot_profiles.py` checks the project split and, when a build exists,
runs the existing `image_manifest.validate_bootapp_hex()` parser plus the map
rules. It intentionally reports the reset-vector overlap as a failure rather
than weakening the range check. `--static-only` checks only the two project
files when no build is available.

The profile itself remains the Task 3 checkbox #2 artifact only after the
startup vector is resolved and the HEX passes; until then the plan checkbox
stays unchecked and this README is the blocker record.
