# G6 byte contract — review draft

Status: **draft for approval only.** Nothing here is implemented, approved or
built. Every constant, address and magic below is a *candidate*; the formal
`APP_ORIGIN` stays `0xFF1000` and is **not** changed by this document.
`0xFF3800` appears only as a self-contained test vector so the fields can be
checked without pretending the origin decision has been made. No BootApp image,
no loader code, no protocol document and no firmware source changes with this
draft.

Scope: the three encodings G6 needs (identity record in the image, manifest
record, ERASE declaration) plus the GCS typed envelope that carries the
declaration. Gate order and vectors only; the layout decision itself lives in
`LOADER_LAYOUT_PROPOSAL.md` §2.4 / §6 G6.

All multi-byte protocol and record fields are **little endian**. The reset
instruction retains the C251 instruction encoding. All `*_LEN` values are exact
equalities on both sides: an unknown length is a refusal, never a relaxed parse.

## 1. Facts this draft builds on (read from source, not assumed)

| Item | Current value | Source |
|---|---|---|
| ESC maintenance ERASE | type `0x0B`, payload exactly 8 B (token, len, crc32) | `firmware/Inc/escbus.h:262,277`; decoder `firmware/Src/escbus.c:580` |
| ESC frame | header 6, CRC 2, max payload 32 → max frame 40 | `firmware/Inc/escbus.h:40-43` |
| ESC MAINT ACK | 14 B, fixed; status `0x00..0x03` success, `>=0x10` failure | `firmware/Inc/escbus.h:283,294-310` |
| Decode failure on a maintenance frame | `ESCUPDATE_MAINT_ADAPTER_IGNORED` — **no ACK is sent** | `firmware/Src/escupdate_maint_adapter.c:344-346`, `firmware/Inc/escupdate_maint_adapter.h:65` |
| ERASE order today | `escupdate_session_accept()` → `erase_app()` → `mark_erased()`; no origin/ABI/length-floor check | `firmware/Src/escupdate_maint.c:268-299` |
| Commit today | runs inside VERIFY; VERIFIED is withheld until the manifest readback matches; only the commit field is programmed | `firmware/Src/escupdate_maint.c:439-455`, `firmware/Bootloader/Src/bootloader_iap.c:461-487` |
| Manifest today | 16 B, `ESCUPDATE_MANIFEST_ABI = 1`, commit at 14 (2 B) | `firmware/Inc/escupdate_protocol.h:13-22,54-58`, `firmware/Bootloader/Inc/bootloader_iap.h:82-83`; host model uses `LEN-2` (`tools/escupdate/iap_model.c:400`) |
| FC max image length | `UPDATE_MAX_IMAGE_LENGTH = 0xE600` (no origin/ABI constant exists) | `<fc>/libraries/AP_ESCBase/ESCBase_UpdateSession.h:42` |
| FC typed envelope | word `0x01E1`; ERASE 17 B, DATA 17+n, max 39; transport gate admits `count == 9` or `11..39` | `ESCBase_UpdateSession.h:74-83,185-191,114-117` |
| MAVLink capacity | FC replies are bounded by `sizeof(packet.data)`, i.e. the 70-byte `SERIAL_CONTROL.data` field | `<fc>/libraries/GCS_MAVLink/GCS_serial_control.cpp:122-137` |
| FC reply correlation | `ack.request` == request type, `ack.node` == frame src == requested dst, frame dst == 0, `ack.request_seq` == request SEQ, `ack.series` (DATA only), `ack.token` == session token for ERASE/DATA/VERIFY/RUN, `ack.uid` zero | `<fc>/libraries/AP_ESCBase/ESCBase_Protocol.h:518-575` |
| FC failure policy | any failure ACK for a transfer → `start_abort()` → ABORT; never replayed | `ESCBase_UpdateSession.h:1109-1115` |
| Uploader ERASE | typed v1 ERASE with length + crc32 only, from the validated HEX | `<escupdate-tools>/tools/escupdate/upload_serial_control.py:61-83,250-300` |

## 2. Proposed encodings

### 2.1 BootApp identity record — 16 B at `APP_ORIGIN + 0x200`

| Off | Size | Field | Candidate value / rule |
|---|---|---|---|
| 0 | 4 | magic | `0x52494241` → flash bytes `41 42 49 52` ("ABIR"); not `FFFF..`, not `00..`, not an `LJMP` (`02`) |
| 4 | 1 | record format | `1`; any other value is refused, not reinterpreted |
| 5 | 1 | reserved | `0`; a nonzero byte is refused (no future use without a new format) |
| 6 | 2 | image ABI | `1` (`ESCUPDATE_IMAGE_ABI`, distinct from the manifest-format version) |
| 8 | 4 | link origin (absolute) | the compiled `APP_ORIGIN`, e.g. `0x00FF3800`; never the `INTVECTOR`/`CSEG AT` offset |
| 12 | 4 | record CRC32/ISO-HDLC | over bytes `0..11` only |

`IDENTITY_OFFSET = 0x200` is chosen to sit outside the C251 vector window:
bytes `0..2` are the reset `LJMP`, slots `APP_ORIGIN+3+8n` for `INTERRUPT(0..31)`
end at `+0xFE`. The record therefore never collides with a vector entry, and at
`+0x200` it starts on a 512-byte page boundary for any page-aligned origin.

Rules: the record is emitted by the **BootApp link** as ordinary image bytes
(a named absolute segment, `LOADER_LAYOUT_PROPOSAL.md` §2.4). The loader
programs it as part of ordinary image DATA and validates it from flash before
commit and at every boot. The uploader reads `origin` and
`image ABI` from it after validation and never from a CLI flag, a host constant
or the reset target. `16 B` at `+0x200` ends at `+0x20F`, inside the image and
inside the CRC range.

### 2.2 Manifest record, format version 2 — 24 B

| Off | Size | Field | Rule |
|---|---|---|---|
| 0 | 4 | magic | `0x314D4241` (unchanged) |
| 4 | 2 | manifest format version | `2`; `1` and every other value refused |
| 6 | 2 | image length | `0x210 .. APP_LIMIT - origin` |
| 8 | 4 | image CRC32/ISO-HDLC | over `[origin, origin + image_length)` |
| 12 | 2 | generation | generator-supplied, unchanged meaning |
| 14 | 4 | target origin (absolute) | must equal the record's origin and the loader's compiled origin |
| 18 | 2 | image ABI | must equal the record's image ABI and the loader's compiled value |
| 20 | 2 | reserved | `0`; nonzero refused |
| 22 | 2 | commit | `0xA55A` committed (wire bytes `5A A5`), `0xFFFF` pending |

Bytes `0..13` keep their v1 positions and meanings; `4..5` still carries the
format/ABI version, now `2`. The commit field moves to **one** offset, `22`,
used by the header (`BOOTLOADER_IAP_COMMIT_OFFSET 14 → 22`), the product
encoder/decoder and the host model (`ESCUPDATE_MANIFEST_LEN - 2` = 22 both
agree). Only bytes `22..23` are programmed at commit, exactly as today's
`14..15`; 24 B still fits in the single manifest page.

A v1 record is refused twice over — its length is 16 and its version is 1 — and
a 24-byte record declaring version 1 is refused on the version alone. Neither
is reinterpreted as v2.

### 2.3 ESC `MAINT_ERASE`, 14 B, same type `0x0B`

| Off | Size | Field |
|---|---|---|
| 0 | 2 | token (unchanged) |
| 2 | 2 | image_length |
| 4 | 4 | image_crc32 |
| 8 | 4 | declared target origin (absolute) |
| 12 | 2 | declared image ABI |

`ESCBUS_MAINT_ERASE_LEN` becomes 14 and the decoder requires `len == 14`.
Frame size is `6 + 14 + 2 = 22` bytes, well inside the 40-byte maximum and the
32-byte payload limit. The old 8-byte frame and any other length are refused,
so no ESC can read one layout as the other. Direction by direction:

- new ESC, old frame (8 B): decoder returns 0 → `IGNORED` → **no ACK**; the FC's
  bounded reply window turns that into a local failure, never a success.
- old ESC, new frame (14 B): same — old decoder requires 8, so it is ignored.
- No partial parse is possible in either direction because the length is
  explicit in the frame header.

Checks on this payload run **before `escupdate_session_accept()`**: the floor
`image_length >= 0x210`, the ceiling `image_length <= APP_LIMIT - origin`, the
declared origin equals the loader's compiled `ESCUPDATE_APP_ORIGIN`, and the
declared image ABI equals `ESCUPDATE_IMAGE_ABI`. A refusal performs no state
change, calls no durable callback and is not replayed by the ESC.

Refusal status (open choice, see §5): candidate `ESCBUS_MAINT_ERR_DECLARATION
= 0x1C` for origin/ABI mismatch, and the existing `ERR_LENGTH (0x18)` for the
length floor/ceiling. A peer that recognizes the status reports a failure. An older FC rejects
an ACK containing `0x1C` as unknown and reaches its bounded timeout. A known
`ERR_LENGTH` in a matching ACK is handled as a transfer failure.

### 2.4 GCS typed envelope version 2

The request starts with `E1 02`, followed by the existing command number, Node
and seven-byte UID. GCS results keep the existing 20-byte layout and use
`E2 02` as the result prefix. BEGIN results carry command 1 and the requested
Node/UID. Data sequence, offset and length are zero for BEGIN.

| Request | Exact v2 length (B) |
|---|---|
| BEGIN (1), ABORT (2) | 11 |
| ERASE (4) | 23 (11 header + len(2) + crc32(4) + origin(4) + abi(2)) |
| DATA (5) | 17 + chunk length, 1 to 22 B per chunk |
| VERIFY (6), RUN (7) | 11 |

The v2 path refuses EXIT (3) pending proven all-node recovery. The existing
`SERIAL_CONTROL` transport bounds cover every length above. Payload parsing
and session admission enforce the following rules.

- GCS BEGIN selects version 2 before the FC sends any LOCK. The FC binds the
  requesting link, owner and exact Node/UID to the session. It retains the
  existing safety admission checks and six-node lock barrier. The uploader
  requires matching v2 `QUEUED` and `COMPLETED` BEGIN results, in order,
  before issuing ERASE. A v2 ABORT must match the admitted link, owner,
  Node and UID.
- An older FC ignores the 11-byte BEGIN. Its legacy BEGIN parser requires nine
  bytes and its transfer parser requires `E1 01` and accepts only commands 4
  through 7. The v2 admission path refuses legacy BEGIN and later v1 requests
  locally without sending an ESC frame for them. Silence stops the uploader.
  There is no downgrade or automatic replay.
- The ESC LOCK/HELLO/ENTER frames and ERASE ACK keep their existing formats.
  A matching 14-byte ACK is correlated with the outstanding request type,
  Node, sequence and token. It does not echo the ERASE declaration. An older
  ESC can still participate in admission and then ignore a 14-byte ERASE, so
  versioned GCS BEGIN establishes FC compatibility only.
- The FC checks image length, declared origin and image ABI against its
  approved contract. It preserves the declaration from the validated image
  when encoding the ESC ERASE frame. It can refuse an incompatible request
  locally and must not substitute its own values for the declaration.

### 2.5 Capacity and width arithmetic

| Quantity | Formal origin `0xFF1000` | Test vector `0xFF3800` |
|---|---|---|
| identity floor `0x200 + 16` | `0x210` = 528 B | `0x210` = 528 B |
| max image length `APP_LIMIT - origin` | `0xE600` = 58,880 | `0xBE00` = 48,640 |
| fits `uint16_t` | yes (`0xFFFF` > `0xE600`) | yes |
| fits 3-byte DATA offset | yes | yes |
| ESC ERASE frame | 22 ≤ 40 | 22 ≤ 40 |
| typed ERASE | 23 ≤ 39 and ≤ 70 | same |
| manifest record | 24 ≤ 512 page | same |

## 3. Gate order (the contract the encodings must serve)

1. **Pre-erase** — before `escupdate_session_accept()` and before any durable
   callback: length floor, length ceiling, declared origin, declared image ABI.
   Refusal leaves session state, manifest and app bytes untouched.
2. **Commit** — inside VERIFY, before the commit field is programmed: re-check
   the floor; read the 16-byte record from flash at `origin + 0x200` (never from
   the sender's buffer); require magic/format/reserved/image ABI/origin/record
   CRC; require the manifest's origin and image ABI to equal the record's; then
   verify the reset `LJMP` and the whole-image CRC, then program only
   `[22,24)` and read the manifest back.
   - failure before the commit field is programmed leaves the confirmed
     pending manifest pending. Resuming transfer requires a supported
     recovery and a fresh admitted session;
   - failure of the program attempt or its readback → **durable state unknown**:
     no success ACK (`VERIFIED` withheld), no live `RUN`, no replay, no repair
     erase; a later independent boot decides by full verification.
3. **Every boot** — manifest version/origin/image ABI/length, record
   magic/format/ABI/origin/CRC at the fixed address, whole-image CRC. Plus one
   auxiliary container check: the first byte at `origin` is opcode `02`, and
   its big-endian 16-bit operand (measured `02 34 9C` → `0xFF349C`) targets an
   address inside `[origin, origin + image_length)`. That check is a control-transfer sanity
   check, **not** the identity check; a stale relocated operand passes it.
4. The loader writes the record only as part of ordinary image DATA. The
   image CRC covers those bytes. The loader never synthesizes, patches or
   relabels the record through a separate operation.

Both CRCs are integrity checks only: they detect a torn or substituted image,
not a forged one.

## 4. Vectors (computed and checked offline)

The synthetic buffer has origin `0xFF3800`, image ABI `1`, manifest generation
`7` and length `17,110`. It contains the sample record at offset `0x200`
with `0xFF` padding elsewhere except for the four-byte test prefix
`02 38 03 00`. Its CRC32 is `0xB41F7461`. This fixture tests encoding and
validation in memory.

```text
record @ origin+0x200 (16 B)
41 42 49 52 01 00 01 00 00 38 FF 00 25 42 96 DE

manifest v2 pending (24 B, commit FF FF at 22)
41 42 4D 31 02 00 D6 42 61 74 1F B4 07 00 00 38 FF 00 01 00 00 00 FF FF

manifest v2 committed (24 B, 5A A5 at 22)
41 42 4D 31 02 00 D6 42 61 74 1F B4 07 00 00 38 FF 00 01 00 00 00 5A A5

ESC MAINT_ERASE v2 payload (14 B; frame = 22 B)
34 12 D6 42 61 74 1F B4 00 38 FF 00 01 00

GCS typed v2 ERASE, node 3, uid 11..77 (23 B)
E1 02 04 03 11 22 33 44 55 66 77 D6 42 61 74 1F B4 00 38 FF 00 01 00
```

Negative cases, with the decision each must produce:

| Case | Bytes / condition | Result |
|---|---|---|
| legacy ERASE payload | first 8 bytes above | length ≠ 14 → ignored, no ACK |
| v2 BEGIN on v1 FC | `E1 02 01 03 11 22 33 44 55 66 77` | no session admitted, zero LOCK frames |
| v1 BEGIN on v2 endpoint | `01 03 11 22 33 44 55 66 77` | refused before LOCK |
| unexpected GCS result version | response starts `E2 01` | uploader stops before ERASE |
| short image | `image_length = 0x20F` | length floor → refused before state change |
| floor boundary | `image_length = 0x210` | accepted |
| length over ceiling | `0xBE01` | length ceiling → refused |
| origin off by one | declared `0xFF37FF` | declared origin → refused |
| wrong declared ABI | declared `2` | declared image ABI → refused |
| stale record | built for `0xFF1000` / `abi = 2` / `format = 2` | origin / image ABI / format → refused |
| erased or corrupted record | 16 × `FF`; last byte XOR 1 | magic / record CRC → refused |
| legacy manifest | 16 B | length → refused (version would be 1) |
| 24 B, version 1 | `ver = 1` | manifest version → refused |
| stale manifest origin | record built for `0xFF1000` | manifest origin → refused |
| swapped commit bytes | `A5 5A` at 22 | commit → refused |
| half-written marker | `5A FF` at 22 | commit → refused; **durable state unknown** if this is the readback after a program attempt |
| commit readback error | read fails after program | treat as unknown: no success ACK, no live RUN, no replay |

Reproduce (stdlib only, in-memory, no files written). The negative cases above
were checked by a scratch script in `/tmp` that is not part of the tree; the
snippet below regenerates the positive vectors and the width assertions, and
its output matches the hex above byte for byte:

```python
import binascii, struct
OFF, LIMIT, ORIGIN, ABI = 0x200, 0xFFF600, 0xFF3800, 1
crc = lambda b: binascii.crc32(b) & 0xFFFFFFFF
rec = lambda o, a=ABI, f=1: struct.pack("<IBBHI", 0x52494241, f, 0, a, o)
assert len(rec(ORIGIN) + b"\0" * 4) == 16
print("record:", (rec(ORIGIN) + struct.pack("<I", crc(rec(ORIGIN)))).hex(" "))
man = lambda o, a, n, c, g, k: (struct.pack("<IHHIHIHH", 0x314D4241, 2, n, c, g,
                               o, a, 0) + struct.pack("<H", k))
image = bytearray(b"\xff" * 17110)
image[:4] = bytes.fromhex("02 38 03 00")
image[OFF:OFF + 16] = rec(ORIGIN) + struct.pack("<I", crc(rec(ORIGIN)))
img_crc = crc(image)
print("pending :", man(ORIGIN, ABI, len(image), img_crc, 7, 0xFFFF).hex(" "))
print("committed:", man(ORIGIN, ABI, len(image), img_crc, 7, 0xA55A).hex(" "))
body = struct.pack("<HIIH", len(image), img_crc, ORIGIN, ABI)
esc = struct.pack("<H", 0x1234) + body
gcs = bytes.fromhex("E1 02 04 03 11 22 33 44 55 66 77") + body
print("erase   :", esc.hex(" "))
print("gcs     :", gcs.hex(" "))
assert len(esc) == 14 and len(gcs) == 23
assert LIMIT - ORIGIN == 0xBE00 and OFF + 16 == 0x210
```

The assertions are the width checks: `struct` raises on an overflowing field, so
`0xFF3800` in `I` and `17110` in `H` prove the chosen widths are sufficient.

## 5. Open decisions this draft asks for

1. `IDENTITY_OFFSET = 0x200`, record size 16, magic bytes `41 42 49 52`,
   record format `1`.
2. `ESCUPDATE_IMAGE_ABI = 1`; `ESCUPDATE_MANIFEST_ABI = 2` with the 24-byte
   layout above and the single commit offset `22`.
3. `ESCBUS_MAINT_ERASE_LEN = 14` with origin at `+8` and ABI at `+12`.
4. Refusal status for an origin/ABI mismatch: new `0x1C` (recommended, adds one
   code to both protocol copies and the vector generator) versus reusing
   `ERR_LENGTH`/`ERR_RANGE` (no protocol addition, muddled diagnostics).
5. Versioned GCS admission as specified in §2.4. The alternative uses the
   shared legacy BEGIN after a separate read-only capability check. The
   versioned BEGIN is recommended because the existing parser behavior
   provides a clear refusal before LOCK on a v1 FC.
6. Require `record.origin` to equal the approved application origin and the
   absolute start of the validated application span. The Intel HEX type-04
   segment base `0xFF0000` is a separate value.

Not approved by this draft: the final `APP_ORIGIN` (the formal value stays
`0xFF1000`; `0xFF3800` is a vector), the encoder/decoder implementations, the
protocol document edit, the vector-generator edit, and any BootApp or loader
build.

## 6. Findings from the read-only cross-check

- **Frame budgets.** The extended ERASE fits the existing ESC and MAVLink
  bounds. The ESC ACK format stays unchanged.
- **Recovery.** The current FC starts ABORT on a matching transfer failure
  ACK. It accepts BEGIN only in `IDLE`, and ABORT leaves it in `ABORTED` with
  outputs locked. EXIT after ABORT enters `FAULT`. A fresh session therefore
  requires a separate, verified all-node recovery design. The ESC-side
  pre-erase refusal itself leaves the session and flash intact.
- **Silence is a failure, not a permission.** A version or length the FC does
  not implement produces no `UPDATE_RESULT`; a length the ESC does not
  implement produces no ACK. Neither may become an automatic retry or a
  downgrade.
- **The ACK cannot attest the declaration.** It has no origin/ABI echo, so a
  success only means "the declaration in that one outstanding request was
  accepted". Proving which declaration the ESC accepted would need a new ACK
  field, which is not proposed.
