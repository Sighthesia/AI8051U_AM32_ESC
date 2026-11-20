# Ledger — AI8051U AM32 Bootloader Passthrough (Task 1)

- **Plan**: `docs/superpowers/plans/2026-11-18-am32-ai8051u-bootloader-passthrough-implementation.md`
- **Design**: `docs/superpowers/specs/2026-11-18-am32-ai8051u-bootloader-passthrough-design.md`
- **Task**: 1 — resolve bootstrap settings and source-license gates
- **Recorded**: 2026-11-19 (plan is dated 2026-11-18); reworked the same day to state the confidence limits explicitly
- **Outcome**: gates resolved. **Every install and recovery the current tools perform is blocked on a device whose existing settings must be preserved** — loader-only, app-only or combined. Source, host simulators, validators and map/HEX static inspection may proceed; no deployable package and no ISP run.

## 1. Workspace, base commits and hardware policy

| Item | Value |
|---|---|
| ESC worktree | `/home/Sighthesia/.pi/worktrees/am32-bootloader/esc` |
| ESC branch | `feat/am32-bootloader-passthrough` |
| ESC base commit | `84d26ac87ce8b199e20673df657dbfc8d1ee43e5` (same tree as `am32-221-upgrade` at `84d26ac`) |
| FC worktree | `/home/Sighthesia/.pi/worktrees/am32-bootloader/fc` |
| FC branch / base commit | `feat/am32-bootloader-passthrough-fc` / `a7eff7dcde` (read-only for this task) |
| Hardware policy | No serial port opened, no ISP/probe/flash operation, no reset, no throttle/motor command, no electrical measurement |

`ref/` is gitignored and is **not present in the isolated ESC worktree**. The reference
sources below were inspected read-only in the main checkout
`/home/Sighthesia/0_Files/Producing/Hardware/MCU/STC32/AI8051U_AM32_ESC/ref/` and were not
modified. This task changed documentation only; no firmware, tool, protocol, image or
archive file was touched.

## 2. Gate 1 — what the current STC ROM ISP tool can target (settings must be treated as at risk)

### 2.1 The path the repository actually executes

`tools/flash/stcgal_flash.py` builds the flash command with `--skip-options` and without
`-e` (`tools/flash/stcgal_flash.py:270`, `:21-24`). `--skip-options` only skips the
option-byte write after programming; it has no effect on erase
(`tools/flash/vendor/stcgal/frontend.py:163-168`).

For the AI8051U, `stcgal` takes the `Stc8dProtocol` path
(`protocols.py:2141`; auto-detect entry `protocols.py:379-395`). Its model is
64 KiB code, 0 bytes EEPROM (`models.py:52`), so the tool places the settings page inside
the code flash.

Verified from source in this checkout:

1. **The erase command has no range operand.** `Stc8dProtocol` inherits
   `Stc15Protocol.erase_flash` (`protocols.py:1721-1750`), whose entire command is
   `0x03, mode[, 0x00, 0x5A, 0xA5 for BSL >= 0x72]` with
   `mode = 0x00 when erase_size <= flash_size, else 0x01`. There is no address, length,
   page or count field, so a host cannot request a page-selective erase.
2. **Installing runs that same erase.** The standard programming flow
   (`frontend.py:105-168`) loads the HEX and pads it to 512 bytes, calls
   `erase_flash(len(bindata), code_size)` with `code_size = 0x10000`, programs from offset
   0, and only then decides whether to write option bytes. `-e/--erase` uses the same
   primitive (`frontend.py:172-178` calls `erase_flash(code_size, code_size)`).
3. **The tool model puts the settings in code flash.** `AI8051U-34K64` is
   `code=65536, eeprom=0` (`models.py:52`), and the board must run with the data-flash
   region at 0 (`docs/FLASHING.md` §5), so `0xFFF800` is code flash rather than a separate
   EEPROM segment the erase could avoid.
4. **No supported image can carry the page.** The wrapper refuses any image whose last
   byte reaches `0xFFF800` (`tools/flash/stcgal_flash.py:60-61`, `:235-236`).

Not verified here: the actual extent of the `0x03` command on an AI8051U. This task ran no
hardware, and this checkout holds no local copy of the STC ISP protocol documentation, so
the vendored comment at `protocols.py:1725` ("Note that this protocol always seems to
erase everything") is the tool author's observation, not a device confirmation. The ruling
below does not depend on settling that question: an erase the host cannot restrict is
already enough to make the settings unsafe to assume.

### 2.2 Which ranges the settings live in

Two different ranges are in play and both must be protected:

| Region | Range | Basis |
|---|---|---|
| Actual IAP settings page | `[0xFFF800, 0xFFFA00)` (512 B) | `EEPROM_START_ADD` = `0xFFF800`, `EEPROM_RESERVED_SIZE` = 512, `EEPROM_END_ADD` = `0xFFF9FF` (`firmware/Inc/targets.h:217-223`); layout in `firmware/Mcu/8051u/Inc/eeprom.h` |
| Project-protected tail region | `[0xFFF800, 0x1000000)` (2 KiB) | Keil `ReserveString` `0xFFF800-0xFFFFFF` (`firmware/DirectApp/AI8051U_DirectApp.uvproj:302`, `:794`), and the wrapper's image bound `last byte < 0xFFF800` (`tools/flash/stcgal_flash.py:60-61`, `:235-236`) |

The application reads and rewrites only the 512-byte page: `eeprom_range_ok()` rejects any
write outside `[EEPROM_START_ADD, EEPROM_END_ADD + 1)`
(`firmware/Mcu/8051u/Src/eeprom.c:81-89`). The guard that keeps generated images out of
the top of the flash is wider: it rejects the whole 2 KiB tail. A bootloader, BootApp,
manifest page and validator therefore must keep both invariants — never touch
`[0xFFF800, 0x1000000)`, and link or write nothing above `0xFFF7FF`.

### 2.3 Consequence for the current settings

- The board must have the data-flash (EEPROM) region set to 0, so all 64 KB are code
  flash (`docs/FLASHING.md` §5.1-§5.4, citing manual 21.4.1 for the EEPROM-region
  address rule), and the vendored model agrees: code 65536, EEPROM 0.
- Any erase of the code flash therefore reaches the page, and `--skip-options` does not
  help: it suppresses the option-byte write, not the erase.

**Finding**: the current tools offer no way to install or restore firmware on this board
without an erase the host cannot restrict to a range, and no way to read the page back
first. **Settings must be treated as possibly lost** by any such run — for a loader-only
image, an app-only image and a combined package alike. This is a precaution taken because
the loss cannot be excluded, not a measured whole-chip erase.

**Open confirmation**: the erased extent is not confirmed by hardware or by the official
STC ISP documentation available in this checkout. `docs/FLASHING.md:86` states that `-e`
"wipes all 64 KB"; that sentence carries the same unconfirmed extent and should be
reworded to match this ledger once the ISP documentation is checked. Correcting
`docs/FLASHING.md` is out of scope for this task, which edits only the ledger and the
design.

## 3. Gate 2 — can the current settings be preserved or reprovisioned without hardware?

### 3.1 No read path exists

- `stcgal` implements handshake, calibrate, erase, program, options and disconnect. It
  implements **no flash-read command**, so nothing on the host can return the current page.
- The UID is only a by-product of the destructive erase: `erase_flash()` stores
  `response[1:8]` when the reply is at least 8 bytes (`protocols.py:1746-1748`), and the
  value is printed only in `program_options()` (`protocols.py:1819-1820`), which the
  mandatory `--skip-options` skips.
- **`-D/--debug` is raw packet debug, not a probe or detection mode.** It only sets
  `self.protocol.debug = opts.debug` (`frontend.py:82`; option declaration `:279`) and
  makes `dump_packet()` print every packet as hex to stderr (`protocols.py:112-116`,
  `:183`). What behaves like a probe is invoking stcgal with no code image and no `-e`: it
  reports the model/status and disconnects without erasing (`frontend.py:226-231`). A
  read-only probe therefore sends no erase, obtains no erase UID and prints none.
- If a **separately authorized install** runs with debug enabled, the raw erase reply in
  that dump may contain the UID bytes. Do not send an extra erase to obtain the UID, and do
  not turn on option-byte writes (`program_options()` is the other place the UID is
  printed) to obtain it.
- The current application exposes no settings export: `ESC_BUS_PROTOCOL.md:824` states
  the parameter write channel is not implemented, and `firmware/Src/escbus_app.c:451`
  explicitly leaves `PARAM_REQ`/`NODE_*` unhandled. The type constants in
  `firmware/Inc/escbus.h:47-48` are declarations, not a read service.
- Therefore there is no non-hardware way to capture the present 512 bytes before the
  destructive ISP install. A backup cannot be invented, and a combined image cannot
  restore bytes that were never read.

### 3.2 Can deterministic defaults substitute?

`firmware/Src/bench_run.c:359-...` (`directAppBenchEnsureSettings()`) writes a fully
deterministic bench block when the page is blank or carries an older `BENCH` revision.
That is **reprovisioning from source macros**, not preservation of the current page. It
is valid only if the operator can establish that the installed page is the source-defined
bench block; the firmware itself leaves any non-`BENCH` page untouched
(`bench_run.c:379-386`), which means an unknown field configuration may be present. The
repo has no record that proves the current page contents.

### 3.3 Decision

**NO-GO for every install and recovery the current tools perform over STC ROM ISP on a
device whose existing settings must be preserved.** The block is not specific to a combined
package: a loader-only image, an app-only image and a combined package all reach the same
unrestrictable erase, and none of them can read the page back first. Silently discarding
the settings is not acceptable, so the block stands until a pre-ISP read plus a tested
restore path exists, or the user explicitly accepts deterministic reprovisioning.

Later tasks may produce source, host-only simulators, unit tests, validators and map/HEX
static evidence for **separately built, non-deployable** Bootloader and BootApp artifacts.
They must not prepare a deployable combined package and must not run ISP. Bootloader,
BootApp and manifest code must never erase or write `[0xFFF800, 0x1000000)`, and no linked
image may extend above `0xFFF7FF`.

### 3.4 Safe options (documented, none implemented here)

| Option | Status | Constraint |
|---|---|---|
| S1. Bench-only deterministic reprovision | Possible only after explicit operator confirmation | Requires proof that the page is the source-defined `BENCH` block; loses any tuned values; not a backup; bench-only |
| S2. Add a read-only settings export to the running app (ESC Bus `PARAM_RSP` or serial diagnostic), capture before ISP, restore through app-owned provisioning | Future work; not available now | Needs protocol implementation plus separately authorized hardware; cannot be assumed in this plan |
| S3. Operator reprovision from an authoritative recorded profile | Blocked | No authoritative 512-byte record exists in the repository; do not fabricate one |
| Include settings bytes in the ISP image | Rejected | Contents unknown, and `stcgal_flash.py:235-236` rejects images reaching `0xFFF800` |
| `stc-isp`, option-byte edits, `--eeprom-image` workarounds | Rejected | `docs/FLASHING.md` §5.3-§5.4: option writes have already stopped a board from booting; the wrapper forbids them |

**Conditions to lift the block**: (a) an authorized, repeatable pre-ISP read of the
512-byte page plus a tested restore/provision path, or (b) an explicit user decision to
accept deterministic reprovisioning with the loss of tuned/calibration values stated.
The electrical return gate and all other deployment gates remain in force independently.

### 3.5 Consequences for later tasks

- Task 3 may build the separate Bootloader/BootApp source and map/HEX validators for
  **non-deployable** artifacts, on map/HEX static evidence only. It may not prepare a
  deployable combined package and may not run ISP. The bootloader still must remove the
  settings-byte jump marker and `UPDATE_EEPROM_ENABLE`, and must never write the settings
  page or the tail region.
- Task 6's UID registry starts empty and uses manual records only. Under the mandatory
  `--skip-options`, stcgal does not print the UID it received in the erase reply; no UID
  may be fabricated. A separately authorized install run with `-D` may expose the UID in
  the raw erase dump — that is the only current capture route besides a reviewed host-side
  print change. Never issue an extra erase for the UID and never enable option-byte writes
  to get it.
- Task 7 must report deployment and settings preservation as blocked, not as unverified
  success.

## 4. Gate 3 — reference bootloader license (NO CODE COPY)

| Item | Finding |
|---|---|
| Reference tree | `ref/Icey7122_AM32_AI8051U/AM32_Bootloader_AI8051U` |
| License files | None: no `LICENSE`, `COPYING` or `NOTICE` under the reference tree |
| Source headers | No `SPDX`, `Copyright`, `GPL` or `license` marker in `.c`, `.h` or `.md` (zero grep hits) |
| README | One line: `AM32_Bootloader for STC8051U/AI8051U` |
| Stated origin | `bootloader/main.c:1-4`: "based on https://github.com/AlkaMotors/AT32F421_AM32_Bootloader" |
| Sibling upstream | `ref/AM32-bootloader/LICENSE` is GPL-3.0; `firmware/LICENSE` in this repository is also GPL-3.0 |
| Provenance commit | Not recorded for the Icey7122 port; the exact fork/revision and its license grant are unproven |

**Ruling**: the local reference checkout does not establish a license for the exact port.
**No code is copied from `ref/Icey7122_AM32_AI8051U`.** Later implementation must be an
independent adaptation based on documented behavior, citing the repository URL/path
without copying source. The GPL-3.0 lineage makes future reuse plausible only after a
provenance review proves which source and license apply; that review is not part of
Task 1 and does not unblock the settings gate.

## 5. Evidence index

| Topic | Path |
|---|---|
| Wrapper command / image bounds | `tools/flash/stcgal_flash.py:21-24`, `:235-236`, `:250-270` |
| stcgal flow | `tools/flash/vendor/stcgal/frontend.py:105-168`, `:172-178` |
| stcgal erase / UID / options | `tools/flash/vendor/stcgal/protocols.py:1721-1750`, `:1819-1820`, `:1987`, `:2141` |
| stcgal debug vs probe behavior | `tools/flash/vendor/stcgal/frontend.py:82`, `:226-231`, `:279`; `protocols.py:112-116` |
| Tail region reserve / image bound | `firmware/DirectApp/AI8051U_DirectApp.uvproj:302`, `:794`; `tools/flash/stcgal_flash.py:60-61`, `:235-236` |
| AI8051U model (64 KiB code, 0 EEPROM) | `tools/flash/vendor/stcgal/models.py:50-52` |
| Board flashing rules / EEPROM = 0 | `docs/FLASHING.md` §1, §2, §5 |
| Settings layout | `firmware/Inc/targets.h:217-223`, `firmware/Mcu/8051u/Inc/eeprom.h` |
| Settings read/write | `firmware/Mcu/8051u/Src/eeprom.c:81-89`, `:151-157`, `:391-...` |
| Bench reprovision | `firmware/Src/bench_run.c:215-259`, `:359-...` |
| No app parameter channel | `firmware/Inc/escbus.h:47-48`, `firmware/Src/escbus_app.c:451`, `docs/ESC_BUS_PROTOCOL.md:824` |
| Reference license absence | `ref/Icey7122_AM32_AI8051U/AM32_Bootloader_AI8051U/README.md`, `.../bootloader/main.c:1-4` |
| Sibling GPL-3.0 license | `ref/AM32-bootloader/LICENSE`, `firmware/LICENSE` |

## 6. Verification performed (host-only)

- Read the paths above; no port was opened and no ISP command was constructed or run.
- `python3 tools/flash/stcgal_flash.py --selftest` — validates the vendored tree and the
  image map without opening a serial port.
- `git diff --check` and `git diff --cached --check` — whitespace/conflict check before
  commit; both pass.

## 7. Residual risks

1. The erased extent is unconfirmed: the STC AI8051U manual / official ISP protocol was
   not reviewed in this checkout (no local copy) and no hardware was exercised. The block
   rests on the erase command's lack of any range operand, the fact that normal installing
   runs that command, the tool model placing the settings in code flash, and the vendored
   "erases everything" comment. Treat the settings as at risk; do not document a proven
   whole-chip erase.
2. `docs/FLASHING.md:86` still describes `-e` as wiping all 64 KB; that unverified extent
   should be corrected in the same way later. It was not edited here.
3. The current 512-byte page contents are unknown; no repository record proves them.
4. stcgal does not surface the UID under `--skip-options`; capture needs a separately
   authorized install run with `-D`, and no extra erase may be issued for it.
5. The electrical return-path gate is independent and still unresolved.
6. If the settings page is later proven to hold the deterministic bench block, S1 is a
   bench-only reprovision, not a preservation path; field use remains blocked.
