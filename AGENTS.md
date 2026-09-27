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

## Flashing (deprecated path, kept as last resort)

> Status: **the slow-flash path is NOT a recommended route.** It has never
> completed a successful write on real hardware, and the premise it rests on
> is unverified for this chip's BSL.

Normal path: `tools/flash-bootloader.sh`, which uses patched upstream `stcgal`
(`PROTO=stc8d`, `-t 48000` for the 48 MHz IRC) over the ISP header U4/U8
(P3.0). It retries up to 4 times, escalating `STCGAL_PULSE_TIMEOUT_MULT`
1x/2x/4x/6x, because the calibrate stage fails intermittently across power
cycles.

The slow-flash fallback, `STCGAL_SKIP_CALIBRATE=1 STCGAL_SKIP_OPTIONS=1`,
skips clock calibration and stays at the 2400 baud handshake rate. Its only
justification is the upstream reverse-engineering note in
`doc/reverse-engineering/stc8-protocol.txt` that erase and program commands
are "apparently unchanged", plus the fact that `program_flash()` depends on no
calibration output. **That note comes from BSL 7.4.2/7.4.4-era chips; this
board's BSL is 7.4.14U. Do not assume erase/program are still compatible
without checking the log for `Erasing flash: done`.**

If you reach for it, the two switches must be set together: without
calibration stcgal has no measured frequency and falls back to its hardcoded
24 MHz trim, which is wrong for a 48 MHz AI8051U.

See `bootloader/README.md` for wiring and the flashing flow.

## Change Rules

- Keep generated `app/Objects/` and `app/Listings/` outputs uncommitted.
- Include new `.c` files in `app/AM32_AI8051U.uvproj`; files on disk are not compiled unless listed in the target.
- Do not modify unrelated `project/mdk/` files when working on the AM32 target.
