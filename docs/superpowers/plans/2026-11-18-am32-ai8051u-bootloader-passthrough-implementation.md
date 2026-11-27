# AI8051U AM32 Bootloader Passthrough Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox syntax for tracking.

**Goal:** Implement a fail-closed AI8051U bootloader/BootApp and FC `SERIAL_CONTROL` update path that can be fully simulated and built without touching hardware.

**Architecture:** Keep DirectApp unchanged. Add separate C251 Bootloader and BootApp images, with app at `0xFF1000`, manifest at `0xFFF600..0xFFF7FF`, and settings at `0xFFF800..0xFFFFFF`. Add pure host-tested packet/state-machine layers. AP_ESCBase remains the only FC ESCBus UART owner; generic SERIAL_CONTROL only enters a guarded AP_ESCBase API. UID+nonce are exchanged once in session setup; update data frames use a short session token so the ESCBus 32-byte payload is not consumed by repeated identity fields.

**Tech Stack:** Keil C251/UV4 under Wine, C90/GCC strict host tests, Python 3, ArduPilot C++/Waf, MAVLink `SERIAL_CONTROL`, CRC16 frames, CRC32 committed image manifest.

**Spec:** `/home/Sighthesia/0_Files/Producing/Hardware/MCU/STC32/AI8051U_AM32_ESC/docs/superpowers/specs/2026-11-18-am32-ai8051u-bootloader-passthrough-design.md`

## Global Constraints

- No hardware serial access, ISP operation, ESC reset, motor/throttle command or electrical measurement.
- Existing DirectApp archives, manifest, gates, 10% cap, Node identities and normal HEXA X behavior remain unchanged.
- Keep `ref/` read-only. Copy no reference source until its license is established.
- App range `0xFF1000..0xFFF5FF`; manifest `0xFFF600..0xFFF7FF`; app-owned settings `0xFFF800..0xFFFFFF`.
- Remove reference settings-byte jump prerequisite and `UPDATE_EEPROM_ENABLE`; never erase or write the settings page in bootloader code.
- Every app erase/write is bounded and 512-byte aligned. Invalidate manifest before erase and commit it last after readback verification.
- FC requires Disarmed plus safety gate, zeroes outputs, locks all six nodes before target reset, and remains locked on timeout/error.
- AP_ESCBase is the only owner of the ESCBus UART; generic SERIAL_CONTROL raw access is refused.
- FC parses and re-frames maintenance messages; never broadcasts opaque host bytes.
- Service labels `[1,4,6,2,3,5]` are separate from existing Node n = pictured Motor n.
- Run `tools/escbus/check_sync.py` after shared protocol changes.

## Review Focus

1. Settings migration during the initial destructive ISP install: bootstrap image/archive is blocked until an offline backup/reprovision method is proved.
2. Torn image or manifest: bootloader must stay in loader and never jump into a partial image.
3. Non-target safety: all six locks must ACK before target entry; no host byte may ARM/throttle a non-target.
4. Serial ownership: GCS handler queues session data; AP_ESCBase worker alone accesses UART/parity.
5. Physical bus return: software tests cannot qualify the diode return; production use remains blocked pending separately authorized electrical verification.

---

### Task 1: Resolve bootstrap settings and source-license gates

**Files:**
- Create: `docs/superpowers/ledger/2026-11-18-am32-bootloader-passthrough.md`
- Modify: `docs/superpowers/specs/2026-11-18-am32-ai8051u-bootloader-passthrough-design.md`
- Inspect only: `docs/FLASHING.md`, `tools/flash/stcgal_flash.py`, vendored `stcgal` protocol/front-end, settings layout in `firmware/Mcu/8051u/Inc/eeprom.h`, source provenance metadata for `ref/Icey7122_AM32_AI8051U`

**Interfaces:**
- Produces a go/no-go finding for settings preservation/reprovision and license reuse.
- No firmware, ISP, or host flashing behavior changes in this task.

- [ ] Record base commits/branches and create the plan ledger.
- [ ] Trace exactly what STC ROM ISP erases when installing a bootloader; verify from current stcgal code and STC documentation, not assumptions.
- [ ] Identify a non-hardware method to preserve/reprovision the current settings, or mark bootstrap image production blocked. Do not solve by silently discarding settings.
- [ ] Verify reference bootloader license. If unknown, record “no code copy” and implement independent source later.
- [ ] Run `git diff --check`; commit the findings.

**Completion:** A documented bootstrap settings policy exists; if no safe recovery path exists, later tasks may build simulators/source but cannot archive a field-installable combined image.

---

### Task 2: Define pure update state and manifest semantics with host tests

**Files:**
- Create ESC `firmware/Inc/escupdate_protocol.h`
- Create ESC `firmware/Src/escupdate_protocol.c`
- Create ESC `tools/escupdate/test_escupdate_protocol.c`
- Create ESC `tools/escupdate/run_host_tests.py`
- Modify ESC `firmware/Inc/targets.h` only for default-off compile guards if required
- Reuse Task 2a `firmware/DirectApp/tools/image_manifest.py`; do not duplicate HEX parsing

**Interfaces:**
- Task 2 defines semantic state and manifest bytes only; Task 4 owns actual mirrored ESCBus packet encoding/CRC16. This prevents a private frame format from diverging from the 32-byte shared bus contract.
- `ERASE_APP` carries the expected `image_length` and `image_crc32`; for that kind the semantic 32-bit field named `offset` is the CRC carrier, explicitly not a flash address. Task 4 must encode it as a distinct wire CRC field.
- Pure C90 APIs: `escupdate_session_init(state, local_uid[7], local_node)`, `escupdate_session_accept(state, const escupdate_message_t *msg, uint16_t issued_token, escupdate_action_t *action)`, `escupdate_session_mark_erased(state)`, `escupdate_session_mark_written(state)`, `escupdate_session_mark_verified(state, actual_crc32)`, `escupdate_session_mark_committed(state)`, `escupdate_session_abort(state)`, `escupdate_manifest_decode(raw, len, manifest)`, `escupdate_manifest_encode_pending(manifest, raw, capacity)`, and `escupdate_manifest_encode_committed(manifest, raw, capacity)`.
- `escupdate_message_t` is a typed semantic host/runtime object, not a packed wire struct or serializer: kind, destination Node, UID[7], nonce, token, sequence, 32-bit offset, 16-bit length. Task 4 maps it to ESCBus frames. Chunk data max is 22 bytes, leaving the outer ESCBus payload header/CRC within its 32-byte maximum.
- Session transitions: UNLOCKED→LOCKED only for local Node; ENTER accepted only while locked with exact local UID+Node and a nonzero nonce other than the immediately previous accepted nonce (`last_nonce`); caller supplies a random nonzero 16-bit `issued_token`; ERASE_APP permitted only in active session; DATA accepted only with matching token, exact next sequence/offset, length 1..22, within `[APP_ORIGIN, APP_LIMIT)` and after erase authorization; any DATA while a write is pending is refused until `mark_written()`, including one with identical metadata; VERIFY allowed only after expected image length is received; RUN allowed only after `mark_verified()` and `mark_committed()` acknowledge the full-image CRC and the committed-manifest readback; ABORT returns to locked/zero-output state and the caller keeps outputs zero and disarmed.
- Manifest is fixed 16-byte little-endian: offsets 0..3 magic `ABM1` (`0x314D4241`), 4..5 ABI version `1`, 6..7 image length, 8..11 CRC32/ISO-HDLC (`poly=0xEDB88320`, init/xorout `0xFFFFFFFF`, `123456789`→`0xCBF43926`), 12..13 generation, 14..15 commit `0xA55A`. Pending encoding uses commit bytes `0xFF,0xFF`; committed encoding is a separate API for the caller's final commit write. Valid length is 1..`0xE600`.

- [x] Write failing C tests for session lock only at local Node, ENTER UID/Node/nonzero nonce, issued-token nonzero, token mismatch, wrong state, duplicate/gapped sequence and offset, repeat DATA while a write is pending, valid zero CRC, range overflow, max chunk, ERASE authorization, VERIFY-before-receive refusal, RUN-before-verify refusal, ABORT fail-closed, CRC32 test vector, manifest byte layout/endianness, pending marker, committed marker, torn record, wrong ABI, overflow and CRC mismatch.
- [x] Implement typed semantic state and manifest helpers only; no physical frame serializer, UART, IAP, flash write or motor-register access.
- [x] Represent manifest commit-last via two separate serialization APIs; test pending bytes are `FF FF` and the committed numeric field `0xA55A` is little-endian wire bytes `5A A5`.
- [x] Run strict C90 host tests with `-std=c90 -Wall -Wextra -Werror -Wconversion`; commit (`4c199b3`, review follow-up `2e2c833`).

**Completion:** Pure state and manifest semantics have deterministic host tests; no physical wire command IDs or flash operation are implemented yet.

---

### Task 3: Separate C251 Bootloader and BootApp builds

**Files:**
- Create ESC `firmware/Bootloader/AI8051U_Bootloader.uvproj`, `firmware/Bootloader/Src/bootloader_main.c`, `firmware/Bootloader/Src/bootloader_iap.c`, `firmware/Bootloader/Inc/bootloader_protocol.h`
- Create ESC `firmware/BootApp/AI8051U_BootApp.uvproj` and BootApp-specific target/config/startup glue
- Create build/map/HEX validators under `firmware/Bootloader/tools/`
- Modify existing DirectApp files only when the separate target can share code without changing DirectApp behavior

**Interfaces:**
- IAP API: `iap_erase_app`, `iap_write_chunk`, `iap_read_crc`, `manifest_invalidate`, `manifest_commit`, `manifest_valid`.
- Consume Task 2 manifest API/byte layout unchanged; `iap_read_crc` must use the same CRC32/ISO-HDLC parameters and fixed 16-byte manifest encoding defined there.
- `iap_read_crc` reports read completion separately from the CRC value; zero is a valid CRC, not a failure sentinel. The BootApp aborts on any readback failure or partial range and calls `escupdate_session_mark_verified()` only with a CRC from a successful full-image readback.
- Verify the committed record by decoding all 16 bytes with `escupdate_manifest_decode()`: `{magic, boot ABI, image length, CRC32, generation, commit}`. Pending commit bytes are `FF FF`; the committed numeric field `0xA55A` is little-endian bytes `5A A5`. Only a committed, decoded record permits a successful VERIFY/RUN acknowledgement.
- Bootloader identity from `CHIPID0..6`; BootApp management callbacks force zero/disarmed and gate all normal control during MAINT_LOCK.
- BootApp C251 target uses `INTVECTOR(0x1000)` and linker reservation through settings page; DirectApp remains at `0xFF0000`.

- [x] Add host IAP model tests for 512-byte boundaries, lower/upper address bounds, settings rejection, manifest invalidation before erase, full-image readback CRC, full 16-byte manifest decode, torn/pending manifest, CRC mismatch and commit-last; commit (`94f08c7`, `a3c7670`, test-strength follow-up `ee5ce20`).
- [x] Add BootApp project profile and validator; tests assert reset/vector at `0xFF1000`, vectors relocated, app ends before `0xFFF600`, and original DirectApp retains origin/vector configuration (`bffda27`, `9617276`, `090dabb`, `4afae80`; no-flash C251 build and 26 artifact/profile checks pass).
- [ ] Implement bounded deadline-based boot window. Idle-high with no start bit must time out; a valid committed manifest boots app; invalid/missing/pending manifest stays in loader.
- [ ] Remove settings-byte `0x01` jump rule and `UPDATE_EEPROM_ENABLE`; settings page remains app-owned.
- [x] Implement product CHIPID trim and derived `IAP_TPS` in the standalone read-only validation target; static tests compare the clock sequence against the product source (`a59474e`; physical timing measurement remains open).
- [ ] Build through Keil/Wine in no-flash mode where available; inspect map/HEX and existing static checks. Record unavailable toolchain/source license as a blocker.
- [ ] Commit separate targets and validators; do not create/install a combined field image unless Task 1 settings gate passes.

**Completion:** Separate Bootloader/BootApp source and build checks prove vector, memory, manifest bounds and settings-page protection; no hardware use.

---

### Task 4: Extend and synchronize the ESC Bus maintenance contract

**Files:**
- Modify ESC `firmware/Inc/escbus.h`, `firmware/Src/escbus.c`, `firmware/Src/escbus_app.c`, `docs/ESC_BUS_PROTOCOL.md`, `tools/escbus/gen_vectors.py`, `tools/escbus/test_escbus.c`
- Modify FC mirror `libraries/AP_ESCBase/ESCBase_Protocol.h`, `libraries/AP_ESCBase/tests/test_protocol.cpp`, `docs/ESC_BUS_PROTOCOL.md`, `tools/escbus/gen_vectors.py`

**Interfaces:**
- Maintenance messages are distinct from CTRL/compact CTRL; HELLO/ENTER target by Node+UID, data uses session token and short chunks, and only the target replies.
- `ERASE_APP` carries the expected image length and CRC32 as distinct wire fields; the semantic CRC carrier is not a flash address and must never be encoded as one.
- A successful VERIFY or RUN reply is withheld until the loader has committed the full 16-byte manifest and acknowledged its readback; a CRC match alone is not reported as verified.
- `MAINT_LOCK` is addressed to each Node and disables ARM/throttle interpretation until explicit `MAINT_EXIT` after restart/handshake.

- [ ] Add failing vectors/tests for every maintenance command, CRC, UID/Node mismatch, token mismatch, all-node lock barrier, non-target silence and compact-frame isolation.
- [ ] Update canonical vector generator and both protocol documents from the same byte contract.
- [ ] Implement ESC C90 maintenance state hooks; normal input path is unavailable while locked and defaults remain unchanged.
- [ ] Implement FC encoder/parser in a pure protocol layer.
- [ ] Run `python3 tools/escbus/check_sync.py`, ESC strict host tests and FC protocol gtests; commit as one paired-contract logical change.

**Completion:** Mirrored protocol files are byte-identical and tests prove update frames cannot arm or throttle non-targets.

---

### Task 5: Make AP_ESCBase own update sessions and guard SERIAL_CONTROL

**Files:**
- Modify FC `libraries/AP_ESCBase/AP_ESCBase.h/.cpp`
- Modify FC `libraries/GCS_MAVLink/GCS_serial_control.cpp`, `GCS.h` if needed
- Add FC `libraries/AP_ESCBase/tests/test_update_session.cpp` and register it in `tests/wscript`

**Interfaces:**
- AP_ESCBase session methods: `begin_update_session(owner, node, uid, nonce)`, `enqueue_update_chunk(owner, data, len)`, `read_update_reply(owner, out, capacity)`, `abort_update_session(owner)`, `update_session_active()`.
- GCS handler passes a bounded session request to AP_ESCBase; no GCS/MAVLink thread calls ESC UART begin/read/write.
- AP_ESCBase worker is sole UART owner, parser, parity/baud configurator and sender.

- [ ] Write tests for armed/safety rejection, multiple GCS owners, UART ownership, six-lock barrier, target UID mismatch, update timeout and explicit exit only.
- [ ] Add bounded request/reply queues and update-state transitions under existing semaphore.
- [ ] Stop ordinary CTRL/TEL during update; set all output slots to zero and do not restore them until locks are exited and fresh link state is observed.
- [ ] Intercept/reject generic SERIAL_CONTROL direct port access for the ESCBus UART and ignore baud/format changes from host packets.
- [ ] Run focused tests and FC compile checks; commit.

**Completion:** FC session is disarmed-only, single-owner, target-filtered and fail-closed.

---

### Task 6: Add custom SERIAL_CONTROL uploader and UID registry schema

**Files:**
- Create ESC `tools/escupdate/upload_serial_control.py`, `tools/escupdate/uid_registry.schema.json`, `tools/escupdate/test_uploader.py`, `tools/escupdate/README.md`
- Modify `tools/flash/stcgal_flash.py` only if UID capture can be added without changing erase/options behavior

**Interfaces:**
- Uploader input: validated BootApp image, trusted GCS link, UID registry selection. Output: progress and a result record with UID, service label, pictured motor, Node, image SHA256 and boot ABI.
- Registry entries include UID, service label, pictured motor, existing Node, firmware track and manual ISP provenance; schema starts empty and creates no fake UID values.

- [ ] Test bad HEX, missing/duplicate UID, label/Node mismatch, bounded retry, timeout, abort and dry-run no-port behavior.
- [ ] Implement upload handshake and bounded chunks through MAVLink `SERIAL_CONTROL`; no local UART/ISP operation.
- [ ] If ISP UID output is captured, test it from fixtures only; never run a flash operation. If UID cannot be collected safely, require manual registry entry from recorded ISP output.
- [ ] Run Python tests/lint; commit.

**Completion:** Host client validates target/image and remains safe in dry-run; no real port is opened.

---

### Task 7: Cross-repository verification and evidence review

**Files:** both repositories' protocol/build validators, plan/spec ledger and software-only evidence report

- [ ] Run ESC protocol and strict C90 tests, image validator, Bootloader/BootApp map checks and `tools/escbus/check_sync.py`.
- [ ] Run FC protocol/session tests and relevant build target. Record missing generated submodules/toolchain as blockers.
- [ ] Compare hashes of existing archived images before/after; require no change.
- [ ] Run `verify_direct_app.py`, `tools/am32_provenance.py --check`, and BootApp-specific checks; no weakening of existing DirectApp assertions.
- [ ] Review all diffs for gate bypass, raw SERIAL_CONTROL, generic broadcast of host bytes, settings-page writes and unbounded waits.
- [ ] Update AC evidence and ledger; commit by logical area with English conventional messages. Do not merge/push, flash or run motors.

**Completion:** All software-verifiable criteria have evidence; physical return path, ISP effects and hardware behavior are clearly marked unverified and remain separately authorized gates.

## Dependency Order

Task 1 → Task 2 → Task 3 → Task 4 → Task 5 → Task 6 → Task 7. Tasks 2 and 3 may share protocol interfaces only after Task 2 fixes exact signatures. Do not parallelize writes across repositories while the shared protocol contract is changing.
