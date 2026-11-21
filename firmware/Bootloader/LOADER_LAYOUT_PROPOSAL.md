# Bootloader / BootApp layout proposal (PROPOSAL — NOT APPROVED, NOT IMPLEMENTED)

Status: **proposal only.** Nothing in this document is approved, built or
implemented. `ESCUPDATE_APP_ORIGIN` is **not approved and not changed**: it is
still `0x00FF1000` in `firmware/Inc/escupdate_protocol.h` and in
`firmware/DirectApp/tools/image_manifest.py`. The manifest page
`[0xFFF600, 0xFFF800)` and the protected tail `[0xFFF800, 0x1000000)` also stay
fixed. No project file was edited, no image was linked or completed, no ISP
operation was performed and no hardware was touched. This file adds no
deployable or installable artifact, and it must not be read as evidence that
one exists.

Baseline: `2879390` (`docs(bootloader): name the two measured origin floors`),
on top of `43219d8`, `2aadcb3`, `870a844` and the capacity refusal `a96e497`
(`feat(bootloader): refuse the 4 KiB loader window with measured capacity
checks`). The measured refusal this proposal starts from is
`LOADER_WINDOW_CAPACITY.md` and the `BC-01`..`BC-08` checks in
`verify_boot_profiles.py`.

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
| Hardware vector slots | `0xFF0003 + 8n`, **not free** | neither loader map has a `?PR?IV?` section, but `AI8051U_Bootloader.map` starts ordinary code at `FF0003H` (`?PR?ESCUPDATE_SESSION_ACCEPT?_?ESCUPDATE_PROTOCOL`, `000365H`) and `AI8051U_BootApp.map` starts ordinary code at `FF1003H` (`?PR?ESCUPDATE_MAINT_ADAPTER_HANDLE?_?ESCUPDATE_MAINT_ADAPT`, `0004E9H`) |

Two facts from §3 of that record decide this proposal's shape:

1. The 9,944 B figure is a **lower bound**. It deliberately excludes the
   loader-only code (`?PR?MAIN?BOOTLOADER_MAIN` 248 B + the
   `bootloader_validation.c` clock/timer/range helpers 532 B + placeholder-UID
   constants 7 B = the measured 787 B), the C251 IAP backend that does not
   exist yet, and the product UART/eeprom driver, transport, vector trampoline
   and app hand-off, which none of the current loader profiles link.
   `bootloader_iap.c` is **not** part of the 787 B: neither loader profile links
   it, it appears in neither map, and its cost is unmeasured rather than
   counted.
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
| UART driver and transport | product `firmware/Mcu/8051u/Src/uart.c` + `eeprom.c` are linked only by DirectApp; that file's receive ISR is compiled only under `ESC_BUS_EXTERNAL_RX`, which the current product build does not define | ring buffer, ISR or polled byte path, per-byte timing — none of it measured |
| Hardware-vector trampoline table | not written; the BootApp uses `INTVECTOR(0x1000)` only for its own relocated `?PR?IV?` table, and no loader slot table exists. The fixed slots are **not** dead bytes: both maps begin ordinary code at the window base | the loader must place a 3-byte `LJMP` at every implemented `0xFF0003+8n` slot, which displaces or repacks the code currently linked there; that block is inside the loader window, so neither the 787-byte measurement nor the 9,944-byte boundary includes its cost |
| Loader→app hand-off | not written | SP reload, `EA` state, manifest decode, reset-vector check, jump; also the ABI constant the BootApp must agree on |
| Boot-window policy call site with transport | `boot_window_poll()` exists, called with no RX path | unchanged size, but it is what the transport feeds |

Until that link exists, the only honest statement is the one in the capacity
record: the merged size is unknown and larger than 9,944 B.

### 1.2 The loader cannot currently tell an app built for another origin

Moving the origin is **not** self-protecting, and this is the fact that decides
the gate set in §6. The update path today carries no origin and no image ABI:

- the ERASE message carries `image_length` and `image_crc32` only, and its
  `offset` field is documented as a CRC carrier for that kind, not an address
  (`firmware/Inc/escupdate_protocol.h`);
- the sender writes app bytes by adding `ESCUPDATE_APP_ORIGIN` to the session
  block offset (`firmware/Src/escupdate_maint_adapter.c`), so a BootApp built
  for the old origin is written at relative offsets into the new one with no
  error;
- `bootloader_iap_manifest_commit()`
  (`firmware/Bootloader/Src/bootloader_iap.c`) verifies that the pending record
  equals what it re-encodes plus a full-image CRC, and the record it encodes
  carries the loader's own `ESCUPDATE_MANIFEST_ABI`; neither field identifies an
  origin;
- `boot_window_decide()` (`firmware/Bootloader/Src/boot_window.c`) and
  `bootloader_iap_boot_check()` decode the manifest and compare a CRC; neither
  reads the reset vector at all;
- the only reset-vector rule in the tree is the **host-only** HEX validator
  `validate_bootapp_hex()` in
  `firmware/DirectApp/tools/image_manifest.py`. It runs on a file before an
  install and is linked into neither the loader nor the BootApp.

So an image built for the old origin keeps a valid CRC, commits, and is then
started through its stale `LJMP` operand. The loader must gain a real check
(§6 G6), or the wire/manifest must gain a trusted origin/ABI — which is a
protocol change and is not part of this proposal.

## 2. Layout proposal

### 2.1 What stays fixed

These regions are **invariants** of the proposal. No option below may move
them, and the acceptance gates in §6 fail closed if any of them changes:

| Region | Range | Owner | Rule |
|---|---|---|---|
| Hardware reset entry | `0xFF0000..0xFF0002` | silicon / loader | `LJMP` to loader startup, measured `02 0C AB` today |
| Hardware interrupt slots | `0xFF0003 + 8n` | loader (R2); see §2.3 | never assigned to the app in this proposal |
| Bootloader | `[0xFF0000, APP_ORIGIN)` | loader | never erased or programmed by anything but full-chip ISP |
| Application / BootApp | `[APP_ORIGIN, 0xFFF600)` | app image named by the manifest | the only **application** region the loader may erase/program (`bootloader_iap_app_range_ok` / `bootloader_iap_app_erase_page_ok`) |
| Manifest page | `[0xFFF600, 0xFFF800)` | loader | the loader's only other writable region: one 512 B page (`bootloader_iap_manifest_page_ok`); 16-byte record at `0xFFF600`, committed last |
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
| `firmware/BootApp/START251.A51` | `CSEG AT 1000H` → `CSEG AT <origin offset>H` | this segment emits the reset `LJMP`; `CodeBaseAddress` and `INTVECTOR` do not move it, so changing only those two leaves the reset entry at `0xFF1000` |
| `firmware/Bootloader/tools/verify_boot_profiles.py`, `test_verify_boot_profiles.py`, `verify_bootloader_validation.py` | the hardcoded `APP_ORIGIN`/`VECTOR_OFFSET`/reset-section values and the docstrings that quote `0xFF1000`/`1000H` | they assert the *old* origin; left alone they either fail loudly or keep passing against a stale constant |
| `firmware/Bootloader/Src/bootloader_iap.c`, `firmware/Bootloader/Src/boot_window.c` | new reset-vector check before the commit and at every boot (§1.2, §6 G6) | the CRC range is derived from the origin but nothing today rejects an old-origin image |
| `firmware/Src/escupdate_protocol.c`, `firmware/Src/escupdate_maint_adapter.c` | no literal change expected: `next_offset` and the block offsets already derive from `ESCUPDATE_APP_ORIGIN` | must be re-read, not assumed, because they compile the origin into the CRC range and the sender's offsets |
| `firmware/Bootloader/AI8051U_Bootloader.uvproj` | `ReserveString = <origin>-0xFFFFFF` | the loader must be *prevented* from linking into the app window |
| `tools/escupdate/run_host_tests.py` | layout assertion reads the macros and Python constants and compares | existing guard, must keep comparing the real pair; it is ESC-local, so it cannot see the flight-controller copy (§3.5) |
| `tools/escupdate/check_layout_constants.py` (new) | paired check across ESC header, Python constants, both projects, `START251.A51` and the flight-controller constant | `check_sync.py` does not read any of these constants (§3.5) |
| flight-controller repo | `libraries/AP_ESCBase/ESCBase_UpdateSession.h` `UPDATE_MAX_IMAGE_LENGTH`, mirrored doc if it carries one | the value is hardcoded there, not derived, and not compared by any current check |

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

Both loader maps show **zero** `?PR?IV?` sections because the BootApp profile is
the maintenance boundary only and links no interrupt handler. That says nothing
about the slots themselves: with no `?PR?IV?` table, both maps still begin
ordinary code at the window base (`?PR?ESCUPDATE_SESSION_ACCEPT` at `FF0003H`
in `AI8051U_Bootloader.map`, `?PR?ESCUPDATE_MAINT_ADAPTER_HANDLE` at `FF1003H`
in `AI8051U_BootApp.map`). An R2 table has to displace or repack that code, and
that repacking is part of the merged measurement.

The product app's vector set is measured rather than assumed: the linked
product map `firmware/DirectApp/bench-variants/escbus_p16_rx/firmware.map`
carries `?PR?IV?1` at `FF000BH`, `?PR?IV?4` at `FF0023H`, `?PR?IV?20` at
`FF00A3H` and `?PR?IV?21` at `FF00ABH` — the T0, UART1, T4 and comparator
entries this product uses. The UART entry is conditional on the build, not
unconditional: the receive ISR in `firmware/Mcu/8051u/Src/uart.c` is compiled
only under `ESC_BUS_EXTERNAL_RX`, which the current product build does not
define. Four entries are already enough that **R1 is not viable for the app this
loader exists to boot**, because the app cannot be relied on to run with every
interrupt disabled. The reference bootloader implements exactly R2: its
`isr.asm` emits a 3-byte `LJMP` at each `0003H + 8n` slot to `1000H +` the same
offset. **Proposal default: R2**, with the trampoline table included in the
merged loader measurement; R1 remains recorded only as the degenerate
no-interrupt case.

The consequence for the loader is a hard invariant, not a preference: **the
loader image never enables an interrupt**. That is a property of the current
validation image (`EA` clear, no handler linked) and of what
`verify_bootloader_validation.py` checks in it; it is not yet a proof about a
hand-off, because the validation profile contains no hand-off. The invariant
becomes testable only when the hand-off exists (§6 G5). Under R1 the fixed slots
hold whatever the loader linked there and are never a safe entry; under R2 they
are deliberate trampolines. Either way they cannot be reclaimed for general
code, and the capacity record's 9,944-byte lower bound does not include the R2
block.

The hand-off itself is part of the proposal's minimum loader contract:

1. manifest decoded and committed (`magic`, ABI, length, CRC32, generation,
   commit `0xA55A`), the image CRC verified by full readback, and — before that
   commit became durable — the three bytes at `APP_ORIGIN` read and checked:
   `0x02` followed by a target inside `[APP_ORIGIN, APP_LIMIT)` (§6 G6);
2. `EA` clear, `SP` reset to the C251 startup value, no loader-owned peripheral
   left in a state the app does not re-initialise;
3. `LJMP` to the `LJMP` at `APP_ORIGIN` (i.e. the app's own reset entry), never
   directly into app code and never into a middle of an image;
4. no return path: the loader's post-jump state does not matter.

Step 3 needs the app's first byte to be `0x02` with a target inside
`[APP_ORIGIN, APP_LIMIT)`. `image_manifest.py`'s existing rule checks that on a
host file, which is a pre-install convenience for the operator; the loader has
no equivalent check today (§1.2), so the rule is a requirement to be
implemented (§6 G6), not an existing guarantee.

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
  whose ABI does not match. The manifest ABI identifies the *contract*, not the
  origin: an origin mismatch is invisible to it (§1.2), which is why the
  reset-vector gate (§6 G6) is separate from any ABI check.

### 3.3 Single-bank failure recovery

There is one flash bank and no shadow copy. The failure matrix that the layout
must satisfy:

| Failure | Result | Recovery |
|---|---|---|
| power loss during app erase/program | manifest pending (`FFFF`) or absent → loader stays in loader | resend the update; app never runs partially |
| app CRC mismatch at boot | loader stays in loader, one-shot decision latched | resend the update |
| torn manifest write | commit bytes not `5A A5` → decoder rejects | resend the update and re-commit |
| loader erased or corrupted | reset enters garbage; no loader | **full-chip ISP only** (manual, no software path) — and that ISP path is itself **currently blocked** by the Task 1 settings gate (§3.6) |
| manifest page erased by a bug | no valid manifest → loader forever in loader mode | re-commit an image over the transport; the ISP fallback is blocked as above |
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
- they cannot be installed by the loader: their reset `LJMP` is at `0xFF0000`,
  not at `APP_ORIGIN`, so `image_manifest.validate_bootapp_hex()` rejects them
  on the host by construction. The loader itself has no reset-vector check yet
  (§1.2), so that rejection is a host-tool property, not a loader guarantee;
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

`ESCUPDATE_APP_ORIGIN` / `ESCUPDATE_APP_LIMIT` are a two-repository contract, and
`tools/escbus/check_sync.py` does **not** cover it. That script compares the two
copies of `docs/ESC_BUS_PROTOCOL.md`, the two copies of
`tools/escbus/gen_vectors.py` and the frames quoted in the document. It never
reads `firmware/Inc/escupdate_protocol.h` or any flight-controller constant, so
its PASS says nothing about `APP_ORIGIN` or `ESCUPDATE_MAX_IMAGE_BYTES`.

The flight-controller side is a separate hardcoded number. In
`libraries/AP_ESCBase/ESCBase_UpdateSession.h`,
`UPDATE_MAX_IMAGE_LENGTH = 0xE600` is written out with the comment
`// ESCUPDATE_MAX_IMAGE_BYTES`; nothing derives it and nothing compares it with
the ESC header. That file exists in flight-controller commit `fce1a2585c`, which
is **not** the branch checked out for this proposal (`feat/mt9v034-capture`), so
its current value is an unverified input that must be re-read before any change.
`tools/escupdate/run_host_tests.py` compares the ESC header against the ESC
Python constants only and cannot see that copy.

A new, explicit paired check is therefore part of the change set (§5), not an
existing guarantee:

```text
tools/escupdate/check_layout_constants.py   (to be written)
  firmware/Inc/escupdate_protocol.h                   APP_ORIGIN / LIMIT / MAX
  firmware/DirectApp/tools/image_manifest.py          APP_ORIGIN / APP_LIMIT
  firmware/BootApp/AI8051U_BootApp.uvproj             CodeBaseAddress / INTVECTOR / ReserveString
  firmware/BootApp/START251.A51                       CSEG AT
  firmware/Bootloader/AI8051U_Bootloader.uvproj       ReserveString
  <fc>/libraries/AP_ESCBase/ESCBase_UpdateSession.h   UPDATE_MAX_IMAGE_LENGTH
```

It must fail closed on a missing file, a missing constant and any disagreement,
follow the `check_sync.py` shape (including `--other <fc-repo>`), and get the
same negative verification as every other gate (inject a wrong value → FAIL →
restore → PASS).

The FC side must not learn the new origin by guessing: it either receives it in
the ESC HELLO/INFO reply or reads it from the mirrored constant, and the ESC's
own range checks are authoritative. An image composed for the old origin is
**not** refused by the manifest today — its length and CRC are both valid — so
the refusal has to come from the loader's reset-vector check (§1.2, §6 G6) once
that exists. No part of this proposal may be read as claiming that check is
already in place.

### 3.6 Settings page and ISP: NO-GO stays in force

Nothing in this proposal changes the Task 1 ruling:

- the vendored `stcgal` erase carries no address/length/page operand, so an
  install **cannot be range-limited**. The extent the erase really reaches over
  `[0xFFF800, 0x1000000)` is unconfirmed: this proposal does not claim it
  necessarily erases the settings page, only that it cannot be shown to spare
  it;
- there is no read/backup path for the 512-byte settings page;
- therefore **every install and recovery with the current tools stays NO-GO**
  (loader-only, app-only and combined alike), and no deployable package may be
  prepared. The gate is "the settings page cannot be proven to survive", which
  stands on its own and does not depend on the measured extent.

The settings page also constrains the layout: because the erase cannot be
bounded, *every* install — including the first bootstrap install of the
bootloader itself — is exposed to that unproven region. A bigger loader window
makes the install no easier and no harder; it does make the wasted work larger
if the gate is resolved differently later, which is one more reason not to
pre-commit an origin.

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
  against the image that will actually be installed, which is the binding
  constraint. No relocated BootApp image has been measured; the recorded
  DirectApp sizes are full-chip sizes and are not that measurement.
- **Benefit:** it is the only option whose window is derived from a real merged
  measurement, and it keeps the loader independent of the app for recovery, so a
  corrupt app can still be replaced over the transport. (Option C also keeps a
  self-sufficient loader, but with an unmeasured number; Option B gives the
  independence up.)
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
  the only option that changes **no** shared constant and needs no merged
  measurement at all, and it is a legitimate fallback if the merged loader
  cannot fit alongside a workable app image.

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
  Like Option B it needs no measurement, which is exactly what makes it
  dangerous: it is achievable today and unjustified today. It is only defensible
  if a measurement is *impossible* rather than merely unfinished.

### Recommendation

**Option A**, executed in the strict order of §1.1, with two conditions that are
part of the recommendation rather than of Option A generally:

1. the origin is chosen from a **merged loader map**, never from the measured
   floors (`0xFF2800`, `0xFF2A00` are thereby excluded as final values);
2. before that origin is committed to the shared headers, the **image that will
   actually be installed** is measured and checked against the reduced app
   window — otherwise Option A can be "approved" into a layout that cannot hold
   the only image it is supposed to run, i.e. Option B's problem with Option A's
   cost. No relocated BootApp image has been measured yet.

If condition 2 fails, the fallback is Option B with an explicit, written
acknowledgement that loader-independent recovery is not provided.

## 5. Change set an approved Option A would need (not applied)

Listed so the scope is reviewable, not as an implementation plan:

| File | Change |
|---|---|
| `firmware/Inc/escupdate_protocol.h` | `ESCUPDATE_APP_ORIGIN` (and the derived `ESCUPDATE_MAX_IMAGE_BYTES`) |
| `firmware/Bootloader/AI8051U_Bootloader.uvproj` | `ReserveString` start |
| `firmware/BootApp/AI8051U_BootApp.uvproj` | `CodeBaseAddress`, `INTVECTOR(APP_ORIGIN - 0xFF0000)`, `ReserveString` |
| `firmware/BootApp/START251.A51` | `CSEG AT 1000H` → `CSEG AT <origin offset>H`; the reset `LJMP` comes from this segment, not from `CodeBaseAddress`/`INTVECTOR` |
| `firmware/Bootloader/Src/` new trampoline source | fixed-slot `LJMP` table at `0xFF0003+8n` targeting `APP_ORIGIN+3+8n`; counted in the merged map, including the repacking of the code now linked at the window base |
| `firmware/Bootloader/Src/bootloader_iap.c` | reset-vector check before the commit marker is programmed (§6 G6) — new code, not a constant |
| `firmware/Bootloader/Src/boot_window.c` | reset-vector re-check in `boot_window_decide()` on every boot (§6 G6) — new code |
| `firmware/DirectApp/tools/image_manifest.py` | `APP_ORIGIN` derivation and the region table in the docstring; its reset-vector rule stays host-only |
| `firmware/Bootloader/tools/verify_boot_profiles.py`, `test_verify_boot_profiles.py` | the hardcoded origin/vector-base/reset-section values behind `BC-01`, `BH-05`, `BP-*`; the capacity verdict flips from REFUSED to a measured fit only under G1 |
| `firmware/Bootloader/tools/verify_bootloader_validation.py` | the asserted reset section (`0x1000`) and the quoted images it checks |
| `firmware/Bootloader/LOADER_WINDOW_CAPACITY.md` | superseded by a merged measurement, not deleted |
| `tools/escupdate/run_host_tests.py` | the macro/Python layout pair; only its expected values, if the assertion shape already reads the constants |
| `tools/escupdate/check_layout_constants.py` (new) | paired ESC/FC constant check (§3.5): header, `image_manifest.py`, both `.uvproj`, `START251.A51`, FC `UPDATE_MAX_IMAGE_LENGTH` |
| `<fc>/libraries/AP_ESCBase/ESCBase_UpdateSession.h` | `UPDATE_MAX_IMAGE_LENGTH` (hardcoded, currently `0xE600` in commit `fce1a2585c`) |
| `docs/ESC_BUS_PROTOCOL.md` + FC copy | kept byte-identical, `check_sync.py --other` PASS — but that check does **not** cover the layout constants. It changes **only if** the wire/manifest is extended with a trusted origin/ABI (§6 G6 alternative), which is a protocol change and not part of this proposal |
| `firmware/DirectApp/**` (except `tools/image_manifest.py`), `bench-variants/**`, `manifest.json`, `ref/` | **no change** |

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
- **G6 — the loader enforces the image's origin itself.** This does not exist
  today (§1.2); it is new code, not a description of current behaviour. Three
  parts, all required:
  1. before the commit marker is programmed, the loader reads the three bytes at
     `ESCUPDATE_APP_ORIGIN`, requires `0x02` and a jump target inside
     `[APP_ORIGIN, APP_LIMIT)`, and fails the update (the manifest stays
     pending or absent) otherwise;
  2. every boot performs the same three-byte check inside
     `boot_window_decide()`, independently of the CRC, so a manifest committed
     by a different loader cannot start a stale-origin image;
  3. the host-only rule in `image_manifest.validate_bootapp_hex()` is **not**
     counted as either part — a host file check is not loader protection.
  The alternative, extending the wire/manifest with a trusted origin or image
  ABI, is a protocol change (§5) and only supersedes 1–2 if it is equally
  fail-closed; it is not proposed here. Archived images and DirectApp must stay
  byte-identical under all of this (`verify_direct_app.py` = `0 failure(s)`,
  `manifest.json` unmodified, `ref/` untouched per `C-01`).
- **G7 — paired constants, two repositories.** `check_sync.py` compares the two
  copies of the protocol document and the vector generator; it does not read
  `ESCUPDATE_APP_ORIGIN`, `ESCUPDATE_APP_LIMIT` or `ESCUPDATE_MAX_IMAGE_BYTES`,
  and `tools/escupdate/run_host_tests.py` compares only the ESC header against
  the ESC Python constants. The new `tools/escupdate/check_layout_constants.py`
  (§3.5, §5) must compare the ESC header, `image_manifest.py`, both `.uvproj`
  files, `START251.A51` and the flight-controller `UPDATE_MAX_IMAGE_LENGTH`, and
  must land in the same commit as the constants. `check_sync.py` and
  `check_sync.py --other <fc>` stay PASS, and the paired check gets the same
  negative verification as G3.
- **G8 — host tests, no hardware.** New arithmetic/range host tests for the new
  origin, including the "image shorter than window" and "request straddles
  `0xFFF600`" cases, plus the G6 reset-vector cases: image shorter than three
  bytes, first byte not `0x02`, target below `APP_ORIGIN`, target at
  `APP_LIMIT`, target at `APP_LIMIT-1`, and a read error on the first three
  bytes. No ISP, no port, no motor; `--run` is never passed.

G5's bench item and the Task 1 settings gate are the two things this proposal
deliberately leaves open: it cannot be completed, only reviewed.

## 7. What this proposal does not claim

- Not approved, not implemented, not scheduled. No constant, project file,
  protocol header or source file was changed for it.
- No merged loader exists; no functional loader map exists; no deployable or
  installable image exists; nothing here may be flashed.
- No claim that an old-origin image is refused today. It is not: the ERASE wire
  carries no origin or ABI and the loader checks only the pending record and a
  CRC (§1.2). G6 is the missing work, not an existing property.
- No relocated BootApp image has been measured. The archived DirectApp sizes
  are full-chip sizes and are not a measurement of a relocated BootApp.
- No claim that the ISP erase physically reaches the settings page. The NO-GO
  rests on that extent being unprovable, which is sufficient on its own (§3.6).
- No `EA` invariant across a hand-off: the validation profile contains no
  hand-off, and its `EA`-clear property is a statement about that image only
  (§2.3).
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
make visible. `tools/escupdate/check_layout_constants.py` (G7) does not exist
yet; until it does, nothing checks the flight-controller constant.

`BC-01`..`BC-08` must still report the 4 KiB REFUSED verdict with the same
numbers, because nothing in this proposal moved a constant. If a future
increment makes them report anything else without gates G1–G8 being satisfied,
that is the failure this document is meant to make visible.
