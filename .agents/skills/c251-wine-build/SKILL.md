---
name: c251-wine-build
description: Use when building Keil C251/uVision MCS-251 firmware on Linux through Wine, including batch builds, log inspection, HEX generation, and diagnosing compiler or linker failures.
---

# C251 Wine Build

Build Keil C251 projects on Linux with Wine and verify the generated firmware.

## Prerequisites

- Wine is installed and can run Windows GUI applications.
- Keil C251 and uVision are installed in a Wine prefix.
- The project is a `.uvproj` file with an MCS-251 target.
- The target has valid C251 include paths, startup code, memory ranges, and linker reserve settings.

## Build Procedure

Set the Wine prefix and locate the Windows tools through the prefix rather than hard-coding a host-specific path:

```bash
export WINEPREFIX=/path/to/c251-wine
UV4="$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/UV4.exe"
```

Run a uVision batch build from the project directory. `-b` performs the build, `-t` selects the target, and `-o` writes the build log:

```bash
wine "$UV4" -b ~/path/to/project/app/firmware.uvproj -t TargetName -o /tmp/c251-build.log
```

For a clean rebuild, remove only the project's generated `Objects/` and `Listings/` directories before invoking the same command. Do not remove source or project files.

## Verification

The build is successful only when the uVision log contains all of the following:

```text
0 Error(s)
creating hex file
```

Also verify the expected output files exist:

- `Objects/<target>`: linked image
- `Objects/<target>.hex`: Intel HEX firmware
- `Listings/<target>.map`: linker map
- `Objects/*.obj`: compiled object files

Check the log directly when the Wine process exit code is non-zero. GUI startup and Wine teardown can return a non-zero code even when uVision reports a successful build.

## Diagnostics

- `C168 interrupt: value not in range 0 ... 31`: C251 does not accept the device's extended interrupt number. Use the vendor-supported interrupt proxy/vector extension or an assembler `LJMP` trampoline, then rebuild.
- `L127/L128 unresolved external`: confirm the defining source file is included in the `.uvproj` target and that declarations match the definition. A source file present on disk is not automatically compiled.
- `L250 CODE SIZE LIMIT IN RESTRICTED VERSION`: the C251/L251 license is evaluation-restricted. Source compilation may succeed, but a full firmware link requires a licensed toolchain.
- `L16 UNCALLED SEGMENT`: usually an overlay analysis warning. Treat it as non-fatal after confirming the final log reports zero errors.
- No build log or output files: use `-b`, not `-r`; `-r` opens/restores the project and does not perform a batch build.
- Missing sources after a manual edit: preserve the `.uvproj` XML line endings and verify each `<FilePath>` is relative to the project directory.

## Scope

Do not commit `Objects/`, `Listings/`, `.hex`, `.map`, `.obj`, `.lst`, `.crf`, or uVision user-session files unless release artifacts are explicitly requested.
