# Full target measurement: loader + production BootApp at `0xFF5000`

Status: **measurement record only.** Nothing here is approved, built into this
tree, committed as an image or flashed. `ESCUPDATE_APP_ORIGIN` is still
`0x00FF1000` in `firmware/Inc/escupdate_protocol.h` and
`firmware/DirectApp/tools/image_manifest.py`, `APP_ORIGIN_OFFSET` is still
`1000H` in `firmware/Bootloader/Inc/bootloader_layout.inc`, and
`START251.A51` still resets at `CSEG AT 1000H`. No project file, protocol
document, protocol header or source file was changed to produce this document.
It exists so the `0xFF5000` candidate can be reviewed with numbers instead of
arithmetic, and it recommends that candidate subject to the user's approval
(§7).

Both links were made with the installed C251 V5.60 toolchain from a scratch tree
outside this repository (`/tmp/esc-full-measure-5000`, §1.1). No `.LST`, `.OBJ`,
map, HEX or binary from that tree is committed here; the SHA-256 values in the
tables identify the scratch files for anyone repeating the run.

## 1. What was measured, and why it is a complete link

The earlier capacity record (`LOADER_WINDOW_CAPACITY.md`) measured the loader
profile and the *maintenance boundary* — the subset of the application the
loader transaction composes — and refused the `4,096`-byte window. This
measurement answers the two questions that refusal left open:

1. How many bytes does the **complete** loader need, including the C251 IAP
   backend, the product UART driver, the R2 trampoline table and the hand-off
   stub? (`BC-07` records that no existing profile links those.)
2. How big is the **real runnable** application once it is relocated to the
   candidate origin — not the maintenance boundary, but the whole ESC firmware
   with the ESC Bus, the motor path and the AM32 core?

### 1.1 Scratch tree and invocations

The scratch tree mirrors the repository include shape with symlinks so that
exactly one file differs per override:

| Override | File | Repository value | Scratch value |
|---|---|---|---|
| Loader window | `loader/Inc/bootloader_layout.inc` | `APP_ORIGIN_OFFSET EQU 1000H` | `EQU 5000H` |
| Both profiles | `Inc/escupdate_protocol.h` | `ESCUPDATE_APP_ORIGIN 0x00FF1000ul` | `0x00FF5000ul` |
| BootApp reset | `app/START251.A51` | `CSEG AT 1000H` | `CSEG AT 5000H` |
| BootApp record | `app/START251.A51` | — (absent) | `?PR?BOOTAPPID` at `0FF5200H` (§4.3) |

Compile, assemble and link controls are the ones the two µVision profiles emit,
read back from their own listing headers:

```text
C251.EXE  <src> XSMALL FUNCTIONS(REENTRANT) WARNINGLEVEL(3) ORDER
          INCDIR(<profile include path>) [CODE] [INTVECTOR(0x5000)] DEFINE(...)
          DEBUG PRINT(<listing>) TABS(2) OBJECT(<obj>)
A251.EXE  <src> MODSRC SET(XSMALL) DEBUG PRINT(<listing>) OBJECT(<obj>) EP
L251.EXE  <obj>,<obj>,...,<lib>(<module>) TO <abs> PRINT(<map>) CASE
          RESERVE(<ranges>) CLASSES(EDATA (0x0-0x7FF), HDATA (0x0-0x7FF))
OH251.EXE <abs> HEXFILE(<hex>)
```

`CODE` is present for the loader sources and absent for the BootApp sources
because that is what each profile's `.lst` header shows; `INTVECTOR(0x5000)` is
the BootApp's relocated interrupt base (the loader has none and links no
`?PR?IV?` section at all). `BROWSE` is the one control of the profiles that was
left out: it writes browser information into the project directory and changes
no code, and the scratch builds must not write there.

The reserves are chosen to make a spill visible instead of silent: the loader
profile reserves `0xFF5000-0xFFFFFF`, and the BootApp profile reserves
`0xFF0000-0xFF4FFF, 0xFFF600-0xFFFFFF` — its own window below the candidate and
the protected manifest page above it. L251 only *warns* on an overlap
(`WARNING L30`, and `*** OVERLAP ***` in the map), so both links were checked
for those two strings rather than trusted for their exit status.

The BootApp link uses the two math libraries the DirectApp profile already
links (`AI8051U_32_MDU32.LIB`, `AI8051U_32_TFPU.LIB`) plus the two new
translation units of `4c19b99` (`bootapp_runtime_maint.c`,
`bootloader_handoff_mailbox.c`).

## 2. Complete loader at the candidate origin

| Item | Value |
|---|---|
| Link result | `0 ERROR(S)`, **zero `WARNING L30`**, **zero `*** OVERLAP ***`**, 32 × `L16` uncalled-segment notes |
| `Program Size` | `data=8.0 edata+hdata=518 xdata=18 const=26 code=19046` |
| Code/constant sections | 229 |
| Linked bytes | **19,072** (= `code` 19,046 + `const` 26) |
| Address range | `0xFF0000 .. 0xFF4AFB` (span 19,196 B; the 124 B difference is section alignment padding) |
| Highest byte | **`0xFF4AFB`**, i.e. **1,284 B below `0xFF5000`** (6.7 % of the loader's own size) |
| 512-byte-aligned floor | `0xFF4C00` — 260 B of slack, so any smaller candidate is already gone |
| `?PR?IV?` sections | **0** (the loader owns the hardware slots but links no handler) |
| Scratch HEX | 19,072 data bytes, SHA-256 `13c264105b437328baadaaf4a0c331289ba46e1d4124bcaa4936f6c54b6176e9` |

### 2.1 Reset and trampoline proof (read from `loader.hex`)

`0xFF0000`..`0xFF0002` = `02 48 A3`, an `LJMP` to `0xFF48A3`, which the map
places at `?C_C51STARTUP` (`0xFF48A3..0xFF48B5`, followed by
`?C_C51STARTUP?3` at `0xFF48B6..0xFF48B8`). The reset target is inside the
loader window.

All **32** trampoline slots at `0xFF0003 + 8n` decode exactly as the contract
requires — opcode `02` and the 16-bit operand `0x5003 + 8n`:

```text
n = 0   -> 02 50 03   n = 16  -> 02 50 83
n = 1   -> 02 50 0B   n = 17  -> 02 50 8B
n = 4   -> 02 50 23   n = 20  -> 02 50 A3
n = 21  -> 02 50 AB   n = 31  -> 02 50 FB
```

Every slot is its own map section (`?CO?bootloader_vectors?1` ..
`?CO?bootloader_vectors?32`, three bytes each, `OFFS..`), so the slot address and
length are reviewable per index rather than only in aggregate.

### 2.2 Hand-off proof

`bootloader_handoff_jump?_` is placed at `0xFF000E` and the HEX carries
`C2 AF 02 50 00` there: `CLR EA` followed by `LJMP 5000H`, which is
`APP_ORIGIN` under the candidate. The instruction does not depend on the linker
choosing an address — the operand is the `APP_ORIGIN_OFFSET` equate — so this is
the same value the trampoline table uses as its base.

## 3. The window arithmetic

| Candidate | Free bytes for loader growth | Application window |
|---|---|---|
| `0xFF4C00` (512-aligned floor) | 260 | 43,520 B |
| **`0xFF5000`** | **1,284** | **42,496 B = `[0xFF5000, 0xFFF600)`** |
| `0xFF6000` | 5,380 | 38,400 B |

`0xFF2A00` (the floor named in `LOADER_WINDOW_CAPACITY.md` for the maintenance
boundary alone) is now demonstrably too small: the complete loader alone ends at
`0xFF4AFB`, so that origin would put the loader *through* the application. The
floor of the whole question is `0xFF4C00`, and it leaves 260 B of loader
headroom, which is not a margin anyone can maintain an IAP backend in.

## 4. Production BootApp at `0xFF5000`

Two links: **safe** (`ESC_BUS_ENABLED=1, ESC_BUS_P16_RX=1,
ESC_BUS_BOOTAPP_MAINT=1, ESC_BUS_NODE_ADDRESS=1`, i.e. the default-safe image
shape the protocol document's §9.1 enable step describes) and **bench** (the
same plus `build_variants.py`'s `BASE`: `DIRECT_APP_BENCH_RUN=1,
DIRECT_APP_MOTOR_ENABLE_ACK=1, DIRECT_APP_B2/B3/B4/B5_CLOSED=1`). The bench link
is the size that matters for the window, because it is the largest image the
tree can currently produce.

| Item | Safe | Bench (runnable) |
|---|---|---|
| Link result | `0 ERROR(S)`, zero `L30`, zero `*** OVERLAP ***` | same |
| other warnings | 71 × `L16`, 1 × `L57` (`putchar/uart` uncalled) | 72 × `L16`, 1 × `L57` |
| `Program Size` | `data=26.5 edata+hdata=1211 xdata=497 const=2704 code=22122` | `data=26.5 edata+hdata=1223 xdata=497 const=2744 code=23134` |
| Code/constant sections | 270 | 278 |
| Linked bytes | **24,826** (`code` + `const`, no gaps) | **25,878** |
| Address range | `0xFF5000 .. 0xFFB0F9` | `0xFF5000 .. 0xFFB515` |
| Free to `0xFFF600` | **17,670 B** (41.6 % of the window) | **16,618 B** (39.1 %) |
| Scratch HEX | SHA-256 `44f8ddb0e9779d2c0c52f095180ae1c3ea35bd6f6556eca8bb1fcd244cf31320` | SHA-256 `c163412d3103ed99ad2220aec39b229ec6ff24c6bca4402d5a2eda8470217ff4` |

The bench image is 1,052 B larger than the safe one (`code` +1,012 B, `const`
+40 B, `edata` +12 B), so the window has 16,618 B of headroom in the worst case
the tree can build today.

### 4.1 Reset, startup and vector proof

| Assertion | Safe | Bench |
|---|---|---|
| `?CO?START251?4` at `0xFF5000..0xFF5002`, `OFFS..`, class `CODE` | yes | yes |
| HEX at `0xFF5000` = `02 86 94` → `LJMP 0xFF8694` (inside `[0xFF5000, 0xFFF600)`) | yes | — |
| HEX at `0xFF5000` = `02 89 91` → `LJMP 0xFF8991` (inside) | — | yes |
| `?PR?IV?1` at `0xFF500B`, `?PR?IV?4` at `0xFF5023`, `?PR?IV?20` at `0xFF50A3`, `?PR?IV?21` at `0xFF50AB` | yes | yes |

Every linked interrupt entry sits at `0xFF5003 + 8n`. Those four addresses are
exactly what the loader's trampolines `n = 1, 4, 20, 21` jump to (§2.1), so the
two images agree on the vector contract with no shared header: the loader's
table is built from `APP_ORIGIN_OFFSET` and the application's entries from
`INTVECTOR(0x5000)`.

The application links only four of the 32 entries because only four
`interrupt N` functions exist in the safe/bench source set. The loader's table
is a forwarding table: it jumps to `APP_ORIGIN + 3 + 8n` for **every** index,
and the application only owns the slots it placed. The unclaimed slots are not
reserved — L251 fills `0xFF5003 .. 0xFF500A` between/around them with ordinary
code (`?PR?BOOTLOADER_SOFT_RESET?_?BOOTLOADER_HANDOFF_MAILBOX` at
`0xFF5003..0xFF5009`, `?PR?DIRECTAPPHOOKRELEASEPWM?_?DIRECT_APP_HOOKS` at
`0xFF500A`). So a hardware interrupt index the application does not handle and
has nonetheless enabled would jump into whatever code happens to sit at
`0xFF5003 + 8n`; the safe and bench source sets only enable the four they
handle, and nothing in either link leaves an unhandled vector enabled. This is
unchanged from today's `0xFF1000` layout — it is a property of the forwarding
table, not of the candidate origin — and it is the reason a future origin change
must keep `INTVECTOR(...)` and `APP_ORIGIN_OFFSET` equal, which
`tools/escupdate/check_layout_constants.py` now enforces (§6).

### 4.2 XDATA mailbox is untouched

The hand-off mailbox keeps its fixed slot
(`BOOTLOADER_HANDOFF_SLOT_ADDRESS = 0x7FE0`, 18 bytes):

| Row | Value |
|---|---|
| `?XD?OF_7FE0_?1?BOOTLOADER_HANDOFF_MAILBOX` | `0x017FE0 .. 0x017FF1`, 18 bytes, `BYTE`, `OFFS..`, class `XDATA` |
| Any other `XDATA` section overlapping `0x017FE0 .. 0x017FF1` | none (the map shows a gap from `0x0101DF` to `0x017FDF` and from `0x017FF2` upwards) |
| `xdata` total | 497 B in both links, unchanged by the relocation |

The relocation therefore does not move, shrink or shadow the slot that has to
survive the loader's software reset.

### 4.3 Identity record proof

The scratch `START251.A51` declares, after the reset pair:

```text
?PR?BOOTAPPID   SEGMENT   CODE   AT 0FF5200H
                RSEG      ?PR?BOOTAPPID
                DB        41H, 42H, 49H, 52H   ; "ABIR"
                DB        01H, 00H             ; record format 1, reserved 0
                DB        01H, 00H             ; image ABI 1
                DB        00H, 50H, 0FFH, 00H  ; link origin 0x00FF5000, LE
                DB        0BDH, 0D8H, 52H, 98H ; CRC32/ISO-HDLC 0x9852D8BD
```

| Assertion | Safe | Bench |
|---|---|---|
| Map row | `FF5200H FF520FH 000010H BYTE AT.. CODE ?PR?BOOTAPPID` | same |
| Length | 16 (`0x10`) | 16 |
| Outside the loader-owned vector window `[0xFF5003, 0xFF5103)` | yes | yes |
| Ends below `0xFFF600` | yes | yes |
| HEX carries all 16 bytes explicitly | yes | yes |
| Decoded record | `41424952010001000050FF00BDD85298` | same |
| Magic / format / reserved / image ABI / origin / CRC32 | `ABIR` / 1 / 0 / 1 / `0x00FF5000` / `0x9852D8BD` (recomputed over bytes 0..11) | same |

`0x9852D8BD` is `crc32(41 42 49 52 01 00 01 00 00 50 FF 00)` under
CRC32/ISO-HDLC, i.e. exactly what `escupdate_identity_encode(0x00FF5000, 1, …)`
writes, so the record is the G6 v2 record and not a hand-written lookalike.

`SEGMENT CODE AT 0FF5200H` took the full 24-bit address: L251 reported the row
as `BYTE AT..` (absolute), while `CSEG AT 5000H` and `INTVECTOR(0x5000)` report
`OFFS..` (16-bit offset from the `0xFF0000` CODE base). The three spellings are
therefore visibly different in the map, which is what §2.2 of
`LOADER_LAYOUT_PROPOSAL.md` requires.

## 5. Machine check: `BH-09` .. `BH-13`

`firmware/Bootloader/tools/verify_boot_profiles.py` now exposes

```text
check_bh09_identity_record(map_text, hex_text, app_origin,
                           identity_offset=0x200, record_size=16, link_log="")
```

which is the G9/`BH-09` gate the proposal specifies, with the five questions
split into separately named results (`BH-09` section placement/length/type/
relocation/class, `BH-10` relocated reset section, `BH-11` `L30`/`OVERLAP`,
`BH-12` vector-window and manifest-page clearance, `BH-13` explicit HEX
coverage). It is deliberately not part of the default run, because the current
BootApp maintenance profile is not a product image and carries no identity
record; `--identity-map` / `--identity-hex` / `--identity-origin` run it against
a measured pair.

Run against the artifacts of §4:

```text
python3 -B firmware/Bootloader/tools/verify_boot_profiles.py --static-only \
    --identity-map .../bootapp-safe.map --identity-hex .../bootapp-safe.hex \
    --identity-origin 0xFF5000
BH-09  PASS  identity record is one absolute BYTE AT.. CODE section at APP_ORIGIN + 0x200
BH-10  PASS  relocated START251 reset section is at APP_ORIGIN and is OFFS.. CODE
BH-11  PASS  link ran without WARNING L30 and without *** OVERLAP ***
BH-12  PASS  identity record clears the trampoline window and the manifest page
BH-13  PASS  HEX carries every identity-record byte explicitly
28 checks, 0 failure(s)
```

The bench pair gives the same five results. `test_verify_boot_profiles.py`
carries 18 negative cases over a relocated fixture: section moved, wrong
length, no `BYTE`, `OFFS..` instead of `AT..`, wrong memory class, duplicate
section, missing section, stale reset address, relocated reset, `L30` in the
link log, `L30` in the map, `*** OVERLAP ***`, record inside the vector window,
record at the manifest page, one identity byte missing from the HEX, bad HEX
checksum, stale `APP_ORIGIN` (fails) then the same fixture with the right origin
(passes), and a record size that disagrees with the map row.

The default run still reports **39 checks, 0 failure(s)** on the unchanged
`0xFF1000` baseline; `BH-09` adds nothing to it.

## 6. Paired layout constant check

`tools/escupdate/check_layout_constants.py` compares every hard-coded copy of
the layout against the protocol header, which is the only source of truth:

| Check | Compares |
|---|---|
| `LAY-01` | the header defines all 11 layout constants and they evaluate |
| `LAY-02` | `ESCUPDATE_MAX_IMAGE_BYTES == ESCUPDATE_APP_LIMIT - ESCUPDATE_APP_ORIGIN` |
| `LAY-03` | `ESCUPDATE_IMAGE_MIN_BYTES == ESCUPDATE_IDENTITY_OFFSET + ESCUPDATE_IDENTITY_LEN` |
| `LAY-04` | `ESCUPDATE_MANIFEST_LEN == ESCUPDATE_MANIFEST_COMMIT_OFFSET + ESCUPDATE_MANIFEST_COMMIT_BYTES` |
| `LAY-05` | manifest ABI and image ABI stay different contract versions |
| `LAY-06/07` | `image_manifest.py` `APP_ORIGIN` / `APP_LIMIT` |
| `LAY-08` | `bootloader_layout.inc` `APP_ORIGIN_OFFSET` == `APP_ORIGIN - 0xFF0000` |
| `LAY-09` | `START251.A51` reset `CSEG AT` == the same offset |
| `LAY-10` | `AI8051U_BootApp.uvproj` `INTVECTOR` == the same offset |
| `LAY-11..14` | FC `UPDATE_APP_ORIGIN` / `UPDATE_MAX_IMAGE_LENGTH` / `UPDATE_MIN_IMAGE_LENGTH` / `UPDATE_IMAGE_ABI` |
| `LAY-15..20` | uploader `IMAGE_ORIGIN` / `UPDATE_MAX_IMAGE_LENGTH` / `IMAGE_LENGTH_FLOOR` / `IDENTITY_OFFSET` / `IDENTITY_RECORD_LEN` / `IMAGE_ABI` |

The checker writes no contract value of its own: the only absolute it knows is
the `0xFF0000` code-bank base, which is a chip property. Current state — **20
of 20 checks run, 0 failures** across this worktree, the flight-controller
worktree and the uploader worktree. `test_check_layout_constants.py` has 30
cases, including one mutation per constant on each side, a moved header origin
that must fail every copy at once, and missing-file cases that must fail closed
rather than skip.

Adopting `0xFF5000` therefore means changing, in one commit and only after
approval: `ESCUPDATE_APP_ORIGIN` (which moves `APP_LIMIT`'s window and
`ESCUPDATE_MAX_IMAGE_BYTES` with it), `image_manifest.py`'s `APP_ORIGIN`,
`bootloader_layout.inc`'s `APP_ORIGIN_OFFSET`, `START251.A51`'s `CSEG AT` and
`INTVECTOR`, and the corresponding FC and uploader constants. `LAY-*` fails
until all of them move together — that is the point of the file.

## 7. Recommendation: `0xFF5000`, pending user approval

| | Bytes |
|---|---|
| Complete loader, measured | 19,072 (ends `0xFF4AFB`) |
| Free below `0xFF5000` | **1,284** (6.7 % growth headroom) |
| Application window `[0xFF5000, 0xFFF600)` | **42,496** (41.5 KiB) |
| Largest measured application (bench) | 25,878 |
| Free application headroom | **16,618** (39.1 % of the window) |

`0xFF5000` is recommended because:

* it is the smallest round, page-aligned candidate that leaves a usable loader
  margin: the 512-byte floor `0xFF4C00` leaves 260 B, and 260 B is less than any
  plausible future change to the IAP backend or the UART path;
* it clears the whole loader image by 1,284 B *and* keeps the application's
  16,618 B of headroom in the largest image the tree can build;
* it keeps the identity record at a fixed `0xFF5200`. The record offset
  `0x200` is larger than the whole vector window (`0x103` bytes), so the marker
  can never compete with the trampoline table for any origin that keeps
  `ESCUPDATE_IDENTITY_OFFSET`; the gate in §5 still re-proves it per build
  rather than trusting that arithmetic;
* it keeps the manifest page `[0xFFF600, 0xFFF800)` and the protected tail
  `[0xFFF800, 0x1000000)` exactly where they are, so no protected range moves.

It does **not** yet change anything. Approving it means executing §6's edit list
in both repositories plus the protocol document's own constant statements, then
re-running this measurement against the real profiles, not against the scratch
tree.

## 8. What this document does not claim

* No constant, project file, protocol document or source file was changed. The
  measured artifacts live only in `/tmp` and are not committed; the SHA-256
  values identify them, and no HEX, BIN or map is included here.
* No deployable, installable or flashable image exists. No ISP operation, no
  serial port and no hardware was touched. `0xFF5000` is **not** approved.
* The loader link is complete for the sources it lists; it is not a claim that
  the loader *functions* — no hardware ran, and `LOADER_WINDOW_CAPACITY.md`'s
  protocol work (ERASE declaration fields, parameter channel, node management)
  is unchanged by it.
* The application link proves placement and size, not behaviour at the relocated
  origin. The reset stub, the vector relocation and the identity record were
  exercised by the linker, the map and the HEX only.
* `BH-09` proves placement, length, class and HEX presence of the identity
  record. It does not prove the record's *content*; that is the host validator's
  job (`escupdate_identity_decode`, `escupdate_image_check`) and it is covered by
  `tools/escupdate/run_host_tests.py`.
* The paired checker covers the constants listed in §6. It does not compare
  `ReserveString` in either project, nor the `?PR?BOOTAPPID SEGMENT CODE AT`
  operand, nor `CodeBaseAddress`; those were measured inert or are declarations
  rather than controls (§2.2 of `LOADER_LAYOUT_PROPOSAL.md`), and the map/HEX
  gate is what proves the layout. Its partner-repository checks read a checkout,
  not a commit: they prove the working trees agree today, not that the branch
  that gets compiled into a flight controller agrees.
* The loader's trampoline table forwards all 32 indices whether or not the
  application owns the slot (§4.1). Nothing in this measurement changes that,
  and it is not made worse by the candidate origin, but it means the two
  images' vector numbers must keep agreeing — a stale `APP_ORIGIN_OFFSET` in
  either tree redirects every unclaimed index into arbitrary code rather than
  failing a link.
* The scratch build used the maintenance-profile `START251.A51`
  (`EDATALEN 420H`, `STACKSIZE 100H`, `XDATALEN 0`) with only the reset address
  and the identity segment changed. The product profile's own startup
  configuration was not re-derived, so the `edata` figures describe that
  startup — a `0x420`-byte zero-initialisation block plus a `0x100`-byte stack
  (`?STACK` at `0x3D6..0x4D5`) — and not a re-tuned one.
