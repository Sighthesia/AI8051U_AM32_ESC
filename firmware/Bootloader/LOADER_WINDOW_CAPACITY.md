# Loader window capacity: measurement and refusal

Status: **capacity refusal record for the independent bootloader image.** The
fixed loader window `[0xFF0000, 0xFF1000)` cannot hold the update stack that
already exists, so no target glue was added to the loader profile and no
deployable image exists. `ESCUPDATE_APP_ORIGIN` (`0xFF1000`), the manifest page
(`0xFFF600`), the settings/protected tail (`0xFFF800`), the DirectApp profile,
the BootApp profile and every archived image are unchanged.

The refusal is machine-checked by `BC-01` .. `BC-08` in
`firmware/Bootloader/tools/verify_boot_profiles.py`; the numbers below are that
check's detail output for the artifacts in this worktree.

## 1. Verdict

```text
REFUSED: measured maintenance boundary 9944 B > loader window 4096 B;
shortfall 5848 B before any loader-only glue, 9224 B beyond the current
image's 720 B free; minimum page-aligned APP_ORIGIN for this maintenance
boundary alone would be 0xFF2800 against the unchanged 0xFF1000
```

`0xFF2800` is only the **maintenance-boundary-alone floor** (the page-aligned
ceiling of 9,944 B). It is not a candidate origin: the measured loader-only
787 B already raises the floor to `0xFF2A00` (section 3), and the UART driver,
the IAP backend, any interrupt vector and the app hand-off are not counted at
all. The verdict's number is a lower bound on the growth, not an address the
layout should adopt.

The measured maintenance stack alone — the code the loader must run to accept
and apply an update — is **9,944 bytes** of code plus constants. The whole
loader window is **4,096 bytes**. This is not a tight fit that a smaller
translation unit might rescue: the boundary exceeds the entire window by 5,848
bytes before a single line of loader-only glue, UART driver or C251 IAP backend
exists.

## 2. Measured evidence

Both measurements come from the recorded no-flash C251 builds of the two
committed profiles. Each number is cross-checked by the validator against the
map's own `Program Size` line, so a map and its summary cannot disagree
silently.

| Item | Loader `BootloaderValidation` | Maintenance boundary `BootApp` |
|---|---|---|
| Project | `firmware/Bootloader/AI8051U_Bootloader.uvproj` | `firmware/BootApp/AI8051U_BootApp.uvproj` |
| Map | `firmware/Bootloader/Listings/Bootloader/AI8051U_Bootloader.map` | `firmware/BootApp/Listings/BootApp/AI8051U_BootApp.map` |
| Code/constant sections | 39 | 138 |
| Linked bytes | **3,376** | **9,944** |
| `Program Size` | `code=3369 const=7` | `code=9928 const=16` |
| Address range | `0xFF0000..0xFF0D2F` | `0xFF1000..0xFF36D7` |
| Reset section | `?CO?start251?4` at `0xFF0000` | `?CO?START251?4` at `0xFF1000` |
| Startup runtime | `?C_C51STARTUP` present | `?C_C51STARTUP` present |
| Interrupt vectors | 0 (`?PR?IV?` absent) | 0 (`?PR?IV?` absent) |
| As share of window | 3376 / 4096, **720 free** | 9944 / 4096, **5848 over the whole window** |
| HEX artifact | `firmware/Bootloader/Objects/Bootloader/AI8051U_Bootloader.hex`, 3,376 data bytes, SHA256 `319eb3a70ca9a4bb076827b709457d1e2f8fad96d7925834a1f0ac55071dd17a` | `firmware/BootApp/Objects/BootApp/AI8051U_BootApp.hex`, 9,944 data bytes, SHA256 `443cac7c9700a21c5e34fa3db86058ecce6feb2e08a45ff9d00f5c319622c7f1` |

Loader window, checked as a fixed contract (`BC-01`):
`ESCUPDATE_APP_ORIGIN=0xFF1000` from `firmware/Inc/escupdate_protocol.h`,
`IROM(0xFF0000-0xFFFFFF)`, no `CodeBaseAddress`, no `INTVECTOR`, and an L251
reserve that is exactly `[0xFF1000, 0x1000000)` (currently
`0xFF1000-0xFFFFFF`). Window = `0xFF1000 - 0xFF0000` = **4,096 bytes**.

Entry points, both inside their own window: the loader HEX starts `02 0C AB` at
`0xFF0000`, an `LJMP` inside the `0xFF0000` bank to `0xFF0CAB` (`?C_C51STARTUP`,
`0xFF0CAB..0xFF0CBD`, followed by `?C_C51STARTUP?3` at `0xFF0CBE..0xFF0CC0`). The
BootApp HEX starts `02 34 9C` at `0xFF1000`, an `LJMP` to `0xFF349C` (`main`),
emitted from its local `START251.A51`. The fixed hardware slots at
`0xFF0003 + 8n` are empty in **both current profile maps**: neither map contains
a `?PR?IV?` section, which is why the `Interrupt vectors` row above reports 0
for both profiles. That is a property of these two profiles, not of the tree:
`firmware/Mcu/8051u/Src/uart.c`
does declare `escbusUartISR` with `INTERRUPT(UART1_VECTOR)`, but neither loader
profile links that driver (`BC-07`). No vector bytes can be reclaimed from the
current maps. Any future ISR slot would be counted automatically, because the
measurement sums every `CODE`/`HCONST` section, not just named functions.

Where the 9,944 bytes go (same map, sections grouped by name; the remainder is
the C251 runtime and the MDU32/TFPU helpers, 185 B):

| Group | Bytes |
|---|---|
| `escbus.c` legacy parser (`?ESCBUS*`) | 3,003 |
| maintenance state machine (`?ESCUPDATE_MAINT*`, adapter excluded) | 2,251 |
| protocol layer (`?ESCUPDATE_*` non-maintenance) | 1,921 |
| typed maintenance adapter/gate (`?ESCUPDATE*MAINT*ADAPTER*`) | 1,797 |
| boot window policy (`?BOOT_WINDOW*`) | 604 |
| BootApp entry/glue stand-ins (`?BOOTAPP_*`) | 158 |
| startup (`?CO?START251?4`, `?C_C51STARTUP*`) | 25 |

Largest single section: `?PR?ESCUPDATE_MAINT_ADAPTER_HANDLE?_?ESCUPDATE_MAINT_ADAP`
(truncated name) at 1,257 bytes.

## 3. Why this is a lower bound, not the final size

The merged loader image is strictly larger than the 9,944-byte measurement. The
measurement deliberately omits, and the validator proves it omits (`BC-06`,
`BC-07`):

1. **The loader's own code**, already measured in the loader image: 787 bytes
   (`?PR?MAIN?BOOTLOADER_MAIN` 248, `bootloader_validation.c` clock/timer/range
   helpers 532, placeholder-UID constants 7).
2. **The C251 IAP backend.** `firmware/Bootloader/Src/bootloader_iap.c`
   implements the sequencing and readback rules only, behind the injected
   `bootloader_iap_flash_t` callbacks; the backend that would drive the IAP
   registers does not exist. Neither loader profile links that file, so none of
   its bytes are in either column above.
3. **The UART driver.** The product's `firmware/Mcu/8051u/Src/uart.c` and
   `eeprom.c` are linked only by DirectApp. The transport send path, the
   maintenance receive plumbing and the app hand-off/trampoline are not written.

Adding only item 1 (`9944 + 787 = 10,731` bytes) raises the floor to `0xFF2A00`.
That is still only a floor for the measured pieces: the UART driver, the IAP
backend, any future interrupt vector and the app hand-off/trampoline are
uncounted. Items 2 and 3 are unmeasured, so no merged size and no merged map is
claimed here; a merged build is refused rather than attempted, because the
union cannot fit `[0xFF0000, 0xFF1000)` under any assignment of the remaining
720 bytes.

## 4. Arithmetic of the layout, kept unchanged

| Quantity | Value |
|---|---|
| Loader window now | 4,096 B (`0xFF0000..0xFF0FFF`) |
| Free bytes in it now | 720 B (`0xFF0D30..0xFF0FFF`) |
| Measured boundary | 9,944 B |
| Shortfall vs the whole window | **5,848 B** |
| Shortfall vs the current free space | **9,224 B** |
| Minimum page-aligned `APP_ORIGIN` floor, maintenance boundary alone | `0xFF2800` (+6,144 B of loader window) |
| Minimum page-aligned `APP_ORIGIN` floor, with the measured loader-only 787 B | `0xFF2A00` (+6,656 B) |
| Application window now (`0xFF1000..0xFFF5FF`) | 58,880 B |
| Application window at `0xFF2800` | 52,736 B (−6,144 B) |
| Application window at `0xFF2A00` | 52,224 B (−6,656 B) |

Both `APP_ORIGIN` rows are floors, not candidate addresses: they do not include
the UART driver, the IAP backend, any interrupt vector or the app hand-off.

## 5. Decision this record asks for (not implemented)

The 4 KiB window is a shared contract, not a loader-local setting, so the choice
belongs to whoever owns `ESCUPDATE_APP_ORIGIN` in both repositories. Nothing
below has been done.

- **A. Move the application origin.** Raise `ESCUPDATE_APP_ORIGIN` to at least
  `0xFF2800`, and to the measured value of a real merged loader once one
  exists. Consequences: the manifest page, settings page and protected tail stay
  where they are; `ESCUPDATE_APP_ORIGIN`/`ESCUPDATE_APP_LIMIT` change in
  `firmware/Inc/escupdate_protocol.h` *and* in the flight-controller copy
  (`python3 tools/escbus/check_sync.py --other <fc-repo>`); the app window
  shrinks by the same amount (table above); DirectApp stays at `0xFF0000` for
  the archived images and would need a bootloader-compatible build at the new
  origin for any future install.
- **B. Keep the window and split the responsibility.** Let the 4 KiB loader only
  decode the manifest, verify the image CRC and jump, and leave the maintenance
  conversation to an app-side image. This keeps the current layout but no longer
  yields an *independent* loader with update capability, and the first install
  still needs a provisioning path.
- **C. Shrink the stack inside 4 KiB.** Only viable if a measured rebuild lands
  below 4,096 bytes; the parser (3,003 B) and adapter/gate (1,797 B) are the
  largest candidates. This is unverified and would trade protocol coverage for
  space, so it is recorded as an option, not a plan.

## 6. How the refusal is verified

```bash
python3 -B firmware/Bootloader/tools/verify_boot_profiles.py
python3 -B -m unittest discover -s firmware/Bootloader/tools -p 'test_verify_boot_profiles.py'
```

`BC-01` pins the window and its derivation; `BC-02`/`BC-04` require both maps
and a parseable `Program Size`; `BC-03`/`BC-05` require each image to match its
own summary, to sit inside its own range and to start at its reset section;
`BC-06`/`BC-07` prove the measurement omits the loader-only sources and both
hardware drivers; `BC-08` is the verdict. It fails closed in both directions: no
map, no layout or inconsistent arithmetic yields `UNPROVEN`, and a boundary that
would now fit yields `CAPACITY AVAILABLE` (a stale refusal), both FAIL.

Negative verification (temporary copies only, in the unit tests): a section
placed above `0xFF1000`, a `Program Size` that disagrees with the sections, a
loader map whose reset moved off `0xFF0000`, a boundary section outside
`[0xFF1000, 0xFFF600)`, a reserve without the loader window, a reserve that
starts at `0xFF0000` and swallows the window, an `INTVECTOR` relocation in the
loader target, a moved `ESCUPDATE_APP_ORIGIN`, a loader-only source inside the
boundary project, a loader-only object injected into the boundary map, and a
flash/UART driver inside the loader profile each make the corresponding check
FAIL.

Reproduce the two maps with the documented no-flash builds (no ISP, no hardware):

```bash
UV4=~/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe
(cd firmware/Bootloader && WINEPREFIX=~/.local/share/c251-wine wine "$UV4" \
   -r AI8051U_Bootloader.uvproj -t BootloaderValidation -j0 -o /tmp/boot_build.log)
(cd firmware/BootApp && WINEPREFIX=~/.local/share/c251-wine wine "$UV4" \
   -r AI8051U_BootApp.uvproj -t BootApp -j0 -o /tmp/bootapp_build.log)
```

The artifacts used here are the recorded builds of those two commands; this
increment did not rebuild them and did not flash anything.

## 7. What this record does not claim

- No merged loader image, no linker map for a functional loader, no deployable
  or installable image, and no change to any layout constant.
- No hardware behaviour: no IAP command was executed, no flash page was erased
  or programmed, and the host IAP model is not evidence of silicon behaviour.
- No timing claim: the 1 µs tick and the boot-window deadline remain static
  assumptions until a bench measurement exists (see `README.md`).
- No claim that options A, B or C are approved; the Task 1 settings/ISP gate
  still blocks every install and recovery.
