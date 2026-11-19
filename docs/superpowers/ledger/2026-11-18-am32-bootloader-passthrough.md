# Ledger — AI8051U AM32 Bootloader Passthrough (Task 1)

- **Plan**: `docs/superpowers/plans/2026-11-18-am32-ai8051u-bootloader-passthrough-implementation.md`
- **Design**: `docs/superpowers/specs/2026-11-18-am32-ai8051u-bootloader-passthrough-design.md`
- **Task**: 1 — resolve bootstrap settings and source-license gates
- **Recorded**: 2026-11-19 (plan is dated 2026-11-18)
- **Outcome**: gates resolved. **A field-installable combined bootstrap image is blocked.** Source, host simulators, validators and map/HEX inspection may proceed.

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

## 2. Gate 1 — what the STC ROM ISP erases (CONFIRMED: the whole 64 KB)

### 2.1 The path the repository actually executes

`tools/flash/stcgal_flash.py` builds the flash command with `--skip-options` and without
`-e` (`tools/flash/stcgal_flash.py:270`, `:21-24`). `--skip-options` only skips the
option-byte write after programming; it has no effect on erase
(`tools/flash/vendor/stcgal/frontend.py:163-168`).

For the AI8051U, `stcgal` takes the `Stc8dProtocol` path
(`protocols.py:2141`; auto-detect entry `protocols.py:379-395`). Its model is
64 KiB code, 0 bytes EEPROM (`models.py:52`), so the settings page
`0xFFF800..0xFFFFFF` is inside the code flash.

The standard programming flow is:

1. load the HEX, pad it to 512 bytes
   (`frontend.py:105-160`);
2. `erase_flash(len(bindata), code_size)` where `code_size` is `0x10000`
   for this MCS-251 model (`frontend.py:120-124`, `:163`);
3. `program_flash(bindata)` from code offset 0 (`frontend.py:164`);
4. skip option bytes when `--skip-options` is set (`frontend.py:165-168`).

`Stc8dProtocol` inherits `Stc15Protocol.erase_flash` (`protocols.py:1721-1750`). The
entire command is:

```
0x03, mode[, 0x00, 0x5A, 0xA5 for BSL >= 0x72]
mode = 0x00 when erase_size <= flash_size, else 0x01
```

There is **no address, length, page or range operand**. The command therefore cannot
express a page-selective erase. The same function is used by the `-e/--erase` path
(`frontend.py:172-178` calls `erase_flash(code_size, code_size)`), which is why
`docs/FLASHING.md:86` says `-e` wipes all 64 KB: it is the same whole-flash primitive as
a normal programming run.

The vendored source states the conclusion directly at `protocols.py:1725`:
"Note that this protocol always seems to erase everything."

### 2.2 Consequence for the settings page

- Settings are pinned at `0xFFF800` for 512 bytes
  (`firmware/Inc/targets.h:217-223`; layout in `firmware/Mcu/8051u/Inc/eeprom.h`).
- The board must have the data-flash (EEPROM) region set to 0, so all 64 KB are code
  flash (`docs/FLASHING.md` §5.1-§5.4, citing manual 21.4.1 for the EEPROM-region
  address rule). The AI8051U model in the vendored tool agrees: code 65536, EEPROM 0.
- A whole-code-flash erase therefore returns the settings page to `0xFF`.
- The supported wrapper refuses any image whose last byte reaches `0xFFF800`
  (`tools/flash/stcgal_flash.py:235-236`). A combined image cannot carry the settings
  page through this flow even if its contents were known.

**Finding**: installing a bootloader over the current stcgal path necessarily erases the
current 512-byte settings. `--skip-options` does not preserve them, and `-e` is not the
cause (normal programming runs the same erase).

**Documentation note**: the AI8051U datasheet is an external reference (linked from
`ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/README.md`); no local copy exists in this
checkout, so the manual was not re-opened during this task. The command-shape argument
above is structural and does not depend on an unverified manual page. `docs/FLASHING.md`
§5.2 already records the manual 21.4.1 EEPROM-region rule used by the board.

## 3. Gate 2 — can the current settings be preserved or reprovisioned without hardware?

### 3.1 No read path exists

- `stcgal` implements handshake, calibrate, erase, program, options and disconnect. It
  implements **no flash-read command**; the only UID source is the response to the
  destructive erase command (`protocols.py:1746-1750`), and the UID is printed only in
  `program_options()` (`protocols.py:1819`), which is skipped by the mandatory
  `--skip-options`. The `-D/--debug` detect path only connects, prints model/status and
  disconnects (`frontend.py:225-232`), so it exposes no UID and no flash contents.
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

**NO-GO for a field-installable combined bootstrap image.** The current settings cannot
be preserved or safely reprovisioned without hardware, and silently discarding them is
not acceptable. Later tasks may produce source, host-only simulators, unit tests,
validators, maps/HEX evidence and non-field artifacts, but must not archive or install a
combined field image, and bootloader code must never erase or write
`0xFFF800..0xFFFFFF`.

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

- Task 3 may build the separate Bootloader/BootApp source and map/HEX validators, but may
  not produce or archive a field-installable combined image. The bootloader still must
  remove the settings-byte jump marker and `UPDATE_EEPROM_ENABLE`, and must never write
  the settings page.
- Task 6's UID registry starts empty and uses manual records only. Under the mandatory
  `--skip-options`, the current stcgal does not print the UID that it obtained from the
  erase response; no UID may be fabricated. Capturing it requires a separately authorized
  install/capture or a reviewed host-side print change.
- Task 7 must report the field image and settings preservation as blocked, not as
  unverified success.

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
| stcgal flow | `tools/flash/vendor/stcgal/frontend.py:105-168`, `:172-178`, `:225-232` |
| stcgal erase / UID / options | `tools/flash/vendor/stcgal/protocols.py:1721-1750`, `:1819`, `:1987`, `:2141` |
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
- `git diff --check` — whitespace/conflict check before commit.

## 7. Residual risks

1. The STC AI8051U manual was not re-opened in this checkout (no local copy). The
   whole-flash conclusion rests on the erase command's lack of any range operand plus the
   vendored "erases everything" comment and the board's documented 64 KB code layout.
2. The current 512-byte page contents are unknown; no repository record proves them.
3. stcgal does not surface the UID under `--skip-options`; UID enrollment remains
   manual/separately authorized.
4. The electrical return-path gate is independent and still unresolved.
5. If the settings block is later proven to be the deterministic bench block, S1 is a
   bench-only reprovision, not a preservation path; field use remains blocked.