# Repository Guidance

AI8051U AM32 ESC firmware port using Keil C251/uVision MCS-251.

## Skills

| Skill | Use when |
| --- | --- |
| [c251-wine-build](.agents/skills/c251-wine-build/SKILL.md) | Building or diagnosing C251/uVision projects through Wine on Linux |

## Structure

- `app/` is the active AI8051U AM32 firmware project.
- `app/Src/` contains application and address-based serial control code.
- `app/Mcu/8051u/` contains AI8051U headers, peripherals, interrupts, and libraries.
- `docs/ref/` contains reference firmware copies and is not part of the active target.

## Build

Use the C251 console frontend `uVision.com` through Wine. The project target is `AM32`:

```bash
export WINEPREFIX=~/.local/share/c251-wine
wine "$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/uVision.com" -b ~/0_Files/Producing/Hardware/MCU/STC32/AI8051U_AM32_ESC/app/AM32_AI8051U.uvproj -t AM32 -o /tmp/uv4-am32-build.log
```

The Wine prefix must use the registered C251 toolchain (`VERSION=5.60`) in `Keil_v5/TOOLS.INI`. This prefix is dedicated to the AM32 target, so disable the `[ARMADS]` section and remove ARM/ARMCLANG compiler registration entries. Otherwise uVision may show `Registered ARM Compiler ignored` or `Version needs to be 5 or higher`; those messages are unrelated to the C251 target.

Expected outputs:

- `app/Objects/AM32_AI8051U.hex`
- `app/Objects/AM32_AI8051U`
- `app/Listings/AM32_AI8051U.map`

The verified build result is `0 Error(s), 43 Warning(s)`. The current warnings are Keil overlay warnings plus existing peripheral warnings; warning count can vary with incremental rebuild state.

## Change Rules

- Keep generated `app/Objects/` and `app/Listings/` outputs uncommitted.
- Include new `.c` files in `app/AM32_AI8051U.uvproj`; files on disk are not compiled unless listed in the target.
- Do not modify unrelated `project/mdk/` files when working on the AM32 target.
