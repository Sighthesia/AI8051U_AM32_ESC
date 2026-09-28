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
- `tools/` holds host-side scripts. `debug-link.py` is the P3.0/P3.1 console,
  `test-debug-link.py` exercises it against a pty fake board, `build-app.sh`
  wraps the Keil build, `make-app-image.py` produces the STC-ISP image, and
  `esc-status.py` queries the control port.
- `docs/debug-link-protocol.md` is the normative debug-link spec.
- `docs/ref/` contains reference firmware copies and is not part of the active target.

## Build

Prefer the wrapper, which also produces the merged image STC-ISP needs:

```bash
tools/build-app.sh safe    # production: power stage compiled OFF, no diagnostics
tools/build-app.sh diag    # bring-up: debug console ON, power stage still OFF
tools/build-app.sh ledblink # locate: console ON + P4.1 stage LED, stage OFF
tools/build-app.sh bench   # bench: debug console + power stage ON
```

It drives the same uVision command underneath. Three targets exist and must not
be confused:

| Target | `ESC_POWER_STAGE_ENABLE` | `ESC_DEBUG_CONSOLE` | OutputName | `code` |
| --- | --- | --- | --- | --- |
| `AM32` | 0 | 0 | `AM32_AI8051U` | 16514 |
| `AM32_DIAG` | 0 | 1 | `AM32_AI8051U_diag` | 16595 |
| `AM32_LEDBLINK` | 0 | 1 | `AM32_AI8051U_ledblink` | 16841 |
| `AM32_BENCH` | 1 | 1 | `AM32_AI8051U_bench` | 16853 |

- `AM32` is the safe build: the power stage is compiled off, so the motor
  cannot spin no matter what the control serial port says. `spin` over the debug
  console is a no-op there. **But it has no observable signal**: no LED, power
  stage off, and `ESC_DEBUG_CONSOLE=0` leaves P3.0/P3.1 inert. Nothing can
  distinguish "the C251 image is not running" from "UART1 is not working", and
  those need completely different fixes.
- `AM32_DIAG` is the bring-up build: debug console on, power stage still
  locked. The boot banner and the 10 Hz heartbeat on P3.0/P3.1 prove the image
  executes and the clock is right, while the motor still cannot move.
- `AM32_LEDBLINK` adds `ESC_BOOT_LED=1`, which drives `P4.1` (where `LED1`
  hangs) as a plain GPIO to flash the boot stage: 1 flash per stage passed,
  then 1 Hz while the main loop lives. Use it when the serial port says
  nothing, since it needs no host at all. Blanking blocks the main loop, so
  it is off by default and must stay off with a motor attached.
- `AM32_BENCH` is for when the motor is actually connected.

Use `AM32_DIAG` first, then `AM32_BENCH`. Never skip to `bench` — you want the
firmware proven alive before the power stage is live.

Manual invocation, if needed:

```bash
export WINEPREFIX=~/.local/share/c251-wine
wine "$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/uVision.com" -b ~/0_Files/Producing/Hardware/MCU/STC32/AI8051U_AM32_ESC/app/AM32_AI8051U.uvproj -t AM32 -o /tmp/uv4-am32-build.log
```

Use `-r` for a full rebuild, `-b` to only relink.

The Wine prefix must use the registered C251 toolchain (`VERSION=5.60`) in `Keil_v5/TOOLS.INI`. This prefix is dedicated to the AM32 target, so disable the `[ARMADS]` section and remove ARM/ARMCLANG compiler registration entries. Otherwise uVision may show `Registered ARM Compiler ignored` or `Version needs to be 5 or higher`; those messages are unrelated to the C251 target.

Expected outputs:

- `app/Objects/AM32_AI8051U.hex` and `app/Objects/AM32_AI8051U_stcisp.hex`
- `app/Objects/AM32_AI8051U_diag.hex` and `app/Objects/AM32_AI8051U_diag_stcisp.hex`
- `app/Objects/AM32_AI8051U_bench.hex` and `app/Objects/AM32_AI8051U_bench_stcisp.hex`
- `app/Listings/AM32_AI8051U.map`

Flash the `_stcisp` file. It is the 0-based merged image that carries the factory
EEPROM at `0xF800`; the plain `.hex` has an erased parameter page, which the
firmware self-heals at boot. Either is flashable — see `tools/make-app-image.py`.

Clean-rebuild baselines (use `-r`; `-b` only relinks and re-reports, so it shows
fewer warnings):

| Target | Result |
| --- | --- |
| `AM32` | `0 Error(s), 121 Warning(s)` |
| `AM32_DIAG` | `0 Error(s), 115 Warning(s)` |
| `AM32_LEDBLINK` | `0 Error(s), 115 Warning(s)` |
| `AM32_BENCH` | `0 Error(s), 109 Warning(s)` |

Of those, 6 / 7 / 7 are `L30` (see Interrupt vectors below), one is `L25` on
`debug_uart_init`, and the rest are `L16` uncalled-segment notices plus
compile-time warnings inherited from upstream. Do not chase them.

## Debug link (P3.0 RX / P3.1 TX)

Normative spec: **`docs/debug-link-protocol.md`**. Firmware and host tool both
reference it; read it before changing the frame.

- `9600 8N1`, bit-banged TX (polling, blocking), RX via start-bit polling plus
  a Timer11 single sample. TX is polled on purpose: an interrupt at 9600 x 4
  oversampling is what starved the 20 kHz commutation loop at 115200.
- After boot the firmware sends a **6-byte binary frame at 10 Hz**
  (`ESC_DEBUG_HEARTBEAT_HZ`), unsolicited. This exists to kill the boot-banner
  race: the banner is printed once at reset for 92 ms, which nobody catches by
  hand. A continuous stream means the host can attach at any time.
- Handshake is the `hello` command, which repeats the banner. A reply proves
  downlink + firmware running + clock correct + image identity. The banner's
  `dbg=` / `pwr=` / `node=` are compile-time constants and are the only
  reliable way to tell which image is in the chip.
- `hb [0..20]` changes the rate at runtime; `hb 0` turns it off. **Do this
  before connecting a motor**: a frame costs 6.25 ms of blocking, which stalls
  `esc_control_poll()` for ~125 of the 20 kHz loops. At 10 Hz that is 6.3 % of
  wall time.

If the board says nothing at all, `speed_debug_stage()` beacons report how far
`main()` got: `S2` after `initCorePeripherals()`, `S3` after the EEPROM
self-heal, `S4` after the version write-back, `S5` in the first main-loop pass.
Each stage repeats its beacon six times, because a host that attaches 200 ms
late would otherwise miss every stage. They are emitted by raw bit-banging
`P3.1`, bypassing `debug_uart`, and each is preceded by a 5 ms/5 ms square wave
that is visible at any baud rate — so "square wave but no ASCII" means the pin
works and the baud is wrong, while "no edges at all" means the pin is not being
driven at all.

```bash
tools/debug-link.py                 # passive: just listen for the heartbeat
tools/debug-link.py --handshake     # then handshake
tools/debug-link.py --set-hz 0      # hb 0, before spinning a motor
tools/beacon-watch.py               # locate how far main() got
tools/test-debug-link.py            # 8 scenarios against a pty fake board
```

Note that STC-ISP flashing proves the BSL is alive, P3.0 works bidirectionally,
and power and ground are fine. It does **not** prove P3.1 is connected: the
ISP header is `U4`/`U8` and `P3.0` alone (`RXD_1`, `U1.6` / `U4.3`) is enough
to flash, so `TXD_1` (`U1.8` / `U4.4`) is frequently left unconnected. That is
the first thing to check when the beacon shows no edges.

Two things that will mislead you:

- **String constants cannot prove code is linked.** C251 puts a translation
  unit's whole string pool into the image even for dead code, so the banner
  format string is present in `AM32` too. Use the `L16` uncalled-segment list.
  `build-app.sh` reports it on every build.
- **`L16` does not mean the code was removed.** It means `IGNORED FOR OVERLAY
  PROCESS`. The segments still occupy CODE space, so `AM32` now carries ~630
  bytes of never-executed console code. The safety guarantee is the compile-time
  gate in `esc_control.c`, not code size. To verify it, read segment lengths out
  of the map: `CMD_SPIN` is 14 bytes in `AM32` (just the refusal string plus a
  return — too small to hold `line_arg` plus `inject_frame`) and `SPIN_FEED`
  does not exist at all.

The `L30` count follows from the vectors, not the build flags: `AM32` has six,
`AM32_DIAG` and `AM32_BENCH` have seven because they add the Timer11 vector 31.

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
