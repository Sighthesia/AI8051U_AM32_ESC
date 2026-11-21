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

The G6 image-origin identity record in §2.4 is **design only**: no
`IDENTITY_OFFSET`, record size, magic, encoding, ABI value or final origin is
approved, no BootApp carries such a record, and no loader code reads one. G6's
fail-closed form also requires a protocol-breaking pre-erase origin/ABI field
on ERASE and in the manifest; no such wire or manifest change is approved or
implemented. No implementation or image for G6 exists.

Baseline: `eab8682` (`docs(bootloader): correct the layout proposal against
loader evidence`), on top of `2879390`, `43219d8`, `2aadcb3`, `870a844` and
the capacity refusal `a96e497` (`feat(bootloader): refuse the 4 KiB loader
window with measured capacity checks`). The measured refusal this proposal
starts from is `LOADER_WINDOW_CAPACITY.md` and the `BC-01`..`BC-08` checks in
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
| Loader→app hand-off | not written | manifest decode, origin-identity record check, `EA` clear held through the jump, `SP` reload, jump; also the image ABI the BootApp and loader must agree on |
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
  reads the reset vector nor any image origin-identity record at all;
- the only reset-vector rule in the tree is the **host-only** HEX validator
  `validate_bootapp_hex()` in
  `firmware/DirectApp/tools/image_manifest.py`. It runs on a file before an
  install and is linked into neither the loader nor the BootApp.

So an image built for the old origin keeps a valid CRC, commits, and is then
started through its stale `LJMP` operand. A reset-vector target bounds check
cannot close this: the measured BootApp at `0xFF1000` begins `02 34 9C` —
`LJMP 0xFF349C` — and its highest written byte is `0xFF36D7` (9,944 B). Move
those bytes to `APP_ORIGIN = 0xFF2A00` without relinking, as a raw copy or as
the current sender's `APP_ORIGIN + block_offset` write does, and the stale
operand still names `0xFF349C`: inside `[0xFF2A00, 0xFFF600)` and inside the
moved image. Both the opcode and the target-bounds rule are satisfied, so the
check accepts the image and transfers control to code linked for the old
origin.

The loader must gain an origin identity carried by the image itself, not
inferred from its first instruction (§2.4, §6 G6). The embedded record alone
cannot be checked before the destructive ERASE, because it arrives with the
image; the only fail-closed form therefore also requires a pre-erase origin/ABI
declaration on the wire and in the manifest, which is protocol-breaking and
not approved (§2.4, G6).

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
| `firmware/Bootloader/Src/bootloader_iap.c`, `firmware/Bootloader/Src/boot_window.c` | pre-erase target check and image origin-identity record validation before the commit and at every boot (§2.4, §6 G6) | the CRC range is derived from the origin but nothing today rejects an old-origin image |
| `firmware/Src/escupdate_protocol.c`, `firmware/Src/escupdate_maint.c`, `firmware/Src/escupdate_maint_adapter.c` | the origin-derived offsets remain; G6 adds the ERASE target origin/ABI fields and the pre-erase comparison (§2.4) | must be re-read, not assumed, because they compile the origin into the CRC range and the sender's offsets; the protocol fields are the wire-side half of G6 |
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
loader runs with `EA = 0` from reset through the hand-off `LJMP`** and enables
no interrupt. That is a property of the current validation image (`EA` clear,
no handler linked) and of what `verify_bootloader_validation.py` checks in it;
it is not a proof about a hand-off, because the validation profile contains no
hand-off. The hand-off listing is the evidence, and it does not exist yet
(§6 G5). Under R1 the fixed slots
hold whatever the loader linked there and are never a safe entry; under R2 they
are deliberate trampolines. Either way they cannot be reclaimed for general
code, and the capacity record's 9,944-byte lower bound does not include the R2
block.

The hand-off itself is part of the proposal's minimum loader contract:

1. manifest decoded and committed (`magic`, ABI, length, CRC32, generation,
   commit `0xA55A`), the full-image CRC verified by readback and covering the
   origin-identity record at `APP_ORIGIN + IDENTITY_OFFSET`, and — before that
   commit became durable — that record read back from flash and validated
   against the loader's compiled origin/ABI (§2.4, §6 G6);
2. `EA` clear, `SP` reset to the C251 startup value, no loader-owned peripheral
   left in a state the app does not re-initialise;
3. `LJMP` to the `LJMP` at `APP_ORIGIN` (i.e. the app's own reset entry), never
   directly into app code and never into a middle of an image;
4. no return path: the loader's post-jump state does not matter.

Step 3 still needs the word at `APP_ORIGIN` to be a valid `LJMP` whose target
is inside the image; that is a control-transfer sanity check, not an origin
identity check. The measured stale-operand case in §1.2 satisfies it. Origin
identity comes from the record in §2.4. `image_manifest.py`'s existing
reset-target rule is host-only; the loader has no equivalent today (§1.2).

### 2.4 Image origin identity record (G6)

The reset `LJMP` operand must not be used as the origin identity. The measured
BootApp at the current origin starts with `02 34 9C` at `0xFF1000`, i.e.
`LJMP 0xFF349C`, and its image is 9,944 B (highest written byte `0xFF36D7`).
Copy or rebase those bytes to `APP_ORIGIN = 0xFF2A00` without relinking — a raw
move, or the current sender writing each block at `APP_ORIGIN + block_offset`
— and the stale operand still says `0xFF349C`. That address is inside
`[0xFF2A00, 0xFFF600)` and inside the moved image, so opcode-and-bounds testing
accepts it. The operand is an absolute address produced by the old link; its
range does not encode which link produced it.

The identity must be a fixed-size record built into the image itself:

| Field | Purpose | Approval state |
|---|---|---|
| magic | fixed byte string that erased (`0xFF`), zero-filled and ordinary code do not match | bytes unapproved |
| encoding version | reject a record layout this loader does not understand instead of decoding it as another version | value unapproved |
| origin | literal build-time link origin; loader requires it to equal `ESCUPDATE_APP_ORIGIN` | field width/endianness unapproved |
| ABI | BootApp/loader contract value; loader requires it to equal its own | whether this reuses the manifest ABI is unapproved |
| record check | detects a torn or partially programmed record; in addition to the whole-image CRC | algorithm unapproved |

The record lives at `APP_ORIGIN + IDENTITY_OFFSET`. `IDENTITY_OFFSET` is a
shared constant, is not `0..2` (those bytes are the reset `LJMP`), and the
whole record must end below `APP_LIMIT`. The exact offset and record size are
not approved here; they are fixed once, together with `APP_ORIGIN`, and every
consumer below uses the same value. The record is produced by the BootApp
build; the loader may only read it. If the loader wrote it during install, a
stale image could be relabelled and the identity would be worthless.

The record's `origin` field is a **literal build-time value of the shared
`ESCUPDATE_APP_ORIGIN`** — the same value the BootApp build uses for
`CodeBaseAddress`, the `INTVECTOR` operand and the `START251.A51` reset
segment, with G7's paired check rejecting any disagreement. It is not computed
at run time, not taken from the current link address, and not patched by the
loader or the host after linking. The host validator reads the literal bytes
at the fixed absolute address and requires them to equal its own `APP_ORIGIN`;
the loader reads the same literal from flash and requires it to equal its
compiled `ESCUPDATE_APP_ORIGIN`. A build where the record is not at the
map-proven address, or whose literal differs from `APP_ORIGIN`, fails the map
placement check or the host validator rather than producing an installable
image.

**Linker/validator enforcement.** The record's address is proved by the C251
map, not assumed from a directive. `START251.A51`'s existing `CSEG AT 1000H`
is measured to place `?CO?START251?4` at `FF1000H`–`FF1002H`; that is evidence
about that one segment, not a licence to assume an undocumented
absolute-segment syntax for a new one. The BootApp must reserve the record at
`APP_ORIGIN + IDENTITY_OFFSET` by a mechanism whose linked output the map shows
at exactly that address and size. `verify_boot_profiles.py` must assert the
map segment address and size, and the negative test must move the segment (or
change `APP_ORIGIN` without moving it) and observe FAIL before restoring PASS.
On the host, `validate_bootapp_hex()` must require every record byte to be
explicitly present at `APP_ORIGIN + IDENTITY_OFFSET`, decode it, and require
`origin == APP_ORIGIN`, a supported encoding version, the expected ABI and a
valid record check. An image too short to contain the record, or with a hole at
the record address, is rejected. The existing reset-LJMP rule stays, but only
as a container sanity check; it is not the identity test.

**Transaction order — the erase cannot be the check point.** The current
ERASE_APP message carries only `image_length` and `image_crc32`, and
`escupdate_maint_accept_erase()` calls `gate->ops.erase_app()` before
`escupdate_session_mark_erased()`; DATA is only accepted after the erase has
completed. The record arrives with the image bytes, so it cannot be read
before the app window has been erased. A record check at commit would
therefore reject an old-origin image only after destroying the running app,
which is not fail-closed for the update path.

G6 therefore requires a protocol-breaking pre-erase declaration: ERASE_APP
also carries the target origin and image ABI, and the manifest records both.
The loader compares the declared origin/ABI with its compiled
`ESCUPDATE_APP_ORIGIN`/ABI **before the first durable operation** — the
manifest-page erase/invalidation or any application `erase_page` — and refuses
the request without touching either region on any mismatch. This changes the
ERASE wire struct and decoder (`escbus_maint_erase_t`,
`escbus_maint_decode_erase()`), the semantic message, the protocol document in
both repositories, the vector generator, the flight-controller driver, and the
manifest length/decoder and its ABI. It is protocol-breaking and is **not
approved** by this proposal. Without it, no update path may be enabled: the
only safe behaviour is to leave the current app in place, which still requires
the target origin/ABI before erase.

The embedded record is the durable, content-bound identity; the wire/manifest
declaration is the pre-erase companion that makes rejection happen before the
old app is destroyed. Neither alone is sufficient: the record alone is too
late, and the declaration alone is not tied to the image bytes.

**Durable verification at commit.** After the pre-erase declaration has been
accepted, the record is part of the image bytes and
`bootloader_iap_read_crc()` reads
`[ESCUPDATE_APP_ORIGIN, ESCUPDATE_APP_ORIGIN + image_length)`, so the record is
inside the CRC range once `image_length >= IDENTITY_OFFSET + record size`. The
loader must check that floor before reading. Before the commit marker is
programmed, `bootloader_iap_manifest_commit()` reads the record back from flash
(not from the sender's buffer), validates it against the loader's compiled
origin/ABI, requires the manifest's recorded target origin and image ABI to
agree with the record, and only then accepts the CRC and commits. A failure leaves the manifest pending or absent. The
loader never writes the record separately, so the install path cannot relabel
an old image. The wire declaration alone is not durable content: a host that
declares the new origin but sends old image bytes must still fail the flash
record check. In that lying-declaration case the erase has already happened,
but the commit is refused, no stale image boots, and the loader remains
available for a correct retry; the pre-erase declaration is the normal-path
protection and the record is the content check.

**Every boot.** `boot_window_decide()` and `bootloader_iap_boot_check()` must
decode the manifest, require its recorded target origin and image ABI to equal
the loader's compiled values, require `image_length` to cover the record, read
and validate the record at the fixed address, and then verify the CRC over the
whole image before returning BOOT_APP. This is what stops a manifest committed by a
different loader from starting a stale-origin image.

**What this proves.** It proves the image declares the loader's origin and ABI
at a fixed location, that the literal declaration was built from the shared
origin definition, and that the whole-image CRC the loader recomputes from
flash covers it. It does **not** prove that every absolute operand in the
image was relinked, and it is not a signature: a deliberate rewrite of the
record plus a recomputed CRC is outside this threat model. The case it closes
is the accidental or silently moved old-origin image — a copied old image
brings its old marker with it and is rejected — not a malicious image crafted
with a new-origin marker.

**Unapproved.** `IDENTITY_OFFSET`, record size, magic bytes, field widths and
endianness, record-check algorithm, ABI value, the pre-erase wire encoding of
origin/ABI, the manifest encoding/length and the final `APP_ORIGIN` are all
unapproved. G8 must pin the record encoding with host tests before it is used.
No BootApp image contains the record, no loader code reads one, and no protocol
document carries the pre-erase field today.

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
  image-identity-record gate (§2.4, §6 G6) is separate from any ABI check.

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
  on the host by construction. The loader itself has no image identity check
  yet (§1.2), so that rejection is a host-tool property, not a loader
  guarantee; G6 would also reject them for lacking the record;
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
own range checks are authoritative. Under G6 it must also send the target
origin/ABI in ERASE_APP, because the loader cannot validate an image record
that has not been written yet. An image composed for the old origin is **not**
refused by the manifest today — its length and CRC are both valid — so the
refusal has to come from the pre-erase declaration check and the
image-identity-record check (§2.4, §6 G6) once they exist. No part of this
proposal may be read as claiming either check is already in place.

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

Listed so the scope is reviewable, not as an implementation plan. Rows marked
**(protocol)** are the protocol-breaking pre-erase declaration G6 requires;
none of them is approved by this document.

| File | Change |
|---|---|
| `firmware/Inc/escupdate_protocol.h` | `ESCUPDATE_APP_ORIGIN` and `ESCUPDATE_MAX_IMAGE_BYTES`; identity-record offset/size/ABI constants; ERASE target origin/image-ABI fields and matching manifest fields (`ESCUPDATE_MANIFEST_LEN`/ABI change). Exact names, values and encodings unapproved |
| `firmware/Inc/escbus.h`, `firmware/Src/escbus.c` **(protocol)** | ERASE payload struct, decoder and encoder: target origin + ABI |
| `tools/escbus/gen_vectors.py` and the generated frame vectors **(protocol)** | ERASE vector with origin/ABI; `check_sync.py` must stay PASS with the FC copy |
| `firmware/Src/escupdate_protocol.c` **(protocol)** | ERASE accepts and retains target origin/ABI; manifest encode/decode carries them |
| `firmware/Src/escupdate_maint.c`, `firmware/Src/escupdate_maint_adapter.c` **(protocol)** | compare the declared target origin/ABI before `erase_app`; refuse without erasing |
| `firmware/Bootloader/AI8051U_Bootloader.uvproj` | `ReserveString` start |
| `firmware/BootApp/AI8051U_BootApp.uvproj` | `CodeBaseAddress`, `INTVECTOR(APP_ORIGIN - 0xFF0000)`, `ReserveString`, and the source/section that reserves the identity record |
| `firmware/BootApp/START251.A51` | `CSEG AT 1000H` → `CSEG AT <origin offset>H`; the reset `LJMP` comes from this segment, not from `CodeBaseAddress`/`INTVECTOR` |
| `firmware/BootApp/` identity-record source (new or existing; file not chosen) | a fixed-size record at `APP_ORIGIN + IDENTITY_OFFSET`; the C251 map must show the named section at exactly that address and size, and its encoding is separately tested. No undocumented absolute-segment syntax is assumed here |
| `firmware/Bootloader/Src/` new trampoline source | fixed-slot `LJMP` table at `0xFF0003+8n` targeting `APP_ORIGIN+3+8n`; counted in the merged map, including the repacking of the code now linked at the window base |
| `firmware/Bootloader/Src/bootloader_iap.c` | pre-erase target check API; read the identity record back from flash, require `image_length` to cover it, validate magic/version/origin/ABI/check and match the manifest's recorded target origin/image ABI before the commit marker is programmed (§2.4, §6 G6) — new code, not a constant |
| `firmware/Bootloader/Src/boot_window.c` | recorded target origin/image-ABI check plus the same record validation in `boot_window_decide()` on every boot, in addition to the manifest CRC (§2.4, §6 G6) — new code |
| `firmware/DirectApp/tools/image_manifest.py` | `APP_ORIGIN` derivation, the region table in the docstring, and validation of the literal identity record at the fixed address; its reset-vector rule stays a host-only container check |
| `firmware/Bootloader/tools/verify_boot_profiles.py`, `test_verify_boot_profiles.py` | the hardcoded origin/vector-base/reset-section values behind `BC-01`, `BH-05`, `BP-*`; a new map assertion for the record section at `APP_ORIGIN + IDENTITY_OFFSET` with a negative test; the capacity verdict flips from REFUSED to a measured fit only under G1 |
| `firmware/Bootloader/tools/verify_bootloader_validation.py` | the asserted reset section (`0x1000`) and the quoted images it checks |
| `firmware/Bootloader/LOADER_WINDOW_CAPACITY.md` | superseded by a merged measurement, not deleted |
| `tools/escupdate/run_host_tests.py` | the macro/Python layout pair and the identity-record constants; pre-erase refusal, record, commit and boot cases; only its expected values, if the assertion shape already reads the constants |
| `tools/escupdate/check_layout_constants.py` (new) | paired ESC/FC constant check (§3.5): header, `image_manifest.py`, both `.uvproj`, `START251.A51`, the identity-record offset/ABI, the manifest's target origin/image ABI and FC `UPDATE_MAX_IMAGE_LENGTH` |
| `<fc>/libraries/AP_ESCBase/ESCBase_UpdateSession.h` **(protocol)** | `UPDATE_MAX_IMAGE_LENGTH` (hardcoded, currently `0xE600` in commit `fce1a2585c`) plus the ERASE target origin/ABI it sends |
| `docs/ESC_BUS_PROTOCOL.md` + FC copy **(protocol)** | both copies change together and stay byte-identical; `check_sync.py --other <fc>` must PASS against the new ERASE/vector set. This is the protocol-breaking part of §2.4/G6 |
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
  in the merged loader map and lies entirely below `APP_ORIGIN`.

  The current maps are the reason this is about displacement, not spare bytes.
  Neither links a `?PR?IV?` section, yet `AI8051U_Bootloader.map` starts
  ordinary code at `FF0003H` (`?PR?ESCUPDATE_SESSION_ACCEPT`) and
  `AI8051U_BootApp.map` starts it at `FF1003H`
  (`?PR?ESCUPDATE_MAINT_ADAPTER_HANDLE`). Inserting an R2 `LJMP` at each
  implemented slot therefore displaces and repacks source code that currently
  begins there; the merged map must show the trampoline segments and the
  repacked code, and the growth must include that displacement, not only
  `3 x implemented slots`. A missing repack (overlap) fails the gate.

  The loader must run with `EA = 0` from reset through the hand-off `LJMP` and
  enable no interrupt. The current validation image's `EA`-clear property is a
  statement about that image only: it links no hand-off, so it is not
  evidence for the hand-off sequence. The hand-off listing must show the
  sequence and the absence of interrupt enables; it does not exist yet. A
  bench hand-off measurement is a separate, later gate.
- **G6 — the loader enforces the image's declared origin from the image, not
  from the reset target.** This does not exist today (§1.2); it is new code
  and a protocol change, not a description of current behaviour. A
  reset-vector target bounds check is not an identity check: the measured
  `0xFF1000` image begins `02 34 9C` and is 9,944 B long, so at `0xFF2A00` its
  stale target `0xFF349C` is still inside the new window and populated (§1.2).
  All of the following parts are required:
  1. **Pre-erase declaration (protocol-breaking).** ERASE_APP must carry the
     target origin and image ABI, and the manifest must record them. The
     loader must compare the declared origin/ABI with its compiled
     `ESCUPDATE_APP_ORIGIN`/ABI **before the first durable operation** (manifest
     invalidation or app `erase_page`) and refuse without touching either
     region on mismatch. The current order —
     `escupdate_maint_accept_erase()` erases, then `mark_erased()` allows
     DATA — is why a commit-time check alone is not fail-closed: the old app
     would already be gone when the image record is first readable. This is a
     wire/manifest/protocol change; without it no update path may be enabled.
  2. **Build/link and host validation.** Every BootApp carries the record at
     `APP_ORIGIN + IDENTITY_OFFSET`, with `origin` a literal from the same
     `APP_ORIGIN` definition used for `CodeBaseAddress`, `INTVECTOR` and
     `START251.A51`. The C251 map must show the named record section at
     exactly that address and size, and `verify_boot_profiles.py` must assert
     it with the same negative verification as G3. The host validator must
     require every record byte explicitly present at that absolute address,
     decode it, and require `origin == APP_ORIGIN`, the supported encoding
     version, the expected ABI and a valid record check. An image too short
     to contain the record, a hole at the record address, or a mismatching
     field is rejected. `IDENTITY_OFFSET`, record size, encoding, ABI and the
     final origin are fixed in the same change; none of them is approved here.
  3. **Durable commit.** Before the commit marker is programmed,
     `bootloader_iap_manifest_commit()` reads the record back from flash (not
     from the sender's buffer), validates it against its compiled origin/ABI,
     requires the manifest's recorded target origin and image ABI to agree with
     the record, and requires `image_length >= IDENTITY_OFFSET + record size`. The full-image CRC is
     computed from flash over `[APP_ORIGIN, APP_ORIGIN + image_length)` and
     therefore covers the record. Any failure leaves the manifest pending or
     absent. The loader never writes the record separately, so the install
     path cannot relabel an old image.
  4. **Every boot.** `boot_window_decide()` and
     `bootloader_iap_boot_check()` must decode the manifest, require its
     recorded target origin and image ABI to equal the loader's compiled
     values, require `image_length` to cover the record, validate the record at
     the fixed address, and then verify the full-image CRC before returning
     BOOT_APP. A manifest committed
     by a different loader cannot start a stale-origin image.
  The host-only reset-target rule in `image_manifest.validate_bootapp_hex()`
  is **not** part of G6 and does not satisfy it — a host file check is not
  loader protection. Archived images and DirectApp must stay byte-identical
  under all of this (`verify_direct_app.py` = `0 failure(s)`, `manifest.json`
  unmodified, `ref/` untouched per `C-01`).
- **G7 — paired constants and protocol, two repositories.** `check_sync.py`
  compares the two copies of the protocol document and the vector generator;
  it does not read `ESCUPDATE_APP_ORIGIN`, `ESCUPDATE_APP_LIMIT` or
  `ESCUPDATE_MAX_IMAGE_BYTES`, and `tools/escupdate/run_host_tests.py` compares
  only the ESC header against the ESC Python constants. The new
  `tools/escupdate/check_layout_constants.py` (§3.5, §5) must compare the ESC
  header, `image_manifest.py`, both `.uvproj` files, `START251.A51`, the
  identity-record offset/size/ABI and the manifest's target origin/image ABI,
  and the flight-controller `UPDATE_MAX_IMAGE_LENGTH`; it must land in the same commit
  as the constants. Because G6 requires the ERASE origin/ABI field, the two
  copies of `docs/ESC_BUS_PROTOCOL.md` and `tools/escbus/gen_vectors.py` change
  together and `check_sync.py --other <fc>` must PASS on the new vectors; the
  current PASS is not evidence for the new field. The paired check gets the
  same negative verification as G3.
- **G8 — host tests, no hardware.** New arithmetic/range host tests for the new
  origin, including the "image shorter than window" and "request straddles
  `0xFFF600`" cases, plus the G6 cases. Pre-erase: ERASE with wrong origin,
  wrong ABI, or a missing field is refused and neither the
  manifest-invalidation nor the erase callback is invoked; ERASE with the
  correct declaration is the only one that reaches them. Record: image shorter
  than `IDENTITY_OFFSET + record size`; record absent or a `0xFF` hole at the
  fixed address; bad magic; bad encoding version; literal `origin`
  below/above `APP_ORIGIN`, including the measured
  old origin `0xFF1000`; wrong ABI; failed record check; read error at the
  record; and a valid record at exactly the minimum image length. The
  stale-`LJMP` image from §1.2 (target in range, old record origin) must be
  rejected at commit even when the wire/manifest declaration claims the new
  origin. A record byte altered after the CRC is computed must fail the
  full-image CRC. Boot: recorded target origin/image ABI mismatch, record
  origin/ABI mismatch and CRC mismatch each keep the loader in loader mode. The existing
  reset-opcode/target tests stay as host-validator container tests; they are
  not G6 identity tests. No ISP, no port, no motor; `--run` is never passed.

G5's bench item and the Task 1 settings gate are the two things this proposal
deliberately leaves open: it cannot be completed, only reviewed.

## 7. What this proposal does not claim

- Not approved, not implemented, not scheduled. No constant, project file,
  protocol document, protocol header or source file was changed for it.
- No merged loader exists; no functional loader map exists; no deployable or
  installable image exists; nothing here may be flashed.
- No claim that an old-origin image is refused today. It is not: the ERASE wire
  carries no origin or ABI and the loader checks only the pending record and a
  CRC (§1.2). G6 is the missing work, not an existing property.
- No claim that the embedded identity record alone makes the update path
  fail-closed. `escupdate_maint_accept_erase()` erases before DATA, so the
  record is not readable until the app has already been erased; G6 requires a
  protocol-breaking pre-erase origin/ABI declaration, which is neither
  approved nor implemented here.
- No claim that the record proves every absolute operand was relinked. It
  proves a build-time declaration covered by CRC, not a signature; a deliberate
  rewrite of the record with a recomputed CRC is outside the threat model. It
  closes the accidental or silently moved old-origin image only (§2.4).
- No exact `IDENTITY_OFFSET`, record size, magic, encoding, ABI value, manifest
  origin/ABI encoding, pre-erase wire encoding or final origin is approved. No
  BootApp image contains a record and no loader code reads one.
- No relocated BootApp image has been measured. The archived DirectApp sizes
  are full-chip sizes and are not a measurement of a relocated BootApp.
- No claim that the ISP erase physically reaches the settings page. The NO-GO
  rests on that extent being unprovable, which is sufficient on its own (§3.6).
- No `EA` invariant across a hand-off today: the requirement is `EA = 0` from
  reset through the hand-off `LJMP`, but the validation profile contains no
  hand-off, so its `EA`-clear property is a statement about that image only
  (§2.3, G5).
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
`Ran 58 tests ... OK` and `27 checks, 0 failure(s)`. A different verdict
without gates G1–G8 being satisfied is the failure this document is meant to
make visible. `tools/escupdate/check_layout_constants.py` (G7) does not exist
yet; until it does, nothing checks the flight-controller constant. The G6
protocol change, when implemented, must additionally keep `check_sync.py
--other <fc>` PASS after both protocol copies and the vector generator are
updated; this increment changes none of those files.

`BC-01`..`BC-08` must still report the 4 KiB REFUSED verdict with the same
numbers, because nothing in this proposal moved a constant. If a future
increment makes them report anything else without gates G1–G8 being satisfied,
that is the failure this document is meant to make visible.
