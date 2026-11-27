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
`IDENTITY_OFFSET`, record size, magic, encoding, image-ABI value or final
origin is approved, no BootApp carries such a record, and no loader code reads
one. G6's fail-closed form also requires a protocol-breaking pre-erase
origin/image-ABI field on ERASE and in the manifest; no such wire or manifest
change is approved or implemented. No implementation or image for G6 exists.

The C251 placement mechanism in §2.4 and G9 is supported by **read-only,
no-flash scratch builds** made outside this tree with the same C251 V5.60
toolchain: no scratch source, map or image is committed here, no product
project source implements it, and no marker build or image exists. Those
scratch builds also measured the µVision `CodeBaseAddress` field as inert, so
§2.2 no longer treats it as an absolute origin control.

The **exact** `ESCUPDATE_APP_ORIGIN` and the **exact** identity-record encoding
remain unapproved. This document fixes the shape of the check and its evidence
chain, not a number or a byte layout. Two ABI names are used at proposal level
only: `ESCUPDATE_MANIFEST_ABI` is the wire/storage format version of the
manifest record (`firmware/Inc/escupdate_protocol.h`, currently `1`, which
identifies exactly the 16-byte layout decoded by
`escupdate_manifest_decode()`), and `ESCUPDATE_IMAGE_ABI` is a **proposal
placeholder** for a separate image/layout contract (origin, hardware-slot
convention, identity-record encoding). Neither its name, width nor value is
approved, and no such constant exists in either repository today.

G6 changes the manifest record's length and layout (it adds the target origin
and image ABI), and a changed record length/layout is a **new manifest format**:
it cannot keep `ESCUPDATE_MANIFEST_ABI = 1`, because that value is the only
field that distinguishes one record layout from another and a decoder given the
wrong layout would misinterpret bytes rather than refuse them. The new format
therefore needs its own manifest-format version. **No numeric value for it is
assigned by this document**; it is fixed in the same change that changes the
record. Both sides must refuse a version they do not implement — a new loader
refuses a legacy `1` record and a legacy consumer refuses the new one — instead
of reinterpreting it. This is a manifest-format change, not an image change:
`ESCUPDATE_IMAGE_ABI` stays a separate contract.

Baseline: `eab8682` (`docs(bootloader): correct the layout proposal against
loader evidence`), on top of `2879390`, `43219d8`, `2aadcb3`, `870a844` and
the capacity refusal `a96e497` (`feat(bootloader): refuse the 4 KiB loader
window with measured capacity checks`). This revision is written against
`d7e7813` plus `0178eaf` (`docs(bootloader): fix the G6 data path and pre-erase
length floor`). The measured refusal this proposal starts from is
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
| UART driver and transport | product `firmware/Mcu/8051u/Src/uart.c` + `eeprom.c` are linked only by DirectApp; that file's receive ISR is compiled only under `ESC_BUS_EXTERNAL_RX`, which the default product `DirectApp` target does not define | ring buffer, ISR or polled byte path, per-byte timing — none of it measured |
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
- `escupdate_maint_accept_erase()` (`firmware/Src/escupdate_maint.c`) calls
  `gate->ops.erase_app(context, image_length, image_crc32)`; neither the
  ERASE message nor the callback signature has an origin or an image-ABI
  parameter, and nothing compares `image_length` with an identity-record floor,
  so a too-short image with a plausible CRC is erased and only rejected later
  by the commit readback;
- `bootloader_iap_manifest_commit()`
  (`firmware/Bootloader/Src/bootloader_iap.c`) verifies that the pending record
  equals what it re-encodes plus a full-image CRC, and the record it encodes
  carries the loader's own `ESCUPDATE_MANIFEST_ABI`; that value is the
  manifest **wire/storage format** ABI, not an image or origin identity, and
  neither field identifies an origin;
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
image; the only fail-closed form therefore also requires a pre-erase
origin/image-ABI declaration on the wire and in the manifest, **and** the
identity length floor
checked against ERASE's `image_length` before the first durable operation.
That is protocol-breaking and is not approved (§2.4, G6).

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
| Manifest page | `[0xFFF600, 0xFFF800)` | loader | the loader's only other writable region: one 512 B page (`bootloader_iap_manifest_page_ok`); one manifest record at `0xFFF600`, committed last. The **page** is the invariant, not the record length: today the record is 16 B at `ESCUPDATE_MANIFEST_ABI = 1`, and G6's longer record is a new manifest format that must carry a new manifest-format version (§2.4) |
| Protected tail / settings | `[0xFFF800, 0x1000000)` | application | never erased or programmed by loader, BootApp or manifest code |

The manifest page is **loader-writable by design** and is not a protected
region: it is excluded from the static no-write proof (G4) precisely because
the loader must erase and commit it. The protected tail is the opposite: no
firmware path writes it, and full-chip ISP is not an admissible maintenance
route for it either, because that erase cannot be range-limited (§3.6). Only
the loader window has no software path at all, and that path is currently
NO-GO.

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
| `firmware/BootApp/AI8051U_BootApp.uvproj` | `INTVECTOR(APP_ORIGIN - 0xFF0000)` (today `0x1000`), `ReserveString = 0xFF0000-<origin-1>,0xFFF600-0xFFFFFF`; **not** `CodeBaseAddress` | `ReserveString` declares which ranges the link is meant to leave alone, but it is **not** a hard guard: L251 `RESERVE` refuses nothing, it reports `*** WARNING L30: MEMORY SPACE OVERLAP` (and `*** OVERLAP ***` in the map) when an absolute `AT` segment lands in a reserved range, and the link still completes. A BootApp linked below its own origin can therefore be produced and merely warned about — including through the reset `CSEG AT` and the `?PR?BOOTAPPID SEGMENT CODE AT` segment, which are absolute. The guarantee is the clean map/HEX required by G9 (`BH-09`) and `BH-05`: no `*** OVERLAP ***` row, no `L30` warning, reset and marker at their exact addresses. Placement itself must come from the segment offsets and be read back from the map (§2.4, G9) |
| `firmware/BootApp/START251.A51` | `CSEG AT 1000H` → `CSEG AT <origin offset>H`, plus a second named absolute segment after the reset pair, `?PR?BOOTAPPID SEGMENT CODE AT (APP_ORIGIN_REC + IDENTITY_OFFSET)` (§2.4, G9) | this file carries the measured placement controls: `CSEG AT` moves the reset `LJMP`, `SEGMENT CODE AT` places the identity record at a full 24-bit address, and neither `INTVECTOR` nor `CodeBaseAddress` moves the reset |
| `firmware/Bootloader/tools/verify_boot_profiles.py`, `test_verify_boot_profiles.py`, `verify_bootloader_validation.py` | the hardcoded `APP_ORIGIN`/`VECTOR_OFFSET`/reset-section values and the docstrings that quote `0xFF1000`/`1000H`, plus the new `BH-09` marker map/HEX gate and its `WARNING L30` / `*** OVERLAP ***` detection | they assert the *old* origin; left alone they either fail loudly or keep passing against a stale constant |
| `firmware/Bootloader/Src/bootloader_iap.c`, `firmware/Bootloader/Src/boot_window.c` | manifest target origin/image-ABI comparison and image origin-identity record validation at commit and at every boot; `image_length` floor before the record read (§2.4, §6 G6) | the CRC range is derived from the origin but nothing today rejects an old-origin image; this layer owns the **durable** checks, not the declaration check |
| `firmware/Inc/escupdate_maint.h`, `firmware/Src/escupdate_maint.c`, `firmware/Src/escupdate_maint_adapter.c` | the pre-erase declared origin/image-ABI comparison and the identity length floor **before `escupdate_session_accept()`** (so a refusal changes no session state) and before any durable callback, plus carrying both fields in the semantic message and the `erase_app` callback (§2.4) | this is where ERASE is admitted and where `erase_app` is invoked, so a check that lives only in the Bootloader files runs **after** the app window is already erased. `bootloader_iap` never sees the declaration |
| `firmware/Inc/escupdate_protocol.h`, `firmware/Src/escupdate_protocol.c` | `ESCUPDATE_APP_ORIGIN`; `ESCUPDATE_IMAGE_ABI` (proposal name); `escupdate_message_t` ERASE target-origin/image-ABI fields; `escupdate_session_t` retention; `escupdate_manifest_t` origin/image-ABI fields and `ESCUPDATE_MANIFEST_LEN`/encode/decode with a **new manifest-format version** for the new length/layout (§2.4) | the manifest format and the semantic message are the two carriers between the wire and the commit; a field missing here cannot reach the Bootloader check, and a widened record under the old version cannot be told apart from the 16-byte one |
| `tools/escupdate/loader_transaction.h`, `tools/escupdate/loader_transaction.c` | the host transaction's pending and committed manifest builders, and the erase callback it passes to the gate (§2.4) | it composes the real gate with the real record builders; left unchanged it builds manifests without the new fields and its tests would prove a shape the product cannot use |
| `firmware/Bootloader/AI8051U_Bootloader.uvproj` | `ReserveString = <origin>-0xFFFFFF` | the loader is meant not to link into the app window; as with the BootApp side this is a declaration that L251 enforces only by warning (`L30`), so the map/HEX must be checked, not the reserve |
| `tools/escupdate/run_host_tests.py` | layout assertion reads the macros and Python constants and compares | existing guard, must keep comparing the real pair; it is ESC-local, so it cannot see the flight-controller copy (§3.5) |
| `tools/escupdate/check_layout_constants.py` (new) | paired check across ESC header, Python constants, both projects, `START251.A51`, `ESCUPDATE_IMAGE_ABI`, the identity-record offset/size and the flight-controller origin/image ABI/maximum | `check_sync.py` does not read any of these constants (§3.5) |
| flight-controller repo | `libraries/AP_ESCBase/ESCBase_UpdateSession.h` `UPDATE_MAX_IMAGE_LENGTH`, plus the origin and image-ABI constants the proposal adds, mirrored doc if it carries one | the maximum length is hardcoded there, not derived, and not compared by any current check; a maximum alone cannot identify a target origin or image ABI (§3.5) |

**Origin control in the C251 build — `CodeBaseAddress` is not one.**

| Spelling | Operand it takes | For `APP_ORIGIN = 0xFF2A00` |
|---|---|---|
| `START251.A51` `CSEG AT` | 16-bit offset from the actual CODE class base | `2A00H` |
| C251 `INTVECTOR(...)` | 16-bit offset from the actual CODE class base | `0x2A00` |
| `START251.A51` `?PR?BOOTAPPID SEGMENT CODE AT (...)` | full 24-bit absolute address | `0xFF2A00` |
| explicit `Lx51 MiscControls` `CLASSES (CODE (...))` | absolute CODE class base, a documented L251 control | the base the `CSEG AT` offset is then relative to |

The first two are **offsets from the CODE class base**, which is `FF0000H` in
every linked map in this tree (including the BootApp's, whose project still
says `CodeBaseAddress = 0xFF1000`). The µVision field `CodeBaseAddress` is
**not** evidence of a relocated base: it has no local documentation, three
read-only scratch builds measured it as inert (the generated L251 `.lnp` gained
no `CLASSES(CODE(...))` entry from it), and the archived build agrees — the
BootApp `.lnp` lists only `EDATA`/`HDATA` classes while the linked CODE base is
`FF0000H`. The origin must therefore be driven by the `CSEG AT`/`INTVECTOR`
offsets, or by an explicitly documented `CLASSES(CODE(...))` control whose
base those offsets are relative to, and the result must always be asserted
from the map (G9); a change that touches only `CodeBaseAddress` moves nothing.

Note the asymmetry: the loader's reserve is `[origin, 0x1000000)` — it is not
meant to link into the app window *or* the manifest/tail. The BootApp's reserve
is `[0xFF0000, origin)` plus `[0xFFF600, 0x1000000)` — it is not meant to link
into the loader or the manifest/tail. Both directions are needed; today only the
BootApp side is expressed that way. Neither reserve is a link barrier: an
absolute `AT` segment that lands in a reserved range produces
`*** WARNING L30: MEMORY SPACE OVERLAP` plus `*** OVERLAP ***` in the map and
the link still completes with exit status 0, so "a reserved range makes it
impossible to link there" is not a property this proposal relies on. The
enforcement is the clean map/HEX in G3/G9.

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
| **R2 — loader-owned trampolines (required for the product app)** | the loader places an `LJMP` at every implemented hardware slot `0xFF0003+8n`; the target is the app's relocated entry `APP_ORIGIN + 3 + 8n`, so the 16-bit operand written at the slot is `APP_ORIGIN + 3 + 8n - 0xFF0000` | 3 bytes per implemented slot at 8-byte spacing, permanently inside the loader window; the block spans up to the highest implemented vector | requires `APP_ORIGIN` (or the derived slot base) as a shared constant and must be counted in the merged measurement |

Three different 16-bit operands appear in this design and only one of them is
the reset/vector base offset:

| Operand | Value for `APP_ORIGIN = 0xFF2A00`, slot `n` | Where it belongs |
|---|---|---|
| `CSEG AT` / `INTVECTOR(...)` base offset | `2A00H` (`APP_ORIGIN - 0xFF0000`) | the app's own startup and its `?PR?IV?` table placement |
| reset `LJMP` operand at `APP_ORIGIN` | the app's entry, produced by the link — not this formula | the app image's first three bytes |
| trampoline `LJMP` operand at `0xFF0003 + 8n` | `2A03H + 8n` (`APP_ORIGIN + 3 + 8n - 0xFF0000`) | each loader-owned slot, and it changes with `n` |

Using the base offset as the trampoline operand would send **every** slot to the
app's reset entry instead of to its own vector entry — the gate's target check
must therefore compare against `APP_ORIGIN + 3 + 8n`, not against
`APP_ORIGIN` or `APP_ORIGIN - 0xFF0000`. The encoding shape is confirmed by the
archived BootApp: `02 34 9C` at `0xFF1000` is `LJMP 0xFF349C`, i.e. the operand
bytes are the low 16 bits of an absolute target, not a class-relative offset.

The two current maintenance maps show **zero** `?PR?IV?` sections because each
profile is a maintenance boundary only and links no interrupt handler. That
says nothing about the slots themselves: with no `?PR?IV?` table, both maps
still begin ordinary code at the window base
(`?PR?ESCUPDATE_SESSION_ACCEPT` at `FF0003H` in
`AI8051U_Bootloader.map`, `?PR?ESCUPDATE_MAINT_ADAPTER_HANDLE` at `FF1003H`
in `AI8051U_BootApp.map`). An R2 table has to displace or repack that code, and
that repacking is part of the merged measurement.

The app's vector set is measured, but only for the build that was archived, and
that build is not the default product build. The only archived map with
`?PR?IV?` sections is the bench variant
`firmware/DirectApp/bench-variants/escbus_p16_rx/firmware.map`
(`ESC_BUS_P16_RX=1` in its `build.txt`, i.e. `ESC_BUS_EXTERNAL_RX=1` in
`firmware/Inc/targets.h`); it carries `?PR?IV?1` at `FF000BH` (TMR0),
`?PR?IV?4` at `FF0023H` (UART1), `?PR?IV?20` at `FF00A3H` (TMR4) and
`?PR?IV?21` at `FF00ABH` (comparator). The UART1 entry is conditional on that
bench build: `firmware/Mcu/8051u/Src/uart.c` compiles `escbusUartISR`
(`INTERRUPT(UART1_VECTOR)`) only under `ESC_BUS_EXTERNAL_RX`, and the default
product `DirectApp` target has an empty `Define`, so neither `ESC_BUS_P16_RX`
nor `ESC_BUS_P17_RX_EXPERIMENT` is set and no UART receive ISR exists in that
build. The default product build's expected interrupt set is therefore
TMR0/TMR4/comparator (vectors 1, 20, 21), sourced from the handlers in
`firmware/Mcu/8051u/Src/stc8051u_it.c` (TMR0 and TMR4 unconditional, the
comparator handler compiled only while `DIRECT_APP_B1_COMPARATOR_CLOSED`); no
map of that default build is archived in this tree, so that set is stated from
the source, not from a map. Even three entries are enough that **R1 is not
viable for the app this loader exists to boot**, because the app cannot be
relied on to run with every interrupt disabled. The bench variant's fourth
(UART1) entry shows that any configuration which later enables
the external receive path adds another slot at `FF0023H`, i.e. inside the
loader window under every origin this proposal can choose. The reference
bootloader implements exactly R2: its `isr.asm` emits a 3-byte `LJMP` at each
`0003H + 8n` slot to `1000H +` the same offset. **Proposal default: R2**, with
the trampoline table included in the merged loader measurement; R1 remains
recorded only as the degenerate no-interrupt case.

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

1. manifest decoded and committed (`magic`, manifest-format ABI, length, CRC32,
   generation, commit `0xA55A`), with its recorded target origin and image ABI
   equal to the loader's compiled values, the full-image CRC verified by
   readback and covering the origin-identity record at
   `APP_ORIGIN + IDENTITY_OFFSET`, and — before that commit became durable —
   that record read back from flash and validated against the loader's compiled
   origin/image ABI (§2.4, §6 G6);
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
| origin | literal **absolute** build-time link origin (e.g. `0xFF2A00`), not the `INTVECTOR`/`CSEG` offset; loader requires it to equal `ESCUPDATE_APP_ORIGIN` | field width/endianness unapproved |
| image ABI | image/layout contract between BootApp and loader (origin, slot convention, record encoding); loader requires it to equal its own compiled `ESCUPDATE_IMAGE_ABI` | name, width and value unapproved; separate from the manifest-format ABI |
| record check | detects a torn or partially programmed record; in addition to the whole-image CRC | algorithm unapproved |

The record carries the **image ABI**; the manifest separately carries the
**manifest-format ABI** (`ESCUPDATE_MANIFEST_ABI`, which today versions the
16-byte record layout). G6 stores and compares both, which is why the proposal
keeps two names: `ESCUPDATE_MANIFEST_ABI` stays the manifest-format version and
`ESCUPDATE_IMAGE_ABI` is the origin/build contract (new name, value
unapproved). Reusing one number for both would silently tie a manifest layout
change to an image rebuild and make one of the two checks meaningless.

G6's longer record is a **different manifest format**, so it needs a new
manifest-format version; that value is not assigned here. What the change must
not do is keep `1` for the widened record: `escupdate_manifest_decode()`
requires `decoded.abi == ESCUPDATE_MANIFEST_ABI` and `len ==
ESCUPDATE_MANIFEST_LEN` against a fixed byte layout, so reusing `1` would make
the ABI field unable to tell the layouts apart and leave the only remaining
discriminator — the length — doing a job it was not defined for. The same
change must therefore: bump the manifest-format version for the new record
length/layout; have every decoder refuse a version it does not implement,
including refusing a legacy `1` record rather than reinterpreting its bytes;
and keep the commit field's byte position consistent across the pieces that
encode it — `BOOTLOADER_IAP_COMMIT_OFFSET = 14` with
`BOOTLOADER_IAP_COMMIT_BYTES = 2` in `firmware/Bootloader/Inc/bootloader_iap.h`
and the commit at `ESCUPDATE_MANIFEST_LEN - 2` in
`tools/escupdate/iap_model.c`. Those two spellings agree only at the current
length; a widened record must define **one** commit offset used by the header,
the product decoder and the host model, because a divergence would put the
marker where neither the invalidation readback nor the boot check expects it.

The record lives at `APP_ORIGIN + IDENTITY_OFFSET`. `IDENTITY_OFFSET` is a
shared constant, is not `0..2` (those bytes are the reset `LJMP`), and the
whole record must end below `APP_LIMIT`. The exact offset and record size are
not approved here; they are fixed once, together with `APP_ORIGIN`, and every
consumer below uses the same value.

The record is a **BootApp build-time record**, not a loader-generated one. It
is emitted by the BootApp build like any other image constant, so it reaches
flash only as ordinary image bytes inside the image DATA: the loader programs
the whole app window through IAP, and the record is programmed by that same
path as part of `image_length`, never by an extra write. What the loader must
not do is **synthesize, relabel, patch or rewrite** the record as a separate
operation — no loader-computed origin, no post-program fix-up, no separate
record-only program, no rewrite after the image CRC is taken. A loader that
could write or adjust the record itself could relabel a stale image and the
identity would be worthless. Reading the record back before commit and at
every boot is a read, not a second write.

The record's `origin` field is the **absolute** build-time address — at the
current layout `0xFF1000`, at the §1 floor example `0xFF2A00` — and must equal
the shared `ESCUPDATE_APP_ORIGIN` literally. It comes from the same *source*
constant as the rest of the BootApp link, but that constant reaches the tools
in three placement spellings, only one of which is absolute, plus the record
bytes emitted from it (§2.2):

| Spelling | Operand | For `APP_ORIGIN = 0xFF2A00` |
|---|---|---|
| `START251.A51` `CSEG AT` | 16-bit offset from the CODE class base | `2A00H` |
| `INTVECTOR(...)` | 16-bit offset from the CODE class base | `0x2A00` |
| `?PR?BOOTAPPID SEGMENT CODE AT (...)` | full 24-bit absolute address | `0xFF2A00` |
| record `DB` bytes | absolute value, emitted with the A251 `BYTE0`/`BYTE1`/`BYTE2` operators | `0xFF2A00` (byte order unapproved) |

`CodeBaseAddress` is not a fourth spelling: it was measured inert (three
read-only scratch builds, no `CLASSES` entry in the generated `.lnp`; the
archived BootApp `.lnp` likewise has no `CODE` class entry and the map base is
`FF0000H`, not the project's `0xFF1000`), so it must not be used to place the
origin and a build that changes only that field moves nothing.

The record stores the absolute value, and its field width must be wide enough
for it; writing the offset into the record, or comparing the record against the
offset instead of against `ESCUPDATE_APP_ORIGIN`, is a silent defect that the
host validator and G7's paired check must reject. The value is not computed at
run time, not taken from the current link address, and not patched by the
loader or the host after linking. The host validator reads the literal bytes at
the fixed absolute address and requires them to equal its own `APP_ORIGIN`; the
loader reads the same literal from flash and requires it to equal its compiled
`ESCUPDATE_APP_ORIGIN`. A build where the record is not at the map-proven
address, or whose literal differs from `APP_ORIGIN`, fails the map placement
check or the host validator rather than producing an installable image.

**Linker/validator enforcement.** The record's address is proved by the C251
map, not assumed from a directive. `START251.A51`'s existing `CSEG AT 1000H`
is measured to place `?CO?START251?4` at `FF1000H`–`FF1002H` with `OFFS..`
relocation against the `FF0000H` CODE base. The supported placement form for
the record — measured in read-only, no-flash scratch builds with the same
C251 V5.60 toolchain, not implemented in any project source in this tree —
is a **second named absolute segment** in `START251.A51`, declared **after**
the `CSEG AT 1000H` + `LJMP STARTUP1` reset pair so that the reset section
keeps its measured `?CO?START251?4` symbol:

```text
?PR?BOOTAPPID   SEGMENT   CODE  AT (APP_ORIGIN_REC + IDENTITY_OFFSET)
                RSEG      ?PR?BOOTAPPID
                DB        ...   ; record bytes; origin via BYTE0/BYTE1/BYTE2
```

`SEGMENT CODE AT` takes the full 24-bit absolute address, so the record does
not need the `APP_ORIGIN - 0xFF0000` arithmetic that `CSEG AT` and `INTVECTOR`
need; `APP_ORIGIN_REC` is the assembler-side symbol for the same shared origin
(name provisional, value unapproved). `verify_boot_profiles.py` must gain the
`BH-09` gate (G9), which asserts from the linked map and HEX that: the section
name is exactly `?PR?BOOTAPPID`; it starts at exactly
`APP_ORIGIN + IDENTITY_OFFSET`; its length is exactly `record_size`; its map
row carries `BYTE AT..` in memory class `CODE` (byte-aligned, absolute
placement); the reset section is
still `APP_ORIGIN`–`APP_ORIGIN + 2` with `OFFS..`; the link output carries no
`WARNING L30` and the map carries no `*** OVERLAP ***` row, so the map/HEX is
clean rather than merely complete; the marker lies wholly outside the reserved
vector window (G5) and ends below `0xFFF600`; and every record byte is an
explicit HEX
record, not a hole. The negative test must move the segment, change its length,
drop it, move `APP_ORIGIN` without moving it, and overlap it with the reset
pair or the vector window, observing FAIL before restoring PASS. An overlap
case is a **warning-only** link (`RESERVE` does not refuse it), so `BH-09` has
to detect `L30`/`*** OVERLAP ***` itself; a clean exit code proves nothing.
On the host, `validate_bootapp_hex()` must require every record byte to be
explicitly present at `APP_ORIGIN + IDENTITY_OFFSET`, decode it, and require
`origin == APP_ORIGIN`, a supported encoding version, the expected image ABI
and a valid record check. An image too short to contain the record, or with a
hole at the record address, is rejected. The existing reset-LJMP rule stays,
but only as a container sanity check; it is not the identity test.

**Transaction order — the erase cannot be the check point.** The current
ERASE_APP message carries only `image_length` and `image_crc32`, and
`escupdate_maint_accept_erase()` (`firmware/Src/escupdate_maint.c`) calls
`gate->ops.erase_app(context, image_length, image_crc32)` before
`escupdate_session_mark_erased()`; DATA is only accepted after the erase has
completed. The record arrives with the image bytes, so it cannot be read
before the app window has been erased. A record check at commit would
therefore reject an old-origin image only after destroying the running app,
which is not fail-closed for the update path.

G6 therefore requires a protocol-breaking pre-erase declaration: ERASE_APP
also carries the target origin and image ABI, and the manifest records both.
The loader checks three things together **before the first durable operation**
— before the manifest-page invalidation/erase, before any application
`erase_page`, and before any other callback that changes flash:

1. the declared target origin equals the loader's compiled
   `ESCUPDATE_APP_ORIGIN`;
2. the declared image ABI equals the loader's compiled `ESCUPDATE_IMAGE_ABI`;
3. `image_length >= IDENTITY_OFFSET + record_size`.

The third check is not optional. ERASE already carries `image_length`, so a
short image that declares the correct origin/image ABI would otherwise be
erased and then rejected by the commit readback: destructive for a request
that could never succeed. With all three checked up front, a mismatch or a
short image leaves the current manifest and the running app untouched — the
loader returns the failure and calls no durable callback at all. Only an ERASE
that passes all three may reach `erase_app`.

**The check must run before the session accepts the ERASE, not just before the
callback.** `escupdate_session_accept()` (`firmware/Src/escupdate_protocol.c`)
is the call that moves the session from `ACTIVE` to `ERASING`, and ERASE is
accepted only in `ACTIVE`; it reads `msg->length` into `session.image_length`
and returns `ESCUPDATE_OK` before `escupdate_maint_accept_erase()` ever reaches
`erase_app`. So a declaration check placed between the two — the natural
reading of "before the durable callback" — would refuse **after** the state
change: the session would already be `ERASING`, a retransmitted ERASE would be
rejected with `ESCUPDATE_ERR_STATE`, and "resend ERASE" would not work. The
check therefore reads the declaration and `length` from the message and runs
**before** `escupdate_session_accept()`, so a refusal performs no state change
and no durable callback. On refusal the caller receives a failure result and
the ESC does not replay or retry the request on its own; the flight controller
resends with a matching declaration, and is free to treat the refusal as fatal
and run its own fail-closed recovery (lock, re-`ENTER`, or no update at all)
without needing anything from the ESC.

That comparison cannot live only in `bootloader_iap.c`. It must happen in the
ESC semantic/update path that admits ERASE and invokes the durable callback —
`escupdate_maint_accept_erase()` in `firmware/Src/escupdate_maint.c`, or the
adapter boundary that fills `escupdate_message_t` in
`firmware/Src/escupdate_maint_adapter.c` — while `bootloader_iap.c` re-checks
the manifest/record fields at commit and every boot. The declaration never
reaches the Bootloader layer unless the semantic layer forwards it.

The fields have to travel the whole way, and every hop is a real change:

| Hop | Current shape | G6 shape |
|---|---|---|
| Wire payload | `escbus_maint_erase_t { token, image_length, image_crc32 }`, decoded by `escbus_maint_decode_erase()` (`firmware/Inc/escbus.h`, `firmware/Src/escbus.c`) | adds the target origin and image ABI, and the payload length changes |
| Semantic message | `escupdate_message_t` (`firmware/Inc/escupdate_protocol.h`) carries ERASE as `length = image_length`, `offset = image_crc32` and nothing else | adds the same two values; `escupdate_session_t` retains them for the later hops |
| Gate comparison | `escupdate_maint_accept_erase()` calls `escupdate_session_accept()` first (which moves `ACTIVE` → `ERASING`), then passes `gate->session.image_length`/`image_crc32` straight to the callback | compares the message's declared origin, image ABI and the length floor **before** `escupdate_session_accept()`, so a refusal changes no session state and calls no callback |
| Durable callback | `escupdate_maint_erase_fn(void *context, uint16_t image_length, uint32_t image_crc32)` (`firmware/Inc/escupdate_maint.h`) | must carry the declared target origin and image ABI as well; the exact parameter order/types are unapproved, but an API without the two values cannot satisfy G6 |
| Adapter | `escupdate_maint_adapter.c` copies `erase.image_length`/`erase.image_crc32` into the message | also copies the two new payload fields |
| Host transaction | `tools/escupdate/loader_transaction.c` builds the pending record in the erase callback and the committed record in `commit_manifest` from `magic`, `abi = ESCUPDATE_MANIFEST_ABI`, length, CRC and generation | both builders also write the target origin and image ABI the request declared |
| Manifest record | `escupdate_manifest_t { magic, abi, image_length, crc32, generation }`, `ESCUPDATE_MANIFEST_LEN = 16`, `ESCUPDATE_MANIFEST_ABI = 1`, `escupdate_manifest_encode_pending()`/`encode_committed()`/`decode()`, commit field at `BOOTLOADER_IAP_COMMIT_OFFSET = 14` (`firmware/Bootloader/Inc/bootloader_iap.h`) and at `ESCUPDATE_MANIFEST_LEN - 2` (`tools/escupdate/iap_model.c`) | adds target origin and image ABI fields and a new length; the new length/layout takes a **new manifest-format version** (value unapproved) and every decoder refuses the versions it does not implement, legacy `1` included; one commit offset is defined once and used by the header, the product encode/decode and the host model (`BOOTLOADER_IAP_COMMIT_OFFSET`, `BOOTLOADER_IAP_COMMIT_BYTES`, `ESCUPDATE_MANIFEST_LEN`) |
| Bootloader | `bootloader_iap_manifest_commit()` compares the pending record with its own re-encode plus a CRC; `boot_window_decide()`/`bootloader_iap_boot_check()` decode it and compare a CRC | compares the manifest's origin/image ABI with the record and with its compiled values at commit and at every boot |

Until every hop exists, no part of G6 is implemented. `bootloader_iap.c` can
validate a manifest and an image record, but it never sees the pre-erase
declaration: the declaration check belongs to the ESC update path (adapter or
`escupdate_maint.c`) plus the IAP callback, not to the Bootloader files alone.

This changes the ERASE wire struct and decoder, the semantic message and
session, the gate, the callback signature, the protocol document in both
repositories, the vector generator, the flight-controller driver, and the
manifest length/decoder and the two ABI fields. It is protocol-breaking and is
**not approved** by this proposal. Without it, no update path may be enabled;
the only safe behaviour is to leave the current app in place, which still
requires the origin/image-ABI/length floor before erase.

Both halves are needed, and they answer different questions. The declaration
is the pre-erase gate: a wrong declared origin or image ABI is rejected before
the running app is destroyed. The record is the content check: it confirms the
actual bytes before commit and at every boot, so a truthful declaration
followed by a stale or short image payload still cannot boot.

**Durable verification at commit.** After the pre-erase declaration has been
accepted, the record is part of the image bytes and
`bootloader_iap_read_crc()` reads
`[ESCUPDATE_APP_ORIGIN, ESCUPDATE_APP_ORIGIN + image_length)`, so the record is
inside the CRC range because the floor was already checked before the erase.
The commit path re-checks the floor anyway, as defence in depth and because
`image_length` is carried by the manifest too. Before the commit marker is
programmed, `bootloader_iap_manifest_commit()` reads the record back from
flash (not from the sender's buffer), validates it against the loader's
compiled origin/image ABI, requires the manifest's recorded target origin and
image ABI to agree with the record, and only then accepts the CRC and commits.
The two failure classes after that point are not the same and the proposal does
not merge them. A failure **before the commit field is programmed** — a
pending-record read failure, a record or CRC mismatch, a failed length floor —
leaves the manifest pending: bytes `0..13` are never rewritten, the commit
field still holds `0xFFFF`, and the record still decodes as pending. A failure
**at or after the commit-field program, including a failed readback of it**,
leaves the durable state **unknown**, because the two marker bytes may already
be written even though the module reported an error. That case must not be
described as leaving a pending or absent manifest, as a lock that survives a
reset, or as needing an erase to clean up: none of those follows from the
marker having possibly landed. What holds there is weaker and provable — the
failure is reported, no success ACK is sent, the session never enters its live
`RUN` state in that power cycle, and no automatic replay is attempted. A later
independent boot then applies the ordinary boot policy to whatever is in
flash: a durable marker whose manifest format, recorded origin/image ABI,
length floor, record content and whole-image CRC all verify may start the
image — that is a fully verified committed image, not a stale one — and
anything that does not verify keeps the loader in loader mode. The
loader never writes the record separately, so the install path cannot relabel
an old image.

The declaration is not durable content, and it is not meant to be: a host that
declares the new origin but sends old image bytes must still fail the flash
record check. In that lying-declaration case the erase has already happened —
the declaration was truthful about the target, the payload was not — so the
old app is gone, but the commit is refused, no stale image boots, and the
loader stays in loader mode for a correct retry. This split is deliberate: the
pre-erase declaration is the normal-path rejection, the record is the content
check, and neither replaces the other.

**Every boot.** `boot_window_decide()` and `bootloader_iap_boot_check()` must
decode the manifest, require its recorded target origin and image ABI to equal
the loader's compiled values, require `image_length` to cover the record, read
and validate the record at the fixed address, and then verify the CRC over the
whole image before returning BOOT_APP. A read failure, a record mismatch or a
CRC mismatch each keep the loader in loader mode. This is what stops a
manifest committed by a different loader — or an image whose bytes were
replaced after the commit — from starting a stale-origin image.

**What this proves, and what it does not.** It proves that the image declares
the loader's origin and image ABI at a fixed location, that the literal
declaration was built from the shared origin definition, and that the
whole-image CRC the loader recomputes from flash covers it. It does **not**
prove that every absolute operand in the image was relinked, and it is not a
signature: a deliberately forged pre-erase declaration, a rewritten record and
a recomputed CRC are not prevented. That is outside the threat model and would
require signed images, which this proposal does not add. What is protected is
the accidental stale build and the mismatched flight controller: a copied
old-origin image brings its old marker with it, is rejected before the erase
when its declaration is old, is rejected at commit when the declaration lies
about the payload, and is rejected at every boot. A malicious host is not the
case this design covers.

**Unapproved.** `IDENTITY_OFFSET`, record size, magic bytes, field widths and
endianness, record-check algorithm, the `ESCUPDATE_IMAGE_ABI` name and value,
the pre-erase wire encoding of origin/image ABI, the manifest encoding/length,
the manifest-format version number that length requires, the commit offset the
widened record uses, and the
final `APP_ORIGIN` are all unapproved. G8 must pin the record encoding with
host tests before it is used. No BootApp image contains the record, no loader
code reads one, and no protocol document carries the pre-erase field today:
this section specifies the required shape, not existing behaviour.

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
  whose ABI does not match. The **manifest-format** ABI identifies the storage
  contract, not the origin; the origin and the separate image ABI are the new
  fields (§2.4), which is why the image-identity-record gate (§2.4, §6 G6) is
  not a replacement for any ABI check.

### 3.3 Single-bank failure recovery

There is one flash bank and no shadow copy. The failure matrix that the layout
must satisfy:

| Failure | Result | Recovery |
|---|---|---|
| power loss during app erase/program | manifest pending (`FFFF`) or absent → loader stays in loader | resend the update; app never runs partially |
| app CRC mismatch at boot | loader stays in loader, one-shot decision latched | resend the update |
| torn manifest write | commit bytes not `5A A5` → decoder rejects | resend the update and re-commit |
| **wrong pre-erase origin/image-ABI declaration** (G6) | the declaration and length check runs before `escupdate_session_accept()`, so no durable callback runs, the manifest page is not invalidated, the app window is not erased, and the session does not leave `ACTIVE`; the running app stays intact | the ESC sends no automatic replay; the FC resends ERASE with the declaration that matches the loader, which the unchanged `ACTIVE` session can accept. No lock/`ENTER` cycle and no repair is required by the ESC, though the FC may run its own fail-closed recovery instead |
| **truthful declaration, lying image payload** (wrong or short identity record, G6) | the app window **is** erased, the commit is refused at the record/CRC check **before the commit field is programmed**, so the marker stays `0xFFFF`, the manifest decodes as pending and the loader stays in loader mode | retry from ERASE with a correct image; the old app cannot be restored without the transport |
| **record/CRC failure before the commit field is programmed** (G6) | pending manifest (commit field still `0xFFFF`), loader mode | retry from ERASE with a correct image; the marker is only programmed once the record and CRC pass |
| **commit field programmed, then program/readback failure** (G6) | durable state **unknown**: the marker may or may not be live; no success ACK is sent and the session does not reach live `RUN` in that power cycle | no automatic replay and no erase added by this proposal; if a later independent boot finds a marker that verifies completely, ordinary boot policy may start that image, otherwise the loader stays in loader mode |
| **committed record mismatch at boot** (G6) | loader stays in loader; the app is never started | resend the image or repair the manifest over the transport |
| loader erased or corrupted | reset enters garbage; no loader | **full-chip ISP only** (manual, no software path) — and that ISP path is itself **currently NO-GO** under the Task 1 settings gate (§3.6) |
| manifest page erased by a bug | no valid manifest → loader stays in loader mode | re-commit an image over the transport; no ISP step is needed or admissible for this row |
| settings protected tail damaged | app config lost, motor behaviour undefined | out of scope for the loader; this region is never written by loader, BootApp or manifest code, and ISP is not an admissible repair while the Task 1 gate is NO-GO (§3.6) |

Only the loader-corruption row is ISP-only, and that ISP path is currently
NO-GO. Every other row is recovered over the transport. That asymmetry is why
§6's static proof (G4) covers the regions that have **no** software path: the
loader window `[0xFF0000, APP_ORIGIN)` and the protected tail
`[0xFFF800, 0x1000000)`. The manifest page `[0xFFF600, 0xFFF800)` is
**deliberately excluded** from that proof because the loader must write it; it
is ordinary loader-owned state and is recovered by re-committing over the
transport. The protected tail is never erased or programmed by any firmware
path, and the full-chip ISP erase is not an acceptable way to touch it while
it cannot be range-limited (§3.6).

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

`ESCUPDATE_APP_ORIGIN` / `ESCUPDATE_APP_LIMIT` / `ESCUPDATE_MAX_IMAGE_BYTES`
(and G6's `ESCUPDATE_IMAGE_ABI`) are a two-repository contract, and
`tools/escbus/check_sync.py` does **not** cover it. That script compares the two
copies of `docs/ESC_BUS_PROTOCOL.md`, the two copies of
`tools/escbus/gen_vectors.py` and the frames quoted in the document. It never
reads `firmware/Inc/escupdate_protocol.h` or any flight-controller constant, so
its PASS says nothing about `APP_ORIGIN`, the image ABI or
`ESCUPDATE_MAX_IMAGE_BYTES`.

The flight-controller side is a separate hardcoded number. In
`libraries/AP_ESCBase/ESCBase_UpdateSession.h`,
`UPDATE_MAX_IMAGE_LENGTH = 0xE600` is written out with the comment
`// ESCUPDATE_MAX_IMAGE_BYTES`; nothing derives it and nothing compares it with
the ESC header. That file exists in flight-controller commit `fce1a2585c`, which
is **not** the branch checked out for this proposal (`feat/mt9v034-capture`),
so its current value is an unverified input that must be re-read before any
change. `tools/escupdate/run_host_tests.py` compares the ESC header against the
ESC Python constants only and cannot see that copy.

`UPDATE_MAX_IMAGE_LENGTH` alone is **not enough** under G6. It is a capacity,
not an identity: two different origins with the same window size would share
it, and it carries no image ABI, so the FC could not fill the ERASE declaration
the loader needs. The FC must know the desired target origin and image ABI from
a mirrored compile-time constant or from an explicit reviewed source — the
proposal expects `ESCUPDATE_APP_ORIGIN` and `ESCUPDATE_IMAGE_ABI` mirrored in
the same header as `UPDATE_MAX_IMAGE_LENGTH`, with the ESC's own range checks
still authoritative. The FC must not infer them from the maximum length, from
an image file it happens to hold, or from a hardcoded address in its serial
tooling. **These two fields do not exist on the expected FC branch today**, and
they are not added by this proposal; they are part of the implementation change
set (§5) and must not be assumed present when the protocol work starts.

The FC source path is `<fc>/libraries/AP_ESCBase/ESCBase_UpdateSession.h`; the
FC serial-tool build check is `<fc>/tools/escbus/test_fc.py`, which compiles
the production codec plus `libraries/AP_ESCBase/tests/test_update_session.cpp` and
`test_update_transfer.cpp`. That script has no origin/image-ABI assertion
today, so it must gain one (compile-time `static_assert` or an explicit check
against the values it sends) in the same change; a passing build there without
it proves nothing about the declaration the FC emits.

A new, explicit paired check is therefore part of the change set (§5), not an
existing guarantee:

```text
tools/escupdate/check_layout_constants.py   (to be written)
  firmware/Inc/escupdate_protocol.h                   APP_ORIGIN / LIMIT / MAX / IMAGE_ABI
  firmware/DirectApp/tools/image_manifest.py          APP_ORIGIN / APP_LIMIT
  firmware/BootApp/AI8051U_BootApp.uvproj             INTVECTOR / ReserveString
  firmware/BootApp/START251.A51                       CSEG AT /
                                                      ?PR?BOOTAPPID SEGMENT CODE AT
  firmware/Bootloader/AI8051U_Bootloader.uvproj       ReserveString
  <fc>/libraries/AP_ESCBase/ESCBase_UpdateSession.h   UPDATE_MAX_IMAGE_LENGTH /
                                                      UPDATE_APP_ORIGIN /
                                                      UPDATE_IMAGE_ABI
```

It must fail closed on a missing file, a missing constant and any disagreement
(including a missing `IMAGE_ABI`/`UPDATE_IMAGE_ABI` on either side), follow the
`check_sync.py` shape (including `--other <fc-repo>`), and get the same
negative verification as every other gate (inject a wrong value → FAIL →
restore → PASS). The paired comparison must be against the **absolute**
origin; the `INTVECTOR` and `CSEG AT` operands are offsets and are checked
separately against `APP_ORIGIN - 0xFF0000`, not against `APP_ORIGIN`, and the
`?PR?BOOTAPPID SEGMENT CODE AT` operand is checked against the absolute
`APP_ORIGIN + IDENTITY_OFFSET`. `CodeBaseAddress` is not compared as an origin
control: it was measured inert (§2.2), so a check that passes because the
project field happens to agree proves nothing about the link.

The FC side must not learn the new origin by guessing: it either receives it in
the ESC HELLO/INFO reply or reads it from the mirrored constant, and the ESC's
own range checks are authoritative. Under G6 it must also send the target
origin and image ABI in ERASE_APP, because the loader cannot validate an image
record that has not been written yet. An image composed for the old origin is
**not** refused by the manifest today — its length and CRC are both valid — so
the refusal has to come from the pre-erase declaration check (origin, image ABI
and length floor) and from the image-identity-record check (§2.4, §6 G6) once
they exist. No part of this proposal may be read as claiming either check is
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

Listed so the scope is reviewable, not as an implementation plan. Rows marked
**(protocol)** are the protocol-breaking pre-erase declaration G6 requires;
none of them is approved by this document.

| File | Change |
|---|---|
| `firmware/Inc/escupdate_protocol.h` | `ESCUPDATE_APP_ORIGIN` and `ESCUPDATE_MAX_IMAGE_BYTES`; `ESCUPDATE_IMAGE_ABI` (proposal name, separate from the manifest-format ABI); a **new `ESCUPDATE_MANIFEST_ABI` value** for the new record length/layout (the current `1` identifies only the 16-byte layout) and the one commit offset the header, product and host model share; identity-record offset/size constants; ERASE target origin/image-ABI fields in `escupdate_message_t`/`escupdate_session_t`; `escupdate_manifest_t` target origin/image-ABI fields and the resulting `ESCUPDATE_MANIFEST_LEN` change. Exact names, values and encodings unapproved |
| `firmware/Inc/escbus.h`, `firmware/Src/escbus.c` **(protocol)** | ERASE payload struct (`escbus_maint_erase_t`), decoder (`escbus_maint_decode_erase()`) and encoder: target origin + image ABI |
| `tools/escbus/gen_vectors.py` and the generated frame vectors **(protocol)** | ERASE vector with target origin and image ABI; `check_sync.py` must stay PASS with the FC copy |
| `firmware/Src/escupdate_protocol.c` **(protocol)** | ERASE accepts and retains target origin and image ABI; manifest encode/decode carries them under the new manifest-format version, and `escupdate_manifest_decode()` refuses any version it does not implement (legacy `1` included) instead of decoding it as the new layout |
| `firmware/Inc/escupdate_maint.h` **(protocol)** | `escupdate_maint_erase_fn` gains the declared target origin and image ABI, so the durable callback carries what the pre-erase check admitted; exact parameter order/types unapproved |
| `firmware/Src/escupdate_maint.c`, `firmware/Src/escupdate_maint_adapter.c` **(protocol)** | `escupdate_maint_accept_erase()` compares the declared origin and image ABI and the `IDENTITY_OFFSET + record_size` length floor **before `escupdate_session_accept()`** (which is what moves `ACTIVE` → `ERASING`), so a refusal neither changes session state nor calls a durable callback, and a corrected ERASE can still be accepted; the adapter decodes and forwards the two new ERASE payload fields into `escupdate_message_t` |
| `firmware/Bootloader/AI8051U_Bootloader.uvproj` | `ReserveString` start |
| `firmware/BootApp/AI8051U_BootApp.uvproj` | `INTVECTOR(APP_ORIGIN - 0xFF0000)` and `ReserveString`. `ReserveString` is a declaration, not a guard: L251 only warns (`*** WARNING L30` / `*** OVERLAP ***`) and still links, so the origin is enforced by the clean map/HEX in G9, not by the reserve. `CodeBaseAddress` is not a relocation control (§2.2); if the field is retained it must agree with the map-proved CODE base and must never be the only place the origin appears |
| `firmware/BootApp/START251.A51` | `CSEG AT 1000H` → `CSEG AT <origin offset>H` (the reset `LJMP` comes from this segment, not from `INTVECTOR`), plus the `?PR?BOOTAPPID SEGMENT CODE AT (APP_ORIGIN_REC + IDENTITY_OFFSET)` / `RSEG` / `DB` record segment declared **after** the reset pair (§2.4, G9) |
| `firmware/Bootloader/Src/` new trampoline source | fixed-slot `LJMP` table at `0xFF0003+8n` whose operand is `APP_ORIGIN + 3 + 8n - 0xFF0000` (decoding to `APP_ORIGIN + 3 + 8n`, not to `APP_ORIGIN` and not to the `INTVECTOR` base offset `APP_ORIGIN - 0xFF0000`); counted in the merged map, including the repacking of the code now linked at the window base |
| `firmware/Bootloader/Src/bootloader_iap.c` | manifest target origin/image-ABI comparison and the identity record read back from flash before the commit marker is programmed: require the length floor, validate magic/version/origin/image ABI/check and match the manifest's recorded target origin/image ABI (§2.4, §6 G6) — new code, not a constant. The pre-erase declaration check itself is in the ESC path above, not here |
| `firmware/Bootloader/Src/boot_window.c` | recorded target origin/image-ABI check plus the same record validation in `boot_window_decide()` on every boot, in addition to the manifest CRC (§2.4, §6 G6) — new code |
| `firmware/Bootloader/Inc/bootloader_iap.h` | `BOOTLOADER_IAP_COMMIT_OFFSET`/`BOOTLOADER_IAP_COMMIT_BYTES` and the manifest-length constants: the commit offset moves with the widened record and must be defined once, used by the invalidation readback, the commit program and the boot decode | it currently hardcodes `14`/`2` for the 16-byte record; left alone it writes and reads the marker at an offset the new layout does not use |
| `tools/escupdate/iap_model.c` | the host flash model's manifest sizes and its commit position (`ESCUPDATE_MANIFEST_LEN - 2`) must use the same single commit offset as the header, so the model proves the product's marker location rather than a second spelling of it | the model lives in a different expression from the product; at the current length they agree, and a widened record silently makes them disagree |
| `tools/escupdate/loader_transaction.h`, `tools/escupdate/loader_transaction.c` | the host transaction's pending and committed manifest builders and its `erase_app` callback must carry the declared target origin and image ABI (§2.4), emit the new manifest-format version, and refuse a declaration mismatch before any model change; the callback returns FAILED without touching the model when the declaration does not match |
| `firmware/DirectApp/tools/image_manifest.py` | `APP_ORIGIN` derivation, the region table in the docstring, and validation of the literal identity record at the fixed address; its reset-vector rule stays a host-only container check |
| `firmware/Bootloader/tools/verify_boot_profiles.py`, `test_verify_boot_profiles.py` | the hardcoded origin/vector-base/reset-section values behind `BC-01`, `BH-05`, `BP-*`; the new `BH-09` gate for the `?PR?BOOTAPPID` section at `APP_ORIGIN + IDENTITY_OFFSET`, including its `WARNING L30` / `*** OVERLAP ***` and missing-section detection, with the negative map/HEX tests of G8/G9; the capacity verdict flips from REFUSED to a measured fit only under G1 |
| `firmware/Bootloader/tools/verify_bootloader_validation.py` | the asserted reset section (`0x1000`) and the quoted images it checks |
| `firmware/Bootloader/LOADER_WINDOW_CAPACITY.md` | superseded by a merged measurement, not deleted |
| `tools/escupdate/run_host_tests.py` | the macro/Python layout pair and the identity-record constants; pre-erase refusal, record, commit and boot cases; only its expected values, if the assertion shape already reads the constants |
| `tools/escupdate/test_escupdate_protocol.c`, `test_escupdate_maint.c`, `test_escupdate_maint_adapter.c`, `test_bootloader_iap.c`, `test_escupdate_boot_window.c`, `test_loader_transaction.c` | new host cases for the ERASE fields, the pre-erase refusal (wrong origin, wrong image ABI, short `image_length`), the record/commit/boot validation and the truthful-declaration-with-lying-payload case; the runner compiles the product sources themselves, so these are the files that ship |
| `tools/escupdate/check_layout_constants.py` (new) | paired ESC/FC constant check (§3.5): header, `image_manifest.py`, both `.uvproj`, `START251.A51`, `ESCUPDATE_IMAGE_ABI`, the identity-record offset/size, the manifest's target origin/image ABI, and FC `UPDATE_MAX_IMAGE_LENGTH`/`UPDATE_APP_ORIGIN`/`UPDATE_IMAGE_ABI` |
| `<fc>/libraries/AP_ESCBase/ESCBase_UpdateSession.h` **(protocol)** | `UPDATE_MAX_IMAGE_LENGTH` (hardcoded, currently `0xE600` in commit `fce1a2585c`) plus `UPDATE_APP_ORIGIN` and `UPDATE_IMAGE_ABI`, and the ERASE target origin/image ABI it sends. These two fields do not exist on the expected FC branch yet |
| `<fc>/tools/escbus/test_fc.py` | FC serial-tool build check: assert the mirrored origin/image ABI the FC sends, beyond compiling the codec and the typed transfer session |
| `docs/ESC_BUS_PROTOCOL.md` + FC copy **(protocol)** | both copies change together and stay byte-identical; `check_sync.py --other <fc>` must PASS against the new ERASE/vector set. This is the protocol-breaking part of §2.4/G6 |
| `firmware/DirectApp/**` (except `tools/image_manifest.py`), `bench-variants/**`, `manifest.json`, `ref/` | **no change** |

The identity record needs no separate C source: it is emitted by
`START251.A51`'s `?PR?BOOTAPPID` absolute segment (§2.4, G9), proved by `BH-09`
and separately tested for its encoding. The mechanism is scratch-proven, but no
project source in this tree implements it yet, so this row is still a change
set item and not a description of the current build.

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
  The same validator carries the placement checks — the existing `BH-03`/
  `BH-05`/`BH-06` reset and vector assertions and the new `BH-09` record-section
  assertion (G9) — and the flip may not land while any of them is missing: a
  measured fit whose reset, vector and marker placement is unproved is not the
  layout G1 measured. Those checks move to the new origin in the same commit.
- **G4 — protected regions provably untouched.** Static proof that no loader,
  BootApp or manifest path can erase or program `[0xFFF800, 0x1000000)`, that no
  linked image reaches `0xFFF800`, and that `stcgal_flash.py`'s image bound and
  `SETTINGS_BASE` are unchanged. The loader window's own protection (no path
  programs `[0xFF0000, APP_ORIGIN)`) is the same gate.
- **G5 — vector/hand-off evidence.** The map shows the reset `LJMP` at
  `0xFF0000` and, for the app, at `APP_ORIGIN`; the loader contains a 3-byte
  `LJMP` at every implemented hardware slot `0xFF0003 + 8n` whose 16-bit
  operand targets the app's relocated entry `APP_ORIGIN + 3 + 8n - 0xFF0000`,
  so the decoded target is `APP_ORIGIN + 3 + 8n` and changes with `n`. That
  operand is **not** the `INTVECTOR(...)`/`CSEG AT` operand
  `APP_ORIGIN - 0xFF0000`, which is a base offset from the CODE class base and
  names the app's reset entry: using it at a slot would send every vector to
  the app reset instead of to its own entry, and the gate must decode each slot
  operand and compare it against `APP_ORIGIN + 3 + 8n`, not against
  `APP_ORIGIN` or against the base offset. The trampoline block is counted in
  the merged loader map and lies entirely below `APP_ORIGIN`.

  The current maps are the reason this is about displacement, not spare bytes.
  Neither links a `?PR?IV?` section, yet `AI8051U_Bootloader.map` starts
  ordinary code at `FF0003H` (`?PR?ESCUPDATE_SESSION_ACCEPT`) and
  `AI8051U_BootApp.map` starts it at `FF1003H`
  (`?PR?ESCUPDATE_MAINT_ADAPTER_HANDLE`). Inserting an R2 `LJMP` at each
  implemented slot therefore displaces and repacks source code that currently
  begins there; the merged map must show the trampoline segments and the
  repacked code, and the growth must include that displacement, not only
  `3 x implemented slots`. A missing repack (overlap) fails the gate.

  The vector window is fixed by the `INTVECTOR` offset, not by the handlers a
  profile happens to link: the reserved slots are
  `0xFF0000 + offset + 3 + 8n`. A profile that links no `?PR?IV?` section cannot
  be relied on to report a collision with a later absolute segment, so the
  placement rule must be **static**: the identity record at
  `APP_ORIGIN + IDENTITY_OFFSET` must lie entirely outside
  `[APP_ORIGIN + 3, APP_ORIGIN + 3 + 8 * (VECTOR_MAX + 1))`.

  `VECTOR_MAX` is a **compiler** limit, not a silicon one, and the two must not
  be conflated. C251 `INTERRUPT(n)` accepts indices `0..31`, so the `INTVECTOR`
  table can place at most 32 entries, and `firmware/Mcu/8051u/Src/stc8051u_it.c`
  states exactly that: the AI8051U also exposes vectors `32+` (P4INT = 41,
  `DMA_UR1T` = 50, `DMA_UR1R` = 51, the ones that file keeps masked) which
  cannot be encoded by C251 at all. The gate therefore establishes
  `VECTOR_MAX = 31` from the compiler's index range and the source's stated
  `0..31`, reserves `[APP_ORIGIN + 3, APP_ORIGIN + 3 + 8 * 32)`, and proves
  coverage for those 32 compiler indices only. It must not claim the part's
  full interrupt set, must not assume every silicon slot is reachable or
  supported, and must not assume that a vector the part exposes above 31 would
  arrive anywhere the trampolines could serve. If a real app ever needs one, a
  different transfer mechanism is required and this proposal does not provide
  it. `BH-09` fails closed if the reserved range cannot be established (G9).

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
     target origin and image ABI, and the manifest must record them. Before the
     first durable operation — the manifest-page invalidation/erase, any app
     `erase_page`, or any other flash-writing callback — the loader must check
     all three of: the declared origin equals its compiled
     `ESCUPDATE_APP_ORIGIN`; the declared image ABI equals its compiled
     `ESCUPDATE_IMAGE_ABI`; and
     `image_length >= IDENTITY_OFFSET + record_size`. On any mismatch or short
     image it refuses without invoking a durable callback, so the manifest and
     the running app stay untouched. The current order —
     `escupdate_maint_accept_erase()` in `firmware/Src/escupdate_maint.c` calls
     `erase_app`, then `mark_erased()` allows DATA — is why a commit-time check
     alone is not fail-closed: the old app would already be gone when the image
     record is first readable. The length floor belongs in this same check
     because ERASE already carries `image_length`; without it a short image with
     a correct origin/image ABI is erased and then rejected at commit.

     The check must also run **before `escupdate_session_accept()`**, not merely
     before `erase_app`. That call is what moves the session `ACTIVE` →
     `ERASING` (ERASE is accepted only in `ACTIVE`), so a check placed after it
     would refuse with the session already advanced: a second ERASE would then
     fail with `ESCUPDATE_ERR_STATE` and "resend ERASE" would be false. The
     check reads the declaration and `length` from the semantic message, so a
     refusal changes no session state and calls no callback; the ESC sends no
     automatic replay, and the FC may either resend into the still-`ACTIVE`
     session or run its own fail-closed recovery. This is a
     wire/manifest/protocol change across every hop listed in §2.4
     (`escbus_maint_erase_t`, `escupdate_message_t`,
     `escupdate_maint_erase_fn`, the adapter, the host transaction, the
     manifest and the Bootloader); without it no update path may be enabled.
  2. **Build/link and host validation.** Every BootApp carries the record at
     `APP_ORIGIN + IDENTITY_OFFSET`, with `origin` written as the **absolute**
     value from the same `APP_ORIGIN` definition that feeds the reset and
     vector operands; those operands (`CSEG AT` and `INTVECTOR(...)`) are
     **offsets** (`APP_ORIGIN - 0xFF0000`) and are not what the record stores,
     and `CodeBaseAddress` is not a placement control (§2.2). The C251 map must
     show the named record section at exactly that address and size, as
     `?PR?BOOTAPPID` with `BYTE AT..`, and `verify_boot_profiles.py` must
     assert it in `BH-09` with the same negative verification as G3 (§2.4, G9).
     The record section is declared after the reset pair so the reset symbol
     stays `?CO?START251?4`, and it must stay outside the vector window (G5).
     The host validator must require every record byte explicitly present at
     that absolute address, decode it, and require `origin == APP_ORIGIN`, the
     supported encoding version, the expected image ABI and a valid record
     check. An image too short to contain the record, a hole at the record
     address, or a mismatching field is rejected. `IDENTITY_OFFSET`, record
     size, encoding, image ABI and the final origin are fixed in the same
     change; none of them is approved here.
  3. **Durable commit.** The length floor was already enforced before the
     erase, and the commit path re-checks it. Before the commit marker is
     programmed, `bootloader_iap_manifest_commit()` reads the record back from
     flash (not from the sender's buffer), validates it against its compiled
     origin/image ABI, requires the manifest's recorded target origin and image
     ABI to agree with the record, and requires
     `image_length >= IDENTITY_OFFSET + record_size`. The full-image CRC is
     computed from flash over `[APP_ORIGIN, APP_ORIGIN + image_length)` and
     therefore covers the record. Failures before the commit field is
     programmed leave the manifest pending (bytes `0..13` are never rewritten,
     the marker stays `0xFFFF`). A failure at or after the commit-field program
     — an error return, or a failed readback of the two marker bytes — leaves
     the durable state **unknown**, so G6 does not claim a pending or absent
     manifest, a persistent lock or an added erase for it; it requires only
     that the failure is reported, that no success ACK is sent, that the
     session does not reach live `RUN` in that power cycle, and that no replay
     is automatic. A later independent boot applies the ordinary boot policy: a
     durable marker that passes the complete check may start that image, and
     anything else stays in loader mode. The loader never writes the record
     separately, so the install path cannot relabel an old image.
  4. **Every boot.** `boot_window_decide()` and
     `bootloader_iap_boot_check()` must decode the manifest, require its
     manifest-format version to be one the loader implements (a legacy `1`
     record and an unknown version are both refused, not reinterpreted),
     require its recorded target origin and image ABI to equal the loader's
     compiled values, require `image_length` to cover the record, validate the
     record at
     the fixed address, and then verify the full-image CRC before returning
     BOOT_APP. A record mismatch, a read failure or a CRC mismatch keeps the
     loader in loader mode, so a manifest committed by a different loader — or
     image bytes replaced after the commit — cannot start a stale-origin
     image.
  The host-only reset-target rule in `image_manifest.validate_bootapp_hex()`
  is **not** part of G6 and does not satisfy it — a host file check is not
  loader protection. Archived images and DirectApp must stay byte-identical
  under all of this (`verify_direct_app.py` = `0 failure(s)`, `manifest.json`
  unmodified, `ref/` untouched per `C-01`).
- **G7 — paired constants and protocol, two repositories.** `check_sync.py`
  compares the two copies of the protocol document and the vector generator;
  it does not read `ESCUPDATE_APP_ORIGIN`, `ESCUPDATE_APP_LIMIT`,
  `ESCUPDATE_MAX_IMAGE_BYTES` or `ESCUPDATE_IMAGE_ABI`, and
  `tools/escupdate/run_host_tests.py` compares only the ESC header against the
  ESC Python constants. The new `tools/escupdate/check_layout_constants.py`
  (§3.5, §5) must compare the ESC header, `image_manifest.py`, both `.uvproj`
  files, `START251.A51`, `ESCUPDATE_IMAGE_ABI`, the identity-record
  offset/size, the manifest's target origin/image ABI, and the
  flight-controller `UPDATE_MAX_IMAGE_LENGTH`, `UPDATE_APP_ORIGIN` and
  `UPDATE_IMAGE_ABI`; it must land in the same commit as the constants. The
  FC's maximum length alone is not enough: it identifies neither the origin nor
  the image ABI, so both are compared explicitly, against the **absolute**
  origin (the `INTVECTOR`/`CSEG AT` offsets are checked separately against
  `APP_ORIGIN - 0xFF0000`, and the `?PR?BOOTAPPID SEGMENT CODE AT` operand
  against the absolute `APP_ORIGIN + IDENTITY_OFFSET`). The FC fields do not
  exist on the expected branch
  yet; the check must fail closed until they do, not skip them. Because G6
  requires the ERASE origin/image-ABI field, the two copies of
  `docs/ESC_BUS_PROTOCOL.md` and `tools/escbus/gen_vectors.py` change together
  and `check_sync.py --other <fc>` must PASS on the new vectors; the current
  PASS is not evidence for the new field. The FC serial-tool build check
  (`<fc>/tools/escbus/test_fc.py`, which compiles the production codec and the
  typed transfer session) must assert the mirrored origin/image ABI it sends.
  The paired check gets the same negative verification as G3.
- **G8 — host tests, no hardware.** New arithmetic/range host tests for the new
  origin, including the "image shorter than window" and "request straddles
  `0xFFF600`" cases, plus the G6 cases. Pre-erase: ERASE with wrong origin,
  wrong image ABI or a missing field is refused before any durable callback —
  neither the manifest-invalidation nor the erase callback is invoked, the
  model/current app is byte-identical afterwards, and the session state is
  unchanged (still `ACTIVE`, because the check runs before
  `escupdate_session_accept()`); ERASE with the correct
  declaration is the only one that reaches them, and a second, corrected ERASE
  is accepted without a lock/`ENTER` cycle. The refusal path sends nothing on
  its own — no automatic replay — and the case must also assert that the
  session did not advance to `ERASING`, since a check placed after
  `escupdate_session_accept()` would pass the callback assertions and still
  break the retry. **Pre-erase short length:** ERASE with the correct origin
  and image ABI but
  `image_length < IDENTITY_OFFSET + record_size` is refused with the same
  no-callback, state-unchanged, app-intact result — it must not be erased first
  and rejected at commit. Record (truthful declaration, lying payload): record
  absent or a `0xFF` hole at the fixed address; bad magic; bad encoding
  version; literal
  `origin` below/above `APP_ORIGIN`, including the measured old origin
  `0xFF1000`; the offset `0x1000` written where the absolute address belongs;
  wrong image ABI; failed record check; read error at the record; and a valid
  record at exactly the minimum image length. A manifest whose `image_length`
  is below the floor is also refused at commit, because the commit path
  re-checks it. In every one of these the commit is refused **before the commit
  field is programmed**, so the app is already erased, the marker is still
  `0xFFFF`, the manifest decodes as pending and the loader remains in loader
  mode for a retry. **Manifest format:** a record in the new length/layout
  carrying the legacy `ESCUPDATE_MANIFEST_ABI == 1`, a legacy 16-byte record
  offered to the new decoder, and an unknown version each decode as a manifest
  error rather than being accepted or reinterpreted; encode/decode and the
  commit field use the one offset the header and host model share, so a record
  whose marker sits at a different offset is refused. Commit: a failed commit
  write and a failed commit readback are two different cases and the tests must
  say so — the first leaves a marker the module could not write, the second
  leaves a marker it could not confirm, and neither may be asserted to leave
  "no committed record". For both, the test asserts the reported failure, no
  success ACK, no live `RUN` and no automatic replay, and — separately — that a
  later independent boot either starts the image (only when every check
  passes) or stays in loader mode. The stale-`LJMP` image from §1.2 (target in
  range, old record origin) must be rejected at
  commit even when the wire/manifest declaration claims the new origin. A
  record byte altered after the CRC is computed must fail the full-image CRC.
  Boot: recorded target origin/image ABI mismatch, record origin/image-ABI
  mismatch, record read failure and CRC mismatch each keep the loader in loader
  mode. The existing reset-opcode/target tests stay as host-validator container
  tests; they are not G6 identity tests. No ISP, no port, no motor; `--run` is
  never passed.

  **Marker link proof (G9/`BH-09`), map and HEX fixtures, no build.** A correct
  fixture passes; each of the following fails and restoring the fixture returns
  PASS: the `?PR?BOOTAPPID` section moved off
  `APP_ORIGIN + IDENTITY_OFFSET`; a record length different from
  `record_size`; a map row without `BYTE AT..` or in the wrong memory class;
  the section overlapping the reset pair; the section inside the vector
  window; the section ending at or above `0xFFF600`; the section absent from
  the map and HEX for any cause (the fixture may omit it directly — no drop
  mechanism is assumed, since the scratch link kept an unreferenced absolute
  segment and `REMOVEUNUSED` was not measured to remove it); a missing explicit
  HEX record for a marker byte; a map or link output that only carries
  `WARNING L30` / `*** OVERLAP ***` instead of failing; and
  `APP_ORIGIN` changed with the segment left where it was — the stale-constant
  shape this gate exists for. The same cases cover `BH-03`/`BH-05`/`BH-06`
  against the new origin, because a map that still proves the old reset or
  vector address must not pass next to a moved marker.
- **G9 — identity-record link proof (`BH-09`).** The record's placement is
  proved from a real linked map and HEX, never assumed from directive syntax.
  The supported form — measured in read-only, no-flash scratch builds with
  the same C251 V5.60 toolchain, not implemented in any project source in
  this tree — is a second named absolute segment in `START251.A51`, declared
  after the `CSEG AT 1000H` + `LJMP STARTUP1` reset pair so the reset section
  keeps its `?CO?START251?4` symbol:

  ```text
  ?PR?BOOTAPPID   SEGMENT   CODE  AT (APP_ORIGIN_REC + IDENTITY_OFFSET)
                  RSEG      ?PR?BOOTAPPID
                  DB        ...   ; record bytes; origin via BYTE0/BYTE1/BYTE2
  ```

  `SEGMENT CODE AT` takes the full 24-bit absolute address, while `CSEG AT`
  and `INTVECTOR` take 16-bit offsets from the actual CODE class base
  (`0xFF0000` in both linked maps here): the same `APP_ORIGIN = 0xFF2A00` is
  `2A00H`/`0x2A00` for the reset and vector operands but `0xFF2A00` here.
  `CodeBaseAddress` was measured inert (§2.2) and is not evidence for any
  of it.

  `verify_boot_profiles.py` must gain `BH-09`, which fails closed unless the
  map shows all of: `?PR?BOOTAPPID` starting at exactly
  `APP_ORIGIN + IDENTITY_OFFSET`; length exactly `record_size`; the map row
  carrying `BYTE AT..` in memory class `CODE`; `?CO?START251?4` still at
  `APP_ORIGIN`–`APP_ORIGIN + 2` with `OFFS..`; no `WARNING L30` in the link
  output and no `*** OVERLAP ***` row in the map; the marker wholly outside the
  vector window (G5) and ending below `0xFFF600`; and the HEX carrying an
  explicit record for every marker byte.
  `RESERVE` only warns: L251 completes a link that overlaps a reserved range
  with `*** WARNING L30: MEMORY SPACE OVERLAP`, so the gate must read the map
  and the warning output and may not treat a zero exit status as "no overlap".
  A missing marker section is the failure to detect, not the proof: an
  unreferenced absolute segment **may** be dropped, but the scratch link kept
  `?PR?BOOTAPPID`, so no drop mechanism is assumed. `BH-09` must FAIL whenever
  the section is absent for any cause — removal, rename, and the map/HEX
  fixture's own synthetic omission alike — instead of treating a shorter map as
  a pass. `BH-09` joins the same
  negative-verification practice as G3, with the cases listed under G8, and
  the map assertion must read the real `?PR?BOOTAPPID` row rather than infer
  placement from the reset or vector rows.

  The scratch evidence is a local no-flash measurement of the toolchain, not a
  product build: no marker build, map, HEX or image exists in this tree, and
  the record encoding, offset, size, image ABI and final origin stay
  unapproved. A passing `BH-09` will prove placement only — that the section
  named in the map is at the computed address with the right length — not the
  record's content, which the host validator and G8 cover.

G5's bench item and the Task 1 settings gate are the two things this proposal
deliberately leaves open: it cannot be completed, only reviewed.

## 7. What this proposal does not claim

- Not approved, not implemented, not scheduled. No constant, project file,
  protocol document, protocol header or source file was changed for it.
- No merged loader exists; no functional loader map exists; no deployable or
  installable image exists; nothing here may be flashed.
- No claim that an old-origin image is refused today. It is not: the ERASE wire
  carries no origin or image ABI, nothing checks an identity length floor, and
  the loader checks only the pending record and a CRC (§1.2). G6 is the missing
  work, not an existing property.
- No claim that the identity record can be checked before the erase, or that
  the wire/manifest declaration binds the payload. The record arrives with the
  image bytes, so it cannot gate the erase; the declaration is not durable
  content. G6 needs both, and the pre-erase gate also needs the
  `IDENTITY_OFFSET + record_size` length floor, which ERASE's `image_length`
  makes available. None of it is approved or implemented here.
- No claim that this design stops a malicious host. A deliberately forged
  pre-erase declaration combined with a rewritten record and a recomputed CRC
  is not prevented without signed images, which this proposal does not add.
  What it protects is the accidental stale build and the mismatched flight
  controller (§2.4).
- No claim that the record proves every absolute operand was relinked. It
  proves a build-time declaration covered by CRC, not a signature. It closes
  the accidental or silently moved old-origin image only (§2.4).
- No claim that the identity record can be placed by project settings.
  `CodeBaseAddress` was measured inert (three read-only scratch builds; the
  archived `.lnp` carries no `CODE` class entry), the absolute placement comes
  from a named `SEGMENT CODE AT` in `START251.A51`, and no project source in
  this tree implements it. The scratch evidence is a local toolchain
  measurement, not a product build (§2.2, §2.4, G9).
- No marker build, map, HEX or image exists in this tree, and neither `BH-09`
  nor `tools/escupdate/check_layout_constants.py` exists yet. A scratch build
  proves what the toolchain did in a scratch copy, not what this project
  links.
- No exact `IDENTITY_OFFSET`, record size, magic, encoding,
  `ESCUPDATE_IMAGE_ABI` name/value, manifest origin/image-ABI encoding,
  pre-erase wire encoding, new manifest-format version, widened commit offset
  or final `ESCUPDATE_APP_ORIGIN` is approved.
  `ESCUPDATE_MANIFEST_ABI` stays a manifest-format version — it is the thing
  that must change with the record length/layout, not a number this proposal
  picks. No BootApp image
  contains a record and no loader code reads one.
- No claim that a reserved range prevents a bad link. L251 `RESERVE` only warns
  (`*** WARNING L30: MEMORY SPACE OVERLAP`, `*** OVERLAP ***` in the map) and
  links anyway, so a BootApp below its own origin is producible; G9's clean
  map/HEX is the guard (§2.2). No claim either that `REMOVEUNUSED` necessarily
  drops an absolute `AT` segment — the scratch link kept it, so `BH-09` treats
  an absent section as a failure instead of relying on a removal mechanism.
- No claim about the durable state after a commit-field program attempt fails.
  The marker may be written even when the module reports a readback failure, so
  the proposal claims only no success ACK, no live `RUN` in that power cycle and
  no automatic replay — not a pending/absent manifest, not a persistent lock,
  and not that an erase follows (§2.4, §3.3, G6, G8).
- No claim that the trampoline table covers the part's whole interrupt set.
  It covers the 32 C251 `INTERRUPT(n)` indices `0..31`; the AI8051U vectors
  above 31 cannot be encoded by C251 and are not served (G5).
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
without gates G1–G9 being satisfied is the failure this document is meant to
make visible. `BH-09` (G9) and `tools/escupdate/check_layout_constants.py` (G7)
do not exist yet; until they do, `verify_boot_profiles.py` still reports 39
checks and nothing checks the marker placement or the flight-controller
constant. The G6 protocol change, when implemented, must additionally keep
`check_sync.py --other <fc>` PASS after both protocol copies and the vector
generator are updated; this increment changes none of those files.

`BC-01`..`BC-08` must still report the 4 KiB REFUSED verdict with the same
numbers, because nothing in this proposal moved a constant. If a future
increment makes them report anything else without gates G1–G9 being satisfied,
that is the failure this document is meant to make visible.
