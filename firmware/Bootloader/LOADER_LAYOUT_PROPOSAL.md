# Bootloader / BootApp layout proposal (PROPOSAL — NOT APPROVED, NOT IMPLEMENTED)

Status: **proposal only.** Nothing in this document is approved, built or
implemented. No layout constant was changed for it, no project file was edited,
no image was linked, no ISP operation was performed and no hardware was
touched. This file adds no deployable or installable artifact, and it must not
be read as evidence that one exists.

Baseline: commit `a96e497` (`feat(bootloader): refuse the 4 KiB loader window
with measured capacity checks`). The measured refusal this proposal starts from
is `LOADER_WINDOW_CAPACITY.md` and the `BC-01`..`BC-08` checks in
`tools/verify_boot_profiles.py`.

Audience: whoever owns `ESCUPDATE_APP_ORIGIN` in both repositories, because the
loader window and the application origin are one shared contract, not a
loader-local setting.

## 1. The evidence this proposal starts from

The existing 4 KiB loader window is refused, not because of a near miss, but by
a margin that no assignment of the remaining bytes can close:

| Quantity | Measured value | Source |
|---|---|---|
| Loader window now | `[0xFF0000, 0xFF1000)` = 4,096 B | `BC-01` on `IROM(0xFF0000-0xFFFFFF)` + `ESCUPDATE_APP_ORIGIN` |
| Loader validation image | 3,376 B, **720 B free** | `AI8051U_Bootloader.map`, `code=3369 const=7` |
| BootApp maintenance boundary alone | **9,944 B** | `AI8051U_BootApp.map`, `code=9928 const=16` |
| Shortfall vs the whole window | **5,848 B** | `LOADER_WINDOW_CAPACITY.md` §4 |
| Shortfall vs the current free space | **9,224 B** | same |
| Hardware vector slots | `0xFF0003 + 8n`, **empty** in both maps | no `?PR?IV?` section in either map |

Two facts from §3 of that record decide this proposal's shape:

1. The 9,944 B figure is a **lower bound**. It deliberately excludes the
   loader-only sources (`bootloader_main.c`, `bootloader_validation.c`,
   `bootloader_iap.c`, 787 B measured), the C251 IAP backend that does not
   exist yet, and the product UART/eeprom driver, transport, vector trampoline
   and app hand-off, which none of the current loader profiles link.
2. `0xFF2800` and `0xFF2A00` are **floors, not candidate addresses**.
   `0xFF2800` is the maintenance-boundary-alone floor: the page-aligned ceil
   of 9,944 B. `0xFF2A00` is that floor plus the measured 787-byte loader-only
   code: the page-aligned ceil of 9,944 + 787 B. Neither includes the IAP
   backend, the UART driver, the trampoline or the hand-off, all of which are
   unmeasured.

### 1.1 Why `0xFF2800` / `0xFF2A00` must not be adopted as final addresses

Adopting either number now would freeze a shared constant — compiled into the
loader, the BootApp, the host tooling and the flight-controller copy — against
a size that is provably incomplete. The failure mode is not "the image does not
fit": it is that the loader window is *declared* large enough while the merged
loader cannot be linked into it, or worse, that the window is declared at
`0xFF2800` and the merged loader needs `0xFF3400`, forcing a second contract
change after firmware has already been installed at the first one.

The order of operations is therefore fixed:

**merge the real components → link one real C251 image → read its map → only
then choose the origin.**

The components that must be in that merged link before any origin is chosen:

| Component | State today | Why it changes the size |
|---|---|---|
| C251 IAP backend driving `IAP_CONTR`/`IAP_CMD`/`IAP_TPS` | does not exist; `bootloader_iap.c` implements sequencing against injected `bootloader_iap_flash_t` callbacks only | page program/erase/readback loops, retry and status decoding are new code |
| UART driver and transport | product `firmware/Mcu/8051u/Src/uart.c` + `eeprom.c` are linked only by DirectApp | ring buffer, ISR or polled byte path, per-byte timing |
| Hardware-vector trampoline table | not written; the BootApp uses `INTVECTOR(0x1000)` only for its own relocated `?PR?IV?` table, and no loader slot table exists | the loader must place a 3-byte `LJMP` at every live `0xFF0003+8n` slot; that block is inside the loader window and is not in the 787-byte measurement |
| Loader→app hand-off | not written | SP reload, `EA` state, manifest decode, jump; also the ABI constant the BootApp must agree on |
| Boot-window policy call site with transport | `boot_window_poll()` exists, called with no RX path | unchanged size, but it is what the transport feeds |

Until that link exists, the only honest statement is the one in the capacity
record: the merged size is unknown and larger than 9,944 B.

## 2. Layout proposal

### 2.1 What stays fixed

These regions are **invariants** of the proposal. No option below may move
them, and the acceptance gates in §6 fail closed if any of them changes:

| Region | Range | Owner | Rule |
|---|---|---|---|
| Hardware reset entry | `0xFF0000..0xFF0002` | silicon / loader | `LJMP` to loader startup, measured `02 0C AB` today |
| Hardware interrupt slots | `0xFF0003 + 8n` | loader (R2); see §2.3 | never assigned to the app in this proposal |
| Bootloader | `[0xFF0000, APP_ORIGIN)` | loader | never erased or programmed by anything but full-chip ISP |
| Application / BootApp | `[APP_ORIGIN, 0xFFF600)` | app image named by the manifest | the only region the loader may erase/program |
| Manifest page | `[0xFFF600, 0xFFF800)` | loader | one 512 B page; 16-byte record at `0xFFF600`, committed last |
| Protected tail / settings | `[0xFFF800, 0x1000000)` | application | never erased or programmed by loader, BootApp or manifest code |

The manifest page and the protected tail are **not** part of this decision. They
are already pinned by three independent places and must stay pinned:

- `firmware/Inc/escupdate_protocol.h`: `ESCUPDATE_APP_LIMIT = 0x00FFF600ul`
  **is** the manifest page address (`BOOTLOADER_IAP_MANIFEST_ADDRESS`,
  `BOOT_WINDOW_MANIFEST_ADDRESS` are both derived from it). Moving it would
  move the manifest page, which the capacity record does not ask for.
- `firmware/DirectApp/tools/image_manifest.py`: `APP_LIMIT = APP_BANK + 0xF600`
  and the module docstring's four-region table.
- `firmware/DirectApp/AI8051U_DirectApp.uvproj` and
  `tools/flash/stcgal_flash.py` (`SETTINGS_BASE = 0xFFF800`, image bound: last
  byte below `0xFFF800`).

### 2.2 What moves, and what it implies

Only one number moves: the application origin.

```text
APP_ORIGIN = page_align_512( highest_loader_byte_in_merged_map + 1 )   ; rounded UP
loader window = [0xFF0000, APP_ORIGIN)
app window    = [APP_ORIGIN, 0xFFF600)          ; shrinks by exactly the growth
app capacity  = 0xFFF600 - APP_ORIGIN           ; becomes ESCUPDATE_MAX_IMAGE_BYTES
```

Derived consequences, all of which must be updated in one commit (§5):

| Place | What changes | Why it cannot be left alone |
|---|---|---|
| `firmware/Inc/escupdate_protocol.h` | `ESCUPDATE_APP_ORIGIN` | `MAX_IMAGE_BYTES` and every range check derive from it |
| `firmware/DirectApp/tools/image_manifest.py` | `APP_ORIGIN = APP_BANK + 0x1000` → new offset; `APP_LIMIT` unchanged | the HEX validator accepts only `[APP_ORIGIN, APP_LIMIT)` |
| `firmware/BootApp/AI8051U_BootApp.uvproj` | `CodeBaseAddress`, `INTVECTOR(APP_ORIGIN - 0xFF0000)` (today `0x1000`), `ReserveString = 0xFF0000-<origin-1>,0xFFF600-0xFFFFFF` | it must be *impossible* to link a BootApp below its own origin |
| `firmware/Bootloader/AI8051U_Bootloader.uvproj` | `ReserveString = <origin>-0xFFFFFF` | the loader must be *prevented* from linking into the app window |
| `tools/escupdate/run_host_tests.py` | layout assertion reads the macros and Python constants and compares | existing guard, must keep comparing the real pair |
| flight-controller repo | mirrored constants/doc if it carries them | `python3 tools/escbus/check_sync.py --other <fc>` must stay PASS |

Note the asymmetry: the loader's reserve is `[origin, 0x1000000)` — it must not
link into the app window *or* the manifest/tail. The BootApp's reserve is
`[0xFF0000, origin)` plus `[0xFFF600, 0x1000000)` — it must not link into the
loader or the manifest/tail. Both directions are needed; today only the
BootApp side is expressed that way.

### 2.3 Hardware vectors, relocation and the trampoline question

An 8051-family reset is an `LJMP` at `0xFF0000`; the interrupt entry slots are
the fixed hardware addresses `0xFF0003 + 8n`, and they are **inside the loader
window** for every origin this proposal can choose. The AI8051U vectors are
fixed in code space: `INTVECTOR(offset)` is a C251 *linker offset*, not an
absolute address, and it places the compiler's `?PR?IV?` table at
`0xFF0000 + offset + 3 + 8n`. Today the BootApp uses `INTVECTOR(0x1000)`
(offset `APP_ORIGIN - 0xFF0000`) with a local startup that puts the reset
`LJMP` at `APP_ORIGIN`; a new origin changes the operand to
`APP_ORIGIN - 0xFF0000`, not to `APP_ORIGIN` itself.

Because the hardware still fetches `0xFF0003 + 8n`, a relocated app table is
unreachable unless something at the fixed slots transfers control to it. The
two mechanisms are therefore not interchangeable:

| Mechanism | How it works | Cost | Consequence |
|---|---|---|---|
| **R1 — relocated app table only** | the app links its `?PR?IV?` table at `APP_ORIGIN + 3 + 8n`; no loader-owned slot code | no loader-window bytes for vectors | only safe for an app that never enables an interrupt; hardware would otherwise enter whatever the loader linked at `0xFF0003+8n` |
| **R2 — loader-owned trampolines (required for the product app)** | the loader places an `LJMP` at every implemented hardware slot `0xFF0003+8n`; the target is the app's relocated entry `APP_ORIGIN + 3 + 8n` | 3 bytes per implemented slot at 8-byte spacing, permanently inside the loader window; the block spans up to the highest implemented vector | requires `APP_ORIGIN` (or the derived slot base) as a shared constant and must be counted in the merged measurement |

Both current maps show **zero** `?PR?IV?` sections because the BootApp profile is
the maintenance boundary only and links no interrupt handler. That is not
evidence that the product app can run without interrupts: the AM32 core enables
TMR0, TMR4, comparator and UART interrupts, so **R1 is not viable for the app
this loader exists to boot**. The reference bootloader implements exactly R2:
its `isr.asm` emits a 3-byte `LJMP` at each `0003H + 8n` slot to `1000H +` the
same offset. **Proposal default: R2**, with the trampoline table included in the
merged loader measurement; R1 remains recorded only as the degenerate
no-interrupt case.

The consequence for the loader is a hard invariant, not a preference: **the
loader image never enables an interrupt** (`EA` stays clear from reset through
hand-off, which the current validation image already proves statically in
`verify_bootloader_validation.py`). Under R1 the hardware slots are dead bytes
inside the loader window; under R2 they are live trampolines. Either way they
cannot be reclaimed for general code, and the capacity record's 9,944-byte
lower bound does not include the R2 block.

The hand-off itself is part of the proposal's minimum loader contract:

1. manifest decoded and committed (`magic`, ABI, length, CRC32, generation,
   commit `0xA55A`) and the image CRC verified by full readback;
2. `EA` clear, `SP` reset to the C251 startup value, no loader-owned peripheral
   left in a state the app does not re-initialise;
3. `LJMP` to the `LJMP` at `APP_ORIGIN` (i.e. the app's own reset entry), never
   directly into app code and never into a middle of an image;
4. no return path: the loader's post-jump state does not matter.

Because step 3 requires the app's first byte to be `0x02` with a target inside
`[APP_ORIGIN, APP_LIMIT)`, `image_manifest.py`'s existing reset-vector rule is
already the validator for it.

## 3. Responsibility split, BootApp self-update, recovery, compatibility

### 3.1 Bootloader vs BootApp

| Concern | Bootloader | BootApp |
|---|---|---|
| Clock trim, `IAP_TPS`, timer | yes (`configSystemClock()` sequence) | app's own |
| Manifest decode, app CRC verification | yes | not needed |
| App erase/program/readback, commit record | yes | no |
| Boot decision / bounded window | yes (`boot_window_poll()`) | no |
| Transport (UART frames) | **decision, see options** | normal ESC Bus traffic |
| Maintenance lock, HELLO/UID, session | **decision, see options** | yes, in its maintenance state |
| Settings page writes | never | yes (app-owned) |

The open question this proposal exists to answer is the middle two rows: whether
the loader carries its own transport and maintenance conversation, or delegates
that to an app-side BootApp.

### 3.2 BootApp self-update

"Self-update" is ambiguous and the proposal separates the two meanings:

- **Updating the application image, including an image that is itself a
  BootApp** — this is the normal update path. It is safe *only* because the
  loader lives outside the app window and the manifest is committed last. No
  change is proposed: an update that replaces the app with a different app is
  exactly what the loader already does.
- **Updating the loader itself** — **not supported by this proposal.** The
  loader occupies `[0xFF0000, APP_ORIGIN)` and is never erased or programmed by
  any update path. Loader replacement is full-chip STC ISP only. This is not a
  limitation to be worked around later with an "erase myself" routine: a
  single-bank part that erases its own resident code has no recovery path.
- **Updating *to* an image that drops the maintenance contract** — allowed by
  the loader only if the manifest/OEM ABI says so; if the flight controller is
  expected to keep the passthrough capability, the install must refuse an image
  whose ABI does not match. This proposal makes it an explicit gate (§6, G6)
  rather than an implicit assumption.

### 3.3 Single-bank failure recovery

There is one flash bank and no shadow copy. The failure matrix that the layout
must satisfy:

| Failure | Result | Recovery |
|---|---|---|
| power loss during app erase/program | manifest pending (`FFFF`) or absent → loader stays in loader | resend the update; app never runs partially |
| app CRC mismatch at boot | loader stays in loader, one-shot decision latched | resend the update |
| torn manifest write | commit bytes not `5A A5` → decoder rejects | resend the update and re-commit |
| loader erased or corrupted | reset enters garbage; no loader | **full-chip ISP only** (manual, no software path) |
| manifest page erased by a bug | no valid manifest → loader forever in loader mode | re-commit an image over the transport, or ISP |
| settings page damaged | app config lost, motor behaviour undefined | out of scope for the loader; Task 1 gate still blocks install |

The two "only ISP" rows are why the acceptance gates in §6 include a static
proof that no code path in the loader, the BootApp or the manifest layer can
erase or program `[0xFFF800, 0x1000000)` or the loader window — the loader's
own existence is the only recovery.

### 3.4 DirectApp and archived images

Archived images are **not** BootApp images and this proposal does not touch
them:

- every archived bench image and DirectApp's `DirectApp` target link at
  `0xFF0000` with no `INTVECTOR` and no `CodeBaseAddress`, i.e. they are
  full-chip images that own the loader window's address space;
- they cannot be installed by the loader (their reset `LJMP` is at `0xFF0000`,
  not at `APP_ORIGIN`, so `image_manifest.py` rejects them by construction);
- installing them requires full-chip ISP, which destroys the loader, and that is
  acceptable only as a bench action with the existing gates (`ss15hold`,
  `manifest.json`, `KEEP_IMAGES`/`PROTECTED_SHA` untouched);
- the DirectApp profile, the bench-variants tree and every recorded SHA256 stay
  byte-identical under this proposal. `verify_direct_app.py` must continue to
  report `0 failure(s)`.

A future DirectApp-variant "app image" (relocated,
`INTVECTOR(APP_ORIGIN - 0xFF0000)`) would be a new build product, not an edit
of the archived ones, and is explicitly out of scope here.

### 3.5 Flight-controller shared constants

`ESCUPDATE_APP_ORIGIN` / `ESCUPDATE_APP_LIMIT` are a two-repository contract. Any
origin change must land as one reviewable unit and pass:

```bash
python3 tools/escbus/check_sync.py            # two ESC copies of the protocol doc + generator
python3 tools/escbus/check_sync.py --other <fc-repo>
python3 -B tools/escupdate/run_host_tests.py  # C macros vs Python constants
```

The FC side must not learn the new origin by guessing: it either receives it in
the ESC HELLO/INFO reply or reads it from the mirrored constant, and the ESC's
own range checks are authoritative. A version-skewed FC that composes an image
for the old origin must be refused by the loader's manifest length/CRC checks,
not silently accepted.

### 3.6 Settings page and ISP: NO-GO stays in force

Nothing in this proposal changes the Task 1 ruling:

- the vendored `stcgal` erase carries no address/length/page operand, so an
  install cannot spare `[0xFFF800, 0x1000000)`;
- there is no read/backup path for the 512-byte settings page;
- therefore **every install and recovery with the current tools stays blocked**
  (loader-only, app-only and combined alike), and no deployable package may be
  prepared.

The settings page also constrains the layout: because the tool's erase is
unrestricted, *every* install — including the first bootstrap install of the
bootloader itself — reaches the settings page. A bigger loader window makes the
install no easier and no harder; it does make the wasted work larger if the gate
is resolved differently later, which is one more reason not to pre-commit an
origin.

## 4. Options

All three options keep the manifest page `[0xFFF600, 0xFFF800)` and the
protected tail `[0xFFF800, 0x1000000)` fixed, and none of them changes a constant
today. Every option that keeps the product app must also include the R2
hardware-slot trampoline block described in §2.3; the product app uses
interrupts, so that block is part of every option's measured loader size.

### Option A — measured-origin split, independent loader (recommended)

The loader window ends at the *measured* app origin and the loader is
self-sufficient: clock, timer, transport, manifest decode, IAP erase/program/
readback, commit, boot decision and hand-off all linked into one image.
The app window `[APP_ORIGIN, 0xFFF600)` holds the application (AM32 app with or
without the maintenance state; that is a separate decision).

- **Requires first:** the merged link from §1.1 (C251 IAP backend + UART driver
  + R2 hardware-slot trampolines + hand-off), a real map, and only then
  `APP_ORIGIN = page_align_512(loader_end)`. The merged loader's own map is the
  only admissible source for the number.
- **Cost:** app window shrinks by the loader's growth. From the lower-bound
  measured floors in the capacity record, growth is **at least 6,144 B** (`0xFF2800`)
  and realistically more once the IAP backend and UART driver are in; the
  minimum app capacity falls from 58,880 B accordingly and must be re-checked
  against the actual AM32 image size, which is the binding constraint nobody has
  measured yet.
- **Benefit:** only option that yields an independent loader with update
  capability, i.e. the property the whole design was approved for. Recovery
  after a corrupt app does not require a working app.
- **Risk:** the app-window shrink is the real decision, not the origin itself;
  if the merged loader grows past ~`0xFF3400`, the remaining app window may not
  hold the AM32 image. That has to be measured, not assumed.

### Option B — keep 4 KiB, thin loader, maintenance moved to the app

The loader keeps `[0xFF0000, 0xFF1000)` and only: clock, timer, read the
manifest, optionally CRC-verify the app, hand off. All transport and the entire
maintenance conversation live in an app-side BootApp; the loader cannot accept
an update by itself.

- **Cost:** the loader is no longer independently able to recover a corrupt app
  — the ESC has to run *some* app to be updatable, so "corrupt app" becomes
  "manual ISP", which is exactly the failure mode the loader exists to prevent.
  The first install still needs ISP (already true), but so does every recovery.
- **Benefit:** no layout change at all; no risk to archived images; smallest
  possible diff to the shared constants (none).
- **Verdict:** rejected as the primary direction. It is recorded because it is
  the only option that is implementable *today* without a merged measurement,
  and it is a legitimate fallback if the merged loader cannot fit alongside a
  workable app image.

### Option C — reserve generous slack now (fixed window, no measurement)

Pick an origin with deliberate headroom, e.g. `0xFF4000` or `0xFF6000`, so the
merged loader is expected to fit without a second contract change.

- **Cost:** gives away app window for a number nobody measured; if the merged
  loader still exceeds it, the "no second change" benefit evaporates and the
  app window was wasted for nothing; if it fits with room to spare, bytes were
  given away that the app needed.
- **Benefit:** decouples the layout decision from the merge order, which may
  matter if the merge is blocked for a long time.
- **Verdict:** rejected. It is a guess dressed as a decision, and the capacity
  record's whole point is that guesses about this layout have been wrong before.
  It is only defensible if a measurement is *impossible* rather than merely
  unfinished.

### Recommendation

**Option A**, executed in the strict order of §1.1, with two conditions that are
part of the recommendation rather than of Option A generally:

1. the origin is chosen from a **merged loader map**, never from the measured
   floors (`0xFF2800`, `0xFF2A00` are thereby excluded as final values);
2. before that origin is committed to the shared headers, the **actual app image
   size** is measured and checked against the reduced app window — otherwise
   Option A can be "approved" into a layout that cannot hold the only image it
   is supposed to run, i.e. Option B's problem with Option A's cost.

If condition 2 fails, the fallback is Option B with an explicit, written
acknowledgement that loader-independent recovery is not provided.

## 5. Change set an approved Option A would need (not applied)

Listed so the scope is reviewable, not as an implementation plan:

| File | Change |
|---|---|
| `firmware/Inc/escupdate_protocol.h` | `ESCUPDATE_APP_ORIGIN` (and the derived `ESCUPDATE_MAX_IMAGE_BYTES`) |
| `firmware/Bootloader/AI8051U_Bootloader.uvproj` | `ReserveString` start |
| `firmware/BootApp/AI8051U_BootApp.uvproj` | `CodeBaseAddress`, `INTVECTOR(APP_ORIGIN - 0xFF0000)`, `ReserveString` |
| `firmware/Bootloader/Src/` new trampoline source | fixed-slot `LJMP` table at `0xFF0003+8n` targeting `APP_ORIGIN+3+8n`; counted in the merged map |
| `firmware/DirectApp/tools/image_manifest.py` | `APP_ORIGIN` derivation and the region table in the docstring |
| `firmware/Bootloader/tools/verify_boot_profiles.py` | the meaning of `BC-01`'s window derivation and `BH-05`'s vector-base formula; the capacity verdict flips from REFUSED to a measured fit |
| `firmware/Bootloader/LOADER_WINDOW_CAPACITY.md` | superseded by a merged measurement, not deleted |
| `tools/escupdate/run_host_tests.py` | only if the assertion shape changes; it already compares macros to Python |
| `docs/ESC_BUS_PROTOCOL.md` + FC copy, FC driver constants | kept byte-identical, `check_sync.py --other` PASS |
| `firmware/DirectApp/**`, `bench-variants/**`, `manifest.json`, `ref/` | **no change** |

## 6. Non-negotiable acceptance gates

A proposal becomes a layout only when all of these hold. Each gate is written so
it can fail.

- **G1 — merged measurement exists.** One real C251 link containing the loader,
  the C251 IAP backend, the product UART driver/transport, the R2 trampoline
  table and the hand-off. `APP_ORIGIN = page_align_512(highest loader byte +
  1)`. No origin may be adopted from partial sums; `0xFF2800`/`0xFF2A00` are
  explicitly rejected as final values.
- **G2 — app image fits the reduced window.** The real application image size
  (not the manifest's maximum) must be measured and must fit
  `[APP_ORIGIN, 0xFFF600)` with its own headroom for the app's growth. If it
  does not, the layout is rejected rather than frozen.
- **G3 — fail-closed static check flipped.** `verify_boot_profiles.py` must go
  from "REFUSED" to "measured fit" **only** on evidence of G1, and must keep
  failing closed in both directions: a missing/stale map, a section outside its
  window, a reset section off its origin, or a stale refusal all FAIL. Negative
  verification (inject a wrong origin → FAIL → restore → PASS) is mandatory
  before the flip is committed, following the repository's existing practice.
- **G4 — protected regions provably untouched.** Static proof that no loader,
  BootApp or manifest path can erase or program `[0xFFF800, 0x1000000)`, that no
  linked image reaches `0xFFF800`, and that `stcgal_flash.py`'s image bound and
  `SETTINGS_BASE` are unchanged. The loader window's own protection (no path
  programs `[0xFF0000, APP_ORIGIN)`) is the same gate.
- **G5 — vector/hand-off evidence.** The map shows the reset `LJMP` at
  `0xFF0000` and, for the app, at `APP_ORIGIN`; the loader contains a 3-byte
  `LJMP` at every implemented hardware slot `0xFF0003 + 8n`, targeting the
  app's relocated entry `APP_ORIGIN + 3 + 8n` (the C251 operand is
  `APP_ORIGIN - 0xFF0000`, not `APP_ORIGIN`); the trampoline block is counted
  in the merged loader map and lies entirely below `APP_ORIGIN`; the loader
  enables no interrupt; the hand-off sequence is traceable in the listing. A
  bench hand-off measurement is a separate, later gate.
- **G6 — ABI and compatibility.** `ESCUPDATE_MANIFEST_ABI` / boot ABI reflects
  the new origin, and an image built for the old origin is refused by the
  manifest/CRC path rather than mis-run. Archived images and DirectApp stay
  byte-identical (`verify_direct_app.py` = `0 failure(s)`, `manifest.json`
  unmodified, `ref/` untouched per `C-01`).
- **G7 — two-repository sync.** `check_sync.py` (both copies of the protocol
  doc and the vector generator) and `check_sync.py --other <fc>` PASS in the same
  commit as the constants; `run_host_tests.py`'s layout assertion passes against
  the new pair.
- **G8 — host tests, no hardware.** New arithmetic/range host tests for the new
  origin, including the "image shorter than window" and "request straddles
  `0xFFF600`" cases. No ISP, no port, no motor; `--run` is never passed.

G5's bench item and the Task 1 settings gate are the two things this proposal
deliberately leaves open: it cannot be completed, only reviewed.

## 7. What this proposal does not claim

- Not approved, not implemented, not scheduled. No constant, project file,
  protocol header or source file was changed for it.
- No merged loader exists; no functional loader map exists; no deployable or
  installable image exists; nothing here may be flashed.
- `0xFF2800` and `0xFF2A00` are measured floors — maintenance boundary alone,
  and boundary plus the 787-byte loader-only code — not addresses.
- No hardware behaviour: no IAP command executed, no page erased or programmed,
  no UART byte sent, no clock measured. The 1 µs tick, the 2 s boot window and
  the CRC duration remain static assumptions.
- No claim that Option A is affordable: whether the app image still fits after
  the loader grows is an unmeasured input (gate G2).
- The Task 1 settings/ISP NO-GO is unchanged and blocks every install and
  recovery with the current tools.

## 8. Verification of this document

This increment adds a markdown file only. The relevant checks are that the
existing static validators still pass unchanged (they read the projects, maps
and headers, not this file) and that the diff is whitespace-clean:

```bash
git diff --check
python3 -B firmware/Bootloader/tools/verify_boot_profiles.py
python3 -B -m unittest discover -s firmware/Bootloader/tools -p 'test_verify_boot_profiles.py'
python3 -B firmware/Bootloader/tools/verify_bootloader_validation.py
```

On the unmodified layout the expected results are `39 checks, 0 failure(s)`,
`Ran 58 tests ... OK`, and `27 checks, 0 failure(s)`. A different verdict
without gates G1–G8 being satisfied is the failure this document is meant to
make visible.

`BC-01`..`BC-08` must still report the 4 KiB REFUSED verdict with the same
numbers, because nothing in this proposal moved a constant. If a future
increment makes them report anything else without gates G1–G8 being satisfied,
that is the failure this document is meant to make visible.
