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

### Task 2: Host-testable update framing, session state, and image validation

**Files:**
- Create ESC `firmware/Inc/escupdate_protocol.h`, `firmware/Src/escupdate_protocol.c`
- Create ESC `tools/escupdate/test_escupdate_protocol.c`, `tools/escupdate/run_host_tests.py`
- Create ESC `firmware/DirectApp/tools/image_manifest.py`, `firmware/DirectApp/tools/test_image_manifest.py`
- Modify ESC `firmware/Inc/targets.h` only for default-off feature guards

**Interfaces:**
- Pure C90 APIs: `escupdate_encode_frame`, `escupdate_decode_frame`, `escupdate_session_accept`, `escupdate_manifest_encode`, `escupdate_manifest_validate`.
- Frame handshake carries protocol, command, destination Node, 7-byte UID, 4-byte nonce and CRC16. Successful HELLO returns short session token. Data frames carry type, Node, token, sequence, 24-bit app offset, length, up to 22 data bytes and CRC16 within 32-byte payload.
- Python APIs: `validate_bootapp_hex(path)`, `build_manifest(image_bytes)`, `relocate_bootapp_hex(input, output)`; no serial I/O.

- [ ] Write failing C tests for frame CRC/length, UID/Node mismatch, stale nonce/token, duplicate/out-of-order chunks, maintenance lock, target-only replies, and fail-closed transitions.
- [ ] Write failing Python tests for Intel HEX checksum, relocation/vector, app upper bound `0xFFF600`, settings/manifest rejection, max size and deterministic SHA256/CRC32.
- [ ] Implement pure parsers/state logic, no UART/IAP/motor globals.
- [ ] Implement structured HEX relocation using Intel HEX records, not string replacement.
- [ ] Run strict host tests (`-std=c90 -Wall -Wextra -Werror -Wconversion`) and Python tests; commit.

**Completion:** All protocol/image policy tests pass without opening a port.

---

### Task 3: Separate C251 Bootloader and BootApp builds

**Files:**
- Create ESC `firmware/Bootloader/AI8051U_Bootloader.uvproj`, `firmware/Bootloader/Src/bootloader_main.c`, `firmware/Bootloader/Src/bootloader_iap.c`, `firmware/Bootloader/Inc/bootloader_protocol.h`
- Create ESC `firmware/BootApp/AI8051U_BootApp.uvproj` and BootApp-specific target/config/startup glue
- Create build/map/HEX validators under `firmware/Bootloader/tools/`
- Modify existing DirectApp files only when the separate target can share code without changing DirectApp behavior

**Interfaces:**
- IAP API: `iap_erase_app`, `iap_write_chunk`, `iap_read_crc`, `manifest_invalidate`, `manifest_commit`, `manifest_valid`.
- Bootloader identity from `CHIPID0..6`; BootApp management callbacks force zero/disarmed and gate all normal control during MAINT_LOCK.
- BootApp C251 target uses `INTVECTOR(0x1000)` and linker reservation through settings page; DirectApp remains at `0xFF0000`.

- [ ] Add host IAP model tests for 512-byte boundaries, lower/upper address bounds, settings rejection, manifest invalidation before erase, torn manifest, CRC mismatch and commit-last.
- [ ] Add BootApp project profile and validator; tests assert reset/vector at `0xFF1000`, vectors relocated, app ends before `0xFFF600`, and original DirectApp retains origin/vector configuration.
- [ ] Implement bounded deadline-based boot window. Idle-high with no start bit must time out; valid manifest boots app; invalid/missing manifest stays in loader.
- [ ] Remove settings-byte `0x01` jump rule and `UPDATE_EEPROM_ENABLE`; settings page remains app-owned.
- [ ] Implement product CHIPID trim and derived `IAP_TPS`; static tests compare clock and UART setup against DirectApp settings.
- [ ] Build through Keil/Wine in no-flash mode where available; inspect map/HEX and existing static checks. Record unavailable toolchain/source license as a blocker.
- [ ] Commit separate targets and validators; do not create/install a combined field image unless Task 1 settings gate passes.

**Completion:** Separate Bootloader/BootApp source and build checks prove vector, memory and manifest bounds; no hardware use.

---

### Task 4: Extend and synchronize the ESC Bus maintenance contract

**Files:**
- Modify ESC `firmware/Inc/escbus.h`, `firmware/Src/escbus.c`, `firmware/Src/escbus_app.c`, `docs/ESC_BUS_PROTOCOL.md`, `tools/escbus/gen_vectors.py`, `tools/escbus/test_escbus.c`
- Modify FC mirror `libraries/AP_ESCBase/ESCBase_Protocol.h`, `libraries/AP_ESCBase/tests/test_protocol.cpp`, `docs/ESC_BUS_PROTOCOL.md`, `tools/escbus/gen_vectors.py`

**Interfaces:**
- Maintenance messages are distinct from CTRL/compact CTRL; HELLO/ENTER target by Node+UID, data uses session token and short chunks, and only the target replies.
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
