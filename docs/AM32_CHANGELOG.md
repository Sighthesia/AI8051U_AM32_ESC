# AM32 provenance and change log

This is the **only** traceability file for AM32 source in this repository
(`AI8051U_AM32_ESC`, the reference project: AM32 2.18 trimmed + Direct App
hardware layer).  It records:

1. the verbatim AM32 **2.21** copy under `firmware/AM32Core/upstream/`
   (machine manifest: `docs/AM32_MANIFEST.sha256`);
2. where it came from, at which commit, under which licence;
3. what is **not** covered by the byte-for-byte check, and why;
4. the rules for touching AM32 source in this repository.

Upstream: <https://github.com/am32-firmware/AM32>
Upstream commit: `a47e94c20c19e3b399b131d87499d2bc53b6ce3c` (2026-10-19)
Version: **2.21** (`Inc/version.h`: `VERSION_MAJOR 2`, `VERSION_MINOR 21`,
`EEPROM_VERSION 4`)
License: **GPL-3.0** (`firmware/AM32Core/LICENSE`).  The AM32 core, this
repository's hardware layer, and the resulting firmware image are distributed
under GPL-3.0.  This repository's own `firmware/LICENSE` derives from AM32.

Copied: **2026-10-19** (source tree date of the reference checkout), 36 files,
byte-identical.  The copy was made from the sibling repository
`AI8051U_AM32_ESC_DirectAPP/firmware/AM32Core/upstream/`, which is itself a
verbatim copy of `ref/AM32` at the commit above; both were verified against
`ref/AM32` (36/36 identical) before this file was written.

## Why a 2.21 tree exists in a 2.18 repository

This repository's `firmware/Src/main.c` is a trimmed AM32 **2.18** derivative
(1073 lines, `dshot.c`/`signal.c` removed, `servo.c`/`ushot.c` added).  Upgrading
it means hand-merging every upstream change into that trimmed file, with no way
to prove nothing was missed.

The migration plan
(`AI8051U_AM32_ESC_DirectAPP/docs/UPSTREAM_221_MIGRATION_PLAN.md`) therefore
promotes AM32 2.21 to the single source of truth.  This tree is that source of
truth, staged here **for reference and for a future replacement only**:

* it is **not** in any Keil build target (see `firmware/DirectApp/AI8051U_DirectApp.uvproj`);
* nothing in `firmware/Src/` includes it;
* it is excluded from the C251 build on purpose: it is C99/GNU-attribute ARM
  source and does not compile on C251 as-is (that is what the sibling
  repository's `tools/am32_c90_port.py` generator is for).

## What is NOT covered by the byte-for-byte check

`tools/am32_provenance.py` uses an **explicit whitelist** (`COPY_MAP`), never a
directory scan.  That has two consequences worth stating plainly:

* **`firmware/Mcu/8051u/` is the local hardware layer, not AM32 source.**  It is
  the AI8051U replacement for `Mcu/f051/`, it has no upstream equivalent, and it
  is outside the manifest by construction.  It may be edited normally (it is
  where `initAfterJump()`, `enableCorePeripherals()`, `temp_comp_pwm`,
  `setIndividualRGBLed()` and the EEPROM struct live).  Do not expect the
  provenance check to catch a change there.
* The STM32 CMSIS/LL vendor tree (`Mcu/f051/Drivers/`), the startup/linker files
  (`*.s`, `*.sct`, `*.ld`, `*.svd`, `openocd.cfg`), `system_stm32f0xx.c`,
  `Src/DroneCAN/**` and `tools/**` were **not** copied.  They cannot execute on
  an 8051; keeping them would blur where the platform boundary is.  This is an
  exclusion, not a source edit.
* `firmware/Mcu/8051u/` is also **not** byte-identical to the sibling
  repository's copy any more.  It diverges where the 2.21 Mcu-layer contract was
  added (see section 3), and where its own blockers B1-B5 were addressed.  That
  is expected and tracked there, not here.

## 1. Copy policy

* Every file in section 2 is **byte-identical** to `ref/AM32` at the commit
  above.  No copied AM32 algorithm, constant or default was edited.
* `ref/` is read-only.  `tools/am32_provenance.py` only opens files there for
  reading, hashes them before and after `--sync`, and refuses to continue if
  they changed during the copy.  It also refuses to run if `ref/` has tracked or
  staged files in this repository.
* `--check` re-hashes both the `ref/` source and the copy, and additionally
  requires every copied file to be listed in this document.
* Do **not** hand-edit a file under `firmware/AM32Core/upstream/`.  If a change
  is needed, it belongs either in the local hardware layer, or in a documented
  transform applied by a generator, never in the verbatim copy.
* Upgrading to a newer AM32 release: fetch the new commit into `ref/AM32`,
  update the commit/version/date at the top of this file,
  run `--sync`, review the `docs/AM32_MANIFEST.sha256` diff and this file, then
  run `--check`.

## 2. Verbatim AM32 2.21 copies

`sha256` is of the copy under `firmware/AM32Core/`.  All rows are re-checked by
`python3 tools/am32_provenance.py --check`.

| # | ref/AM32 source | target under `firmware/AM32Core/` | sha256 |
|---|---|---|---|
| 1 | `ref/AM32/Inc/common.h` | `firmware/AM32Core/upstream/Inc/common.h` | `f5059ce3d63bf3512bef992f642fab428c1746536898eab0db0ab7fc6de66f8b` |
| 2 | `ref/AM32/Inc/dshot.h` | `firmware/AM32Core/upstream/Inc/dshot.h` | `301f34b1513c45a9611a77ae7785b59c0a02cc5873736312eb99744cacb80e95` |
| 3 | `ref/AM32/Inc/eeprom.h` | `firmware/AM32Core/upstream/Inc/eeprom.h` | `007015f14a3af1091bbc7a576c6305fc9f17eaa24698a93fad48296edba6a0e7` |
| 4 | `ref/AM32/Inc/firmwareversion.h` | `firmware/AM32Core/upstream/Inc/firmwareversion.h` | `703e42136e9d0ad962a7dc82037e7f41df3116cf207f7873ed5d72a3cdbae42b` |
| 5 | `ref/AM32/Inc/functions.h` | `firmware/AM32Core/upstream/Inc/functions.h` | `e13943f3640b201528ef8d007b1edaa2eacf0d51680b6f5b953bf4e9c7f2df7d` |
| 6 | `ref/AM32/Inc/kiss_telemetry.h` | `firmware/AM32Core/upstream/Inc/kiss_telemetry.h` | `4a583a0c8f36df748ef6aed038c72f3aab5f39d3a7a8df27a219c00e9e71585a` |
| 7 | `ref/AM32/Inc/ntc_tables.h` | `firmware/AM32Core/upstream/Inc/ntc_tables.h` | `84ea399b7a3e380b3fb338ed1a5ab399da8bba5eaa7894606c784df7582a5701` |
| 8 | `ref/AM32/Inc/signal.h` | `firmware/AM32Core/upstream/Inc/signal.h` | `f6bb084ee1960c1e8838959961d68ed79dbda315272f6737597f953ec88282de` |
| 9 | `ref/AM32/Inc/sounds.h` | `firmware/AM32Core/upstream/Inc/sounds.h` | `5266b02f001e2d0c45004624185f8edd3a9be0ebef62860780c53858c8360da9` |
| 10 | `ref/AM32/Inc/targets.h` | `firmware/AM32Core/upstream/Inc/targets.h` | `dd47284f9db1968a8212297ed8dda21a5531295751163ff4de82dbca2a03e442` |
| 11 | `ref/AM32/Inc/version.h` | `firmware/AM32Core/upstream/Inc/version.h` | `d51f9f5c8b37356f44f53d2baf2db5518a0b18a085c058103dc166017e49778d` |
| 12 | `ref/AM32/Src/dshot.c` | `firmware/AM32Core/upstream/Src/dshot.c` | `cb78f145cab02c1b52101c48155fa63ac9ee57d45cb968abf29c8292c5e69a7b` |
| 13 | `ref/AM32/Src/firmwareversion.c` | `firmware/AM32Core/upstream/Src/firmwareversion.c` | `9fbc7738bf2d3fb9e5c111350bcb56ed6d9580a0a2da996c6091034054f7cb9c` |
| 14 | `ref/AM32/Src/functions.c` | `firmware/AM32Core/upstream/Src/functions.c` | `3eeef003abda7438ba6cfbc1201e61ea79a4e55d2eb6cca12d486cca877209c3` |
| 15 | `ref/AM32/Src/kiss_telemetry.c` | `firmware/AM32Core/upstream/Src/kiss_telemetry.c` | `cd07cd93359f8ac04fdb445752f58f66e8aa242d502ebaccf10a105adf38ef08` |
| 16 | `ref/AM32/Src/main.c` | `firmware/AM32Core/upstream/Src/main.c` | `60851ed574a4da01ac91d087aecef3cf2e8215663763848061dbe50b15401c1e` |
| 17 | `ref/AM32/Src/signal.c` | `firmware/AM32Core/upstream/Src/signal.c` | `d715004e43b81dbdd7790ad103af34eed60ca89d6e09ab9a4a8bc19c50cce733` |
| 18 | `ref/AM32/Src/sounds.c` | `firmware/AM32Core/upstream/Src/sounds.c` | `52a738e5be300a32037eb103a522276fdeb507dde21442fd29a519173c5a193c` |
| 19 | `ref/AM32/Mcu/f051/Inc/ADC.h` | `firmware/AM32Core/upstream/Mcu/f051/Inc/ADC.h` | `1bc64fe37b882c8bef925e4eb365520e41f70ec51d95d3ce584b6de069bd5bcc` |
| 20 | `ref/AM32/Mcu/f051/Inc/IO.h` | `firmware/AM32Core/upstream/Mcu/f051/Inc/IO.h` | `a00cc533244277d5c1b0abff665de6227abd27da21d4443a8eb9efbc6488c07a` |
| 21 | `ref/AM32/Mcu/f051/Inc/comparator.h` | `firmware/AM32Core/upstream/Mcu/f051/Inc/comparator.h` | `4d2631ee555ca4c4ba83e8e655677bf5e99050d4ca93598ada33012edf8952d3` |
| 22 | `ref/AM32/Mcu/f051/Inc/main.h` | `firmware/AM32Core/upstream/Mcu/f051/Inc/main.h` | `f1ef1caf8e32f3c3bbd2e95b08e02ba7f4351c3a7721b770267d6259dd55b855` |
| 23 | `ref/AM32/Mcu/f051/Inc/peripherals.h` | `firmware/AM32Core/upstream/Mcu/f051/Inc/peripherals.h` | `8aad60f23b649830a614910c62d7bc8182e8f1ab165b3ba1e81bbbf867da5bad` |
| 24 | `ref/AM32/Mcu/f051/Inc/phaseouts.h` | `firmware/AM32Core/upstream/Mcu/f051/Inc/phaseouts.h` | `a15cea874add3d2b20e926ca81327d3c26b5a00f668bec6069a63ea24e5e5c82` |
| 25 | `ref/AM32/Mcu/f051/Inc/serial_telemetry.h` | `firmware/AM32Core/upstream/Mcu/f051/Inc/serial_telemetry.h` | `449cb243d86a9877f06dea69376d26ce7283f6222fe3ac4f447d8411655f1766` |
| 26 | `ref/AM32/Mcu/f051/Inc/stm32_assert.h` | `firmware/AM32Core/upstream/Mcu/f051/Inc/stm32_assert.h` | `2179b518e0adbd12bfffd2f9a6bb45c428efcff143e7dccafb9605da2ed81099` |
| 27 | `ref/AM32/Mcu/f051/Inc/stm32f0xx_it.h` | `firmware/AM32Core/upstream/Mcu/f051/Inc/stm32f0xx_it.h` | `54808e1d4d4ea2d9ad82b8da1933aa09ecbe46a77ce09ea61e2f7c4490585023` |
| 28 | `ref/AM32/Mcu/f051/Src/ADC.c` | `firmware/AM32Core/upstream/Mcu/f051/Src/ADC.c` | `12bd93fbeb1aa0cce7ee0971a018d6cadc125dcd1cb6c52b25ecd1a78d9fbf39` |
| 29 | `ref/AM32/Mcu/f051/Src/IO.c` | `firmware/AM32Core/upstream/Mcu/f051/Src/IO.c` | `1f7c0c8cb23c3f0f42ba81735ce21bcf216fc5a9bdadb461dc79f3fbe58f3535` |
| 30 | `ref/AM32/Mcu/f051/Src/comparator.c` | `firmware/AM32Core/upstream/Mcu/f051/Src/comparator.c` | `3d66ec187aea1cc882f23d4d47d5e6f8491efdb140fb9f00c0b0ce4eeff06cac` |
| 31 | `ref/AM32/Mcu/f051/Src/eeprom.c` | `firmware/AM32Core/upstream/Mcu/f051/Src/eeprom.c` | `f1c6d88ecc94d0d5a86a4af12b0228554218e6213ebdf1494b160b61952b35fb` |
| 32 | `ref/AM32/Mcu/f051/Src/peripherals.c` | `firmware/AM32Core/upstream/Mcu/f051/Src/peripherals.c` | `3fe67f7dec3ea35a27f9760b5959fa06e9fceda4ede396a8aeb62243e6fa0161` |
| 33 | `ref/AM32/Mcu/f051/Src/phaseouts.c` | `firmware/AM32Core/upstream/Mcu/f051/Src/phaseouts.c` | `c98858339b77b273c063095bcac8e31fb94475142757ed14fe65a1caf53a4537` |
| 34 | `ref/AM32/Mcu/f051/Src/serial_telemetry.c` | `firmware/AM32Core/upstream/Mcu/f051/Src/serial_telemetry.c` | `49f062ae8808e985d34d8278f7222f76ea0b3dd357ba35fea1dbcc0ea4665f5d` |
| 35 | `ref/AM32/Mcu/f051/Src/stm32f0xx_it.c` | `firmware/AM32Core/upstream/Mcu/f051/Src/stm32f0xx_it.c` | `4b5aa3f98c90a888ceec7bd54176950314a963eddc314fc1b48f9e4aa9d5e876` |
| 36 | `ref/AM32/LICENSE` | `firmware/AM32Core/LICENSE` | `3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986` |

## 3. Local hardware layer (`firmware/Mcu/8051u/`) - NOT AM32

`firmware/Mcu/8051u/` is this board's platform implementation: it replaces
`Mcu/f051/Inc/*.h` + `Mcu/f051/Src/*.c`.  It is GPL-3.0 (inherited from AM32 via
this repository's `firmware/LICENSE`) but it is **not** an AM32 copy and is not
hash-protected.

Its origin is the `AI8051U_AM32_ESC` lineage itself (originally authored as
`AM32REF_8051U`, later reduced to the single `AI8051U_DIRECT_APP` target - see
`firmware/Inc/targets.h`).  It is the layer that has been measured on this
bench, which is exactly why it stays hand-editable.

### 3.1 What this repository adds for the AM32 2.21 contract

Staged ahead of the 2.21 `main.c` adoption, so the file can link later without
inventing semantics under time pressure.  **None of these is called by the
current `firmware/Src/main.c`.**

All in `firmware/Mcu/8051u/Src/am32_221_contract.c`, declared in
`firmware/Mcu/8051u/Inc/peripherals.h`:

| symbol | 2.21 source | implementation on AI8051U |
|---|---|---|
| `temp_comp_pwm` | `Src/main.c:335`, `Inc/common.h:34` | Real `uint8_t` global, seeded once from `eepromBuffer.eeppack.comp_pwm` at the end of `loadEEpromSettings()`; `phaseouts.c` reads it instead of the setting (9 sites) |
| `initAfterJump` | `Mcu/f051/Src/peripherals.c:39` | **Empty.** Vector-table copy / SYSCFG clock / SRAM remap / SysTick are Cortex-M0-only and have no AI8051U counterpart; the reset-time setup they stand in for is already done by `initAfterReset()` + `initCorePeripherals()` |
| `enableCorePeripherals` | `Mcu/f051/Src/peripherals.c:563` | **Empty.** The timer/output enables it performs are done by `PWMA_Init()` + `phaseouts.c` per step, and (bench path) by `directAppBenchReleasePwm()` after the driver wake-up. Repeating them here would bypass the Direct App motor-enable gate |
| `setIndividualRGBLed` | `Mcu/f051/Src/peripherals.c:487` (`#ifdef USE_RGB_LED`) | **Empty.** The board has one single-colour status LED on P4.1 and `USE_RGB_LED` is undefined, so no path can call it; it exists so a future 2.21 `main.c` cannot fail to link over a status indicator |
| `getSmoothedCurrent` | `Src/main.c:820` | **Not provided on purpose.** 2.21 defines it inside `main.c`; a second definition would be a duplicate symbol at link time. `Mcu/f051/` does not define it either |

### 3.2 EEPROM layout (bytes 5-16)

`firmware/Mcu/8051u/Inc/eeprom.h` now models bytes 5-16 with the 2.21 field
layout, as a named union (`name.v4.<field>` / `name.firmware_name[12]`) because
C251 rejects an anonymous union member inside a struct.  `firmware/Inc/version.h`
is at `EEPROM_VERSION 4`.

The alias exists because `firmware/Src/bench_run.c` writes the ASCII marker
`"BENCH"` into bytes 5-9 to recognise its own provisioned sector.  Dropping the
`firmware_name` view would break a validated bench image.

Byte 0-4 and 17-191 are unchanged between 2.18 and 2.21; only 5-16 moved.  The
offsets were transcribed by hand from `upstream/Inc/eeprom.h` and are
**UNVERIFIED** against a real AM32 2.21 settings page or a configuration tool.

Neither 2.21 format migration (bytes 5-16 rewrite, `advance_level` rescale) is
applied; the reasons are written next to the code in `loadEEpromSettings()`.
The short version: the 5-16 rewrite would destroy the bench marker, and the
`advance_level` rescale is only correct together with the 2.21 advance formula,
which this port does not use yet.

## 4. Rules for touching AM32 source

1. `firmware/AM32Core/upstream/` is verbatim.  Never edit it to make a build
   pass; that silently diverges from a tree whose whole purpose is to be
   comparable.
2. The local hardware layer may be edited, but a change that alters motor
   behaviour needs bench evidence in `firmware/DirectApp/bench/` (see
   `AGENTS.md`).
3. Adding a second commutation/startup/zero-cross implementation is never an
   accepted fix for a compile error.
4. Anything in `firmware/Inc/version.h` or `firmware/Mcu/8051u/Inc/eeprom.h`
   that changes the on-flash layout must be recorded here, with the migration
   (or the explicit decision not to migrate) written next to the code.
5. `ref/` is read-only and must never be tracked, staged or committed.
