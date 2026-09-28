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

Prefer the wrapper, which also produces the merged image STC-ISP needs:

```bash
tools/build-app.sh safe    # production: power stage compiled OFF
tools/build-app.sh bench   # bench: debug console + power stage ON
```

It drives the same uVision command underneath. Two targets exist and must not be
confused:

| Target | `ESC_POWER_STAGE_ENABLE` | `ESC_DEBUG_CONSOLE` | OutputName |
| --- | --- | --- | --- |
| `AM32` | 0 | 0 | `AM32_AI8051U` |
| `AM32_BENCH` | 1 | 1 | `AM32_AI8051U_bench` |

`AM32` is the safe build: the power stage is compiled off, so the motor cannot
spin no matter what the control serial port says. `spin` over the debug console
is a no-op there. Only move to `AM32_BENCH` once `AM32` has proven the firmware
runs.

Manual invocation, if needed:

```bash
export WINEPREFIX=~/.local/share/c251-wine
wine "$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/uVision.com" -b ~/0_Files/Producing/Hardware/MCU/STC32/AI8051U_AM32_ESC/app/AM32_AI8051U.uvproj -t AM32 -o /tmp/uv4-am32-build.log
```

Use `-r` for a full rebuild, `-b` to only relink.

The Wine prefix must use the registered C251 toolchain (`VERSION=5.60`) in `Keil_v5/TOOLS.INI`. This prefix is dedicated to the AM32 target, so disable the `[ARMADS]` section and remove ARM/ARMCLANG compiler registration entries. Otherwise uVision may show `Registered ARM Compiler ignored` or `Version needs to be 5 or higher`; those messages are unrelated to the C251 target.

Expected outputs:

- `app/Objects/AM32_AI8051U.hex` and `app/Objects/AM32_AI8051U_stcisp.hex`
- `app/Objects/AM32_AI8051U_bench.hex` and `app/Objects/AM32_AI8051U_bench_stcisp.hex`
- `app/Listings/AM32_AI8051U.map`

Flash the `_stcisp` file. It is the 0-based merged image that carries the factory
EEPROM at `0xF800`; the plain `.hex` has an erased parameter page, which the
firmware reads as valid settings. See `tools/make-app-image.py`.

Build result for `AM32`: `0 Error(s), 63 Warning(s)` incremental, `0 Error(s),
120 Warning(s)` after a full rebuild. The two numbers differ because Keil only
relinks and re-reports on `-b`; `-r` re-runs the compiler and surfaces 57 more.
52 are compile-time, the rest are linker `L16` uncalled-segment notices. Treat
**120 as the clean-rebuild baseline**, not 63. `AM32_BENCH` is `0 Error(s), 109
Warning(s)`.


Six `L30: MEMORY SPACE OVERLAP` warnings are expected, see Interrupt vectors
below. Do not try to silence them. `AM32` has six, `AM32_BENCH` has seven
because it adds the Timer11 vector 31.

## Interrupt vectors

`INTVECTOR(0x0000)` in the uvproj, so vector *n* sits at program base + 8n + 3.
That matches the vendor header's own annotations (`INT0_VECTOR 0 //0003H`,
`UART1_VECTOR 4 //0023H`, `DMA_ADC_VECTOR 48 //0183H` — each equals 8n+3).

This used to be `INTVECTOR(0x1000)`, which is only correct when a bootloader
occupies `0x0000-0x0FFF` and relocates the vector base before jumping. With the
bootloader retired and STC-ISP flashing the app at `0xFF0000`, nothing performs
that relocation, so every interrupt would have jumped 0x1000 bytes off target.

The `L30` overlap notices come from the linker treating each vector as an 8-byte
slot while the `LJMP` uses only 3. Verified: the tail of every slot is `0xFF` and
no code is placed inside any slot, so the vectors themselves are intact. Verify
with the check described in `app/Mcu/8051u/Src/interrupt_vectors.asm` before
changing any C251 option, adding or removing a vector, or editing `INTVECTOR`.

Vectors above 31 cannot be written by C251 (`error C168`), so they are reached
through hand-written `LJMP` trampolines in
`app/Mcu/8051u/Src/interrupt_vectors.asm`, with the ISR body hung off a legal
vector via the `CMP_IRQHandler` macro. Their target addresses are hardcoded.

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
