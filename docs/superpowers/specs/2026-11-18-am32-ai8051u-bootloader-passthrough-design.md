# AI8051U AM32 Bootloader and Flight-Controller Firmware Passthrough

- **Date**: 2026-11-18, revised after independent audit
- **Status**: Implementation plan approved; Task 1 gates resolved (2026-11-19). Bootstrap settings preservation is **not possible** with the current tools, so a field-installable combined image is **blocked**. No firmware, ISP or hardware change has been made.
- **Repositories**: ESC `/home/Sighthesia/0_Files/Producing/Hardware/MCU/STC32/AI8051U_AM32_ESC`; FC `/home/Sighthesia/0_Files/Producing/Hardware/MCU/Infineon/ardupilot-escbus`, branch `feat/escbus-fc`

## Intent

Manually install an AI8051U-specific AM32 bootloader by STC ISP. Subsequent application firmware updates are initiated by a ground station over MAVLink `SERIAL_CONTROL`, then handled by the FC ESC driver and passed to one UID-selected ESC over the existing ESC Bus. No ESC Configurator dependency.

This is a software design and host-test task only: no flashing, serial-port access, ESC reset, throttle command, or motor operation. Any physical bus/electrical test needs separate authorization.

## User Decisions

- Bootloader bootstrap is manual STC ISP; subsequent **application** updates use FC passthrough.
- Reuse the existing FC/ESC bus, subject to source/electrical review. Use MAVLink `SERIAL_CONTROL` as the ground-station input, but never as an unguarded raw serial writer.
- Bootloader checks for a bounded UID-matched update handshake after reset. No persistent update flag is written to the application settings page.
- Use MCU UID for initial target identification. The 45° clockwise motor ray is the maintenance reference; the first motor encountered is label 1. Keep this maintenance label separate from the existing ESC Bus Node ID and pictured motor identity.
- Do not touch or replace existing archived HEX images. Keep DirectApp safety gates and 10% output cap unchanged.

## Selected Approach and Alternatives

1. **Manual ISP for every app update**: reuses the existing STC ROM ISP wrapper, but does not meet the requested FC passthrough. Retained for initial bootloader installation and recovery.
2. **Opaque `SERIAL_CONTROL` byte relay**: rejected. The stock GCS handler writes directly to a selected UART and can race or bypass AP_ESCBase's serial owner; broadcast opaque bytes can also reach non-target ESCs.
3. **Selected: guarded session through `SERIAL_CONTROL` + AP_ESCBase-owned parser + targeted ESC update frames**: the GCS handler routes only an authorized session request to AP_ESCBase; its worker is the only FC bus reader/writer. FC parses and re-frames approved messages, locks all ESCs individually into a disarmed maintenance state, then transfers to a single UID/Node target. No generic SERIAL_CONTROL writes to the ESCBus UART are allowed during this session.

## Verified Source Facts

### Bootloader / application

- Reference path: `ref/Icey7122_AM32_AI8051U/AM32_Bootloader_AI8051U`.
- Reference uses `USE_P11`, bit-banged 19.2 kbaud 8N1, app origin `0xFF1000`, `INTVECTOR(0x1000)`, and 512-byte IAP pages. The product netlist does not wire P1.1.
- Reference `checkForSignal()` / `receiveBuffer()` is not a safe bounded wait for an idle-high bus: the first start-bit wait has no timeout while `messagereceived==0`. It must be replaced with a timer-bounded receive state machine and deterministic fallback.
- Reference `jump()` checks the first byte of settings at `0xFFF800` for `0x01`; current product `eeprom.h` calls byte 0 `reserved_0`, and no code writes the required marker. Porting this behavior as-is can leave the ESC permanently in bootloader.
- Reference has `UPDATE_EEPROM_ENABLE=1`. `update_EEPROM()` writes 48 bytes to `0xFFF800`; `save_flash_nolib()` erases a full 512-byte page first. This would erase the remainder of the current settings. The port must remove this behavior; only the application owns the settings page.
- Reference app validity check only verifies reset opcode `0x02`, insufficient after a partial update. A bootloader-owned image commit record is required and must be written last.
- Current DirectApp begins at `0xFF0000` and has no `INTVECTOR(0x1000)`. Changing only the HEX origin is not valid. Build a separate C251 BootApp target and verify linker map, interrupt vectors, and Intel HEX.
- Reserve layout proposed for 64 KB flash:
  - Bootloader: `0xFF0000..0xFF0FFF` (including existing `devinfo` at `0xFF0FE0`, subject to actual size/map).
  - BootApp code: `0xFF1000..0xFFF5FF`.
  - Bootloader-owned manifest/commit page: `0xFFF600..0xFFF7FF`.
  - Existing application settings: `0xFFF800..0xFFFFFF`; never erase/write from bootloader.
- Reference bootloader has no verified open license in this checkout. The reference tree contains no `LICENSE`, `COPYING` or `NOTICE` file and no `SPDX`/copyright headers; its header names the AlkaMotors/AT32F421 lineage, and the sibling `ref/AM32-bootloader` is GPL-3.0, but the exact port's terms and commit are undeclared. Task 1 resolved this as **no code copy**. Keep `ref/` read-only; implement an independent adaptation and cite the source repository without copying.

### Bus / FC

- ESC product notes say P1.1 is not wired; P1.6 is CN3.2 RX and P1.7 is CN3.1 through BAT54. Current receive-only images leave P1.7 high impedance and do not transmit.
- Current UART config is `SCON=0xD0`, `USARTCR2=0x06` (8-O-1), with P1.6/P1.7 selected. FC link is configured for 500 kbaud 8-O-1.
- This link is not RS-485. The ESC netlist maps P1.7 through 33 Ω and BAT54 to shared CTRL_TX; FC netlist bridges A/B with R30. One selected ESC must be the only responder. Source review cannot prove electrical safety; keep physical use blocked pending separately authorized measurement.
- Current ESC parser only uses CTRL / compact CTRL; NODE management types are specified but not implemented. Current compact-only images cannot process a maintenance-lock message. A new BootApp runtime must parse normal CTRL and management/update messages in mutually exclusive states.
- FC `AP_ESCBase` owns the ESCBus UART in a worker. `GCS_MAVLINK::handle_serial_control()` normally exposes `SERIAL_CONTROL_SERIAL0..9` by calling `begin()` and `write()` on the port. Directly exposing the ESCBus port would race the worker and can reset parity. The custom session must be routed through AP_ESCBase; generic raw SERIAL_CONTROL writes to that device must be refused.
- STC official documentation identifies `CHIPID0..CHIPID6` as the globally unique MCU UID. Vendored `Stc8dProtocol` inherits `Stc15Protocol.erase_flash()` and extracts UID from the erase response; this is destructive ISP erase, not a read-only discovery operation. During manual ISP bootloader installation, record the UID returned in that install transaction; Bootloader HELLO must also read CHIPID0..6 and return it for confirmation.

### UID and maintenance numbering

From `AP_MotorsMatrix::setup_hexa_matrix(MOTOR_FRAME_TYPE_X)`, pictured motors are at these top-view angles, where positive angle increases clockwise with FRD +Y to vehicle right:

| Pictured motor / current Node | AP angle | Service label from the 45° clockwise start ray |
|---:|---:|---:|
| 1 | +90° | 1 |
| 2 | -90° / 270° | 4 |
| 3 | -30° / 330° | 5 |
| 4 | +150° | 2 |
| 5 | +30° | 6 |
| 6 | -150° / 210° | 3 |

Thus maintenance-label order maps to pictured motors `[1,4,6,2,3,5]`. An independent review proposed a different ordering, but it treated signed AP angles as counter-clockwise; with the repository's top-view FRD convention above, the order in this table follows directly. Preserve current Node n = pictured Motor n; service label is only an additional UID registry field. Confirm against physical silkscreen/photo before producing the registry.

## Task 1 Gate Findings (2026-11-19)

### Bootstrap settings: NO-GO

- **The ROM ISP install necessarily erases the settings page.** The vendored `stcgal` erase command is `0x03` plus one mode byte, with no address, length, page or range operand (`tools/flash/vendor/stcgal/protocols.py:1721-1750`). The normal programming flow and `-e/--erase` both call that same primitive (`frontend.py:163-178`). `--skip-options` only skips option bytes, not erase (`frontend.py:165-168`). The AI8051U model has 64 KiB code and 0 EEPROM (`models.py:52`), and the board requires the EEPROM region to be 0, so the settings page `0xFFF800..0xFFFFFF` is inside the erased code flash (`docs/FLASHING.md` §5). The supported wrapper also refuses images whose last byte reaches `0xFFF800` (`stcgal_flash.py:235-236`), so a combined image cannot carry the page even if its contents were known.
- **No read/backup path exists without hardware.** `stcgal` has no flash-read command; the UID arrives only in the destructive erase response and is printed only when option bytes are written, which the mandatory `--skip-options` suppresses. The running application exposes no settings channel: `PARAM_REQ/RSP` is not handled (`firmware/Src/escbus_app.c:451`; `docs/ESC_BUS_PROTOCOL.md:824`). The current 512 bytes therefore cannot be captured before the install.
- **Ruling: a field-installable combined bootstrap image is blocked.** Source, host-only simulators, unit tests, validators and map/HEX inspection may proceed, but no combined field image may be archived or installed. Bootloader code must never erase or write `0xFFF800..0xFFFFFF`.

Safe options are limited to: (S1) bench-only deterministic reprovision, only after an operator proves the page is the source-defined `BENCH` block; this is not a backup and loses tuned values; (S2) future read-only settings export over the ESC Bus plus an app-owned restore path, which needs protocol work and separately authorized hardware; (S3) operator reprovision from an authoritative record, which does not exist in this repository. Options rejected: putting settings in the ISP image, `stc-isp`/option-byte edits, and `--eeprom-image` workarounds. Details and evidence are in `docs/superpowers/ledger/2026-11-18-am32-bootloader-passthrough.md`.

### Reference license: NO CODE COPY

The reference tree `ref/Icey7122_AM32_AI8051U` has no license file and no SPDX/copyright markers. Its bootloader header names `https://github.com/AlkaMotors/AT32F421_AM32_Bootloader`; the sibling `ref/AM32-bootloader` is GPL-3.0 and this repository's `firmware/LICENSE` is GPL-3.0, but the exact port's license and commit are unproven. Do not copy reference source. Implement an independent adaptation from documented behavior and cite the repository path/URL. Reuse may be reconsidered only after a provenance review proves the applicable source and license.

## Goals

- Produce a separately archived manual-ISP bootloader image and a separate BootApp application build with complete provenance, map, HEX, source commit and SHA256.
- Bootstrap each ESC with a compatible BootApp in the same ISP installation flow; the current receive-only app cannot process MAINT_LOCK or UID update messages. Preserve/reprovision each ESC settings page; do not silently discard configuration. Task 1 resolved this as **blocked**: the ROM ISP erase clears the page and no non-hardware read/backup path exists (see “Task 1 Gate Findings”). A field-installable combined image is not permitted.
- Capture UID during the manual ISP bootloader-install session and verify it via bootloader HELLO; maintain an operator-reviewed registry `{UID, maintenance_label, pictured_motor, ESC_bus_node, firmware_track}`.
- Ground-station uploader uses `SERIAL_CONTROL` only as a guarded API. AP_ESCBase owns UART session, framing, retries, timeouts and replies.
- FC requires Disarmed state and safety gate; it sends MAINT_LOCK individually to all six ESCs and requires all ACKs before target entry. All motors are forced to zero. During transfer, non-target ESCs remain locked and silent; the FC parses and re-frames approved update messages rather than broadcasting opaque host bytes. If any ESC cannot lock, abort before target reset or erase.
- Bootloader uses the production UART route at existing 500 kbaud 8-O-1 (proposed UART1 P1.6 RX / P1.7 TX through diode); do not reuse reference 19.2 kbit/s P1.1 mode. Confirm clock/pin mux/drive mode from board manual and netlist. If return path is unsafe, stop and request hardware/transport redesign; do not claim ACK-capable passthrough.
- Update messages are explicitly typed, addressed, bounded and CRC-checked. App code range is `0xFF1000..0xFFF5FF`; manifest page is `0xFFF600..0xFFF7FF`; settings remain `0xFFF800..0xFFFFFF`.
- Bootloader removes the settings-byte `0x01` jump prerequisite and `UPDATE_EEPROM_ENABLE`. It checks a dedicated manifest `{magic, boot ABI, image length, CRC32}` and verifies the complete app image before jump. Clear the manifest before the first app erase; commit it last after full readback/CRC verification. Missing/torn/mismatching manifest means stay in loader, never run partial app.
- Bound every IAP operation to the app range, enforce 512-byte page boundaries, implement actual full-range ERASE_APP, and reject writes to bootloader, manifest (except the dedicated commit routine), and settings pages.
- Port the product's CHIPID18/CHIPID24 trim sequence into the bootloader and derive IAP_TPS from the actual clock. Do not reuse reference PLL/IRC configuration or hard-coded assumptions without verifying 40 MHz and UART error budget.
- Update-mode timeout/link loss leaves outputs zero and all maintenance locks asserted until explicit safe exit/reboot; normal output is not restored implicitly. Preserve the existing 10% cap and DirectApp gates.

## Required Protocol / Entry Flow (proposal)

1. **Bootstrap / enrollment**: Manual ISP installs a combined image containing the bootloader, a compatible BootApp, and a valid initial manifest. The ISP transaction erases the whole 64 KB code flash, including the `0xFFF800` settings page; Task 1 confirmed that no read/backup path exists, so this flow is **blocked for deployment**. Do not archive or install a field combined image; only source/host-only work may proceed. Bench-only deterministic reprovision is possible only with explicit operator confirmation and is not a backup. Record each UID from the destructive ISP install response and verify via BootApp HELLO; current stcgal does not print that UID under `--skip-options`, so enrollment remains manual or separately authorized. Build per-Node BootApp variants so the existing pictured-motor Node mapping remains unchanged.
2. **Discovery and lock**: FC queries each configured Node, verifies HELLO UID equals the reviewed registry entry, then sends MAINT_LOCK individually. BootApp forces throttle to zero, disarms, stops normal CTRL application and ACKs. No simultaneous broadcast replies. If any of six nodes does not ACK, abort the update before target reset or erase.
3. **Target entry**: FC sends ENTER carrying target UID, target Node and fresh nonce. Target app sets outputs zero and performs software reset to user bootloader. Exact `IAP_CONTR` / `SWBS=0` semantics must be confirmed from the AI8051U manual; if software reset cannot be verified, phase one requires operator power-cycle of the selected ESC rather than assumed behavior.
4. **Boot window**: Loader listens for a bounded UID+nonce HELLO/ENTER window using a timer-based state machine. Other five locked nodes remain silent. If no handshake arrives and a valid committed app exists, run the app; if no valid manifest exists, stay in loader and wait. The RX parser must time out even when the bus is idle high and no start bit arrives.
5. **Transfer**: FC worker sends target-addressed frames with protocol, Node, UID/session binding, sequence, offset, length and CRC. Keep payload ≤ ESCBus max 32 bytes. Commands: INFO, ENTER, MAINT_LOCK/ACK, ERASE_APP, DATA, VERIFY, RUN, ABORT, MAINT_EXIT. Data writes only within app code range. FC validates host-session messages and re-encodes Bus frames; generic raw SERIAL_CONTROL writes to the ESC UART are rejected.
6. **Commit/run**: Loader erases app pages only after the manifest is invalidated; writes and readback-verifies the complete app image; writes `{magic, boot ABI, length, CRC32}` to manifest page last; verifies manifest; only then acknowledges VERIFY/RUN. FC keeps all six ESCs locked/disarmed and outputs zero until explicit maintenance exit and a fresh normal-link handshake.

## SERIAL_CONTROL Ownership

- `SERIAL_CONTROL` is used as the ground-station-to-FC request/reply container only.
- The generic `GCS_MAVLINK::handle_serial_control()` path must be modified to reject direct writes/configuration changes to the ESCBus UART. It dispatches a narrowly defined update-session request to AP_ESCBase.
- AP_ESCBase's worker is the sole owner of ESCBus UART reads, writes, baud and parity throughout the update. Do not call `UARTDriver::begin()` from the MAVLink thread.
- One GCS link/system/component owns a session at a time; stale owner, bad nonce, overlapping session or disarm-state violation aborts. Link loss times out to all-node maintenance-locked, zero-output state.
- MAVLink `SERIAL_CONTROL` is not cryptographic authentication. Require an explicitly trusted GCS and document this limitation; a signed image/authenticity design is a separate decision.

## Approaches Considered

1. **Reference bootloader minimally patched**: rejected as-is due settings erase/marker behavior, unbounded bus wait, no UID targeting, incomplete app integrity check and incompatible P1.1/19.2 kbit/s route.
2. **Independent target-specific loader port based on documented protocol concepts**: selected for implementation, subject to license review. Keep reference tree read-only and do not copy code until its license is established.
3. **Do not proceed with FC passthrough until hardware redesign**: fallback if the shared diode return cannot safely support one selected responder. Do not silently change to an opaque broadcast relay.

## Acceptance Criteria

- **AC-01**: Host-only simulator covers UID mismatch, HELLO/ENTER timeout, non-target silence, MAINT_LOCK sequencing, duplicate/out-of-order chunks, retry, 512-byte erase boundaries, manifest torn-write, settings-page protection, verify, ABORT, RUN and timeout. No tests open a real port.
- **AC-02**: HEX validator checks Intel HEX checksums, relocation/vector ABI, app range `<0xFFF600`, max size and SHA256; rejects wrong base, invalid vector, unsupported overlap/gaps, manifest/settings overwrite and unapproved hash.
- **AC-03**: FC/ESC tests prove all six locked before transfer, exactly one UID/Node target responds, others ignore update and control messages, and timeout/error never restores output.
- **AC-04**: FC accepts update only while Disarmed/safety gate allows; generic SERIAL_CONTROL cannot write ESC UART; AP_ESCBase owns the bus and UART configuration through the session.
- **AC-05**: BootApp profile builds with C251 `INTVECTOR(0x1000)`; map and HEX prove bootloader fit below `0xFF1000`, app fits before `0xFFF600`, manifest/settings are reserved; existing DirectApp checks remain strict.
- **AC-06**: UID map and maintenance labels are reviewed and stable; label order `[1,4,6,2,3,5]` remains separate from Node ID and pictured motor.
- **AC-07**: Shared protocol docs/vectors are byte-identical across repos; `tools/escbus/check_sync.py` passes; new images have unique archive path, build log, source commit, patch and SHA256.
- **AC-08**: No flash tool is invoked with `--run`, no serial hardware is opened, no ESC is reset, and no motor command is sent during implementation. Any physical test is separately authorized.

## Safety / Deployment Gates

- **Electrical return gate**: The bus return is a diode-OR net and R30 bridges FC TX/RX; source review cannot establish contention current or valid ACK margin. Physical transfer is blocked until separately authorized scope/level measurement confirms the selected ESC can respond while FC releases the line and all other ESCs stay silent. If not confirmed, stop and redesign hardware.
- **Flash/settings gate — RESOLVED, NO-GO (2026-11-19)**: STC ROM ISP via the vendored stcgal erases the whole 64 KB code flash, which contains `0xFFF800..0xFFFFFF`; `--skip-options` only skips option bytes. stcgal has no read/backup path, and the application exposes no settings channel, so the current 512 bytes cannot be preserved without hardware. A field-installable combined image is **blocked**; only source, host simulators, validators and other non-field artifacts may be produced. Safe options and evidence: `docs/superpowers/ledger/2026-11-18-am32-bootloader-passthrough.md`. Never write or erase the settings page from bootloader code.
- **Single-bank recovery**: Manifest commit protects against booting an interrupted app, but bootloader damage still requires manual STC ISP recovery.
- **Reset gate**: Verify software reset register behavior. If unresolved, require manual selected-ESC power cycle during the first update implementation.
- **License gate — RESOLVED, NO COPY (2026-11-19)**: `ref/Icey7122_AM32_AI8051U` has no LICENSE/COPYING/NOTICE and no SPDX/copyright headers; its header names the AlkaMotors lineage and the sibling `ref/AM32-bootloader` is GPL-3.0, but the port's own terms are undeclared. Do not copy reference code; implement independent source and cite the repository URL. Revisit only if a provenance review proves license/commit coverage.

## Implementation Sequence (only after explicit approval)

1. Verify source license, STC manual facts, ISP erase/settings semantics and netlist/electrical pin direction. Build a separate bounded Bootloader image and host-test frame parser/IAP range logic.
2. Build combined bootstrap image (Bootloader + per-Node BootApp + initial manifest), including safe settings preservation/reprovision. Validate map, `INTVECTOR`, HEX and provenance.
3. Add mirrored ESCBus maintenance/update contract, generated vectors and strict host tests. Add BootApp maintenance-lock and UID HELLO; keep all six locked during session.
4. Add AP_ESCBase-owned update state/session and guarded `SERIAL_CONTROL` dispatch; generic port writes rejected. Add host uploader, UID registry and simulated multi-node transport tests.
5. Run ESC C251/FC builds, `verify_direct_app.py` plus BootApp-specific checks, strict protocol tests and `check_sync.py`. Inspect exact diffs and hashes. No hardware operations.

## Verification Log

- [x] Read both repositories' AGENTS.md, branches, bootloader source, C251 project, DirectApp, STC ISP wrapper, AP_ESCBase and GCS SERIAL_CONTROL.
- [x] DeepSeek-fast audit completed; no files/hardware touched. Incorporated boot-marker/settings erase, incomplete-image boot, broadcast relay, reset parser, clock, IAP upper-bound, UART ownership, UID enrollment and boot profile findings.
- [x] Independently verified service label order `[1,4,6,2,3,5]` from AP motor angle table and stated top-view FRD convention; the audit's alternative ordering used the opposite angle sense.
- [x] User selected ISP bootstrap, FC passthrough, SERIAL_CONTROL API, existing bus, UID target and bounded post-reset handshake.
- [x] Task 1 (2026-11-19): traced the vendored stcgal AI8051U ISP path; confirmed the whole-64 KB erase includes the settings page, no read/backup path exists, and the combined field image is blocked. Evidence: `docs/superpowers/ledger/2026-11-18-am32-bootloader-passthrough.md`.
- [x] Task 1 (2026-11-19): confirmed the reference bootloader has no declared license; no code copy.
- [ ] User reviews and explicitly approves this revised v2 design.
- [ ] Create implementation plan after approval; implement only approved scope.
- [ ] Run host/static/build tests; hardware remains untouched.
