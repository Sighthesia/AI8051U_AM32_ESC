# Spec Contract: G6 v2 software implementation

- **Created**: 2026-11-21
- **Status**: Software implementation and offline acceptance complete
- **Contract**: `firmware/Bootloader/G6_BYTE_CONTRACT_DRAFT.md` at `5cea569`, approved for coordinated software implementation and host tests.
- **Targets**: ESC `feat/am32-bootloader-passthrough`, FC `feat/escbus-fc`, uploader `feat/escupdate-host-uploader`.

## Core objective

Implement versioned firmware-update admission and image layout validation from uploader through FC and ESC, with executable interoperability evidence.

## Constraints

- Use `0xFF1000` as the current application origin. `0xFF3800` is for independent synthetic fixtures. Preserve the manifest address, settings and protected tail, DirectApp, Node IDs, service labels and 10% cap.
- Preserve AP_ESCBase UART ownership, disarmed/safety/E-stop/zero-output checks, six individually acknowledged locks and exact Node+UID targeting. Preserve existing compact isolation and fail-closed exit/recovery.
- Source edits, offline tests and isolated no-flash checks only. Do not access serial, network endpoints, or hardware during validation. Do not execute ISP, reset, jump, motor operation, or produce a deployable combined image. Use injected flash and transport for functional tests.
- Preserve the FC's untracked `.specs/2026-11-09-escbus-fc.md`. Keep one writer per worktree. Use the designated FC checkout and explicit paired sync.

## Acceptance

- [x] **AC-01** ESC validates the 16-byte image record, accepts only the 24-byte v2 manifest and the exact 14-byte ERASE. Reject incorrect origin, ABI or length before any durable callback and before state transition. Validate the record, reset target and image CRC before commit and at independent boot using host fixtures. Keep post-commit-write failures uncertain with no successful ACK or automatic replay.
- [x] **AC-02** FC validates v2 BEGIN before emitting locks, binds link and owner, and uses v2 results. v1 or malformed requests do not progress a v2 session. Typed transfers forward the validated declaration intact. Keep bounded timeout behavior and the six-node barrier.
- [x] **AC-03** Uploader obtains origin and ABI from validated image bytes, and sends ERASE only after a matching v2 BEGIN admission and completion through the injected MAVLink link. Reject incompatible version, reply, origin, layout and image fixtures. Preserve SERIAL3 preflight and dry-run behavior.
- [x] **AC-04** ESC and FC mirror protocol documentation and vectors byte-for-byte. Verify exact compatibility across the uploader, FC and ESC, including malformed/legacy lengths, short/oversize images, wrong identity, commit failure, and uncertainty handling. Report actual test and build scope.

## Offline acceptance evidence

- ESC `372b512`: nine strict update suites, 13,380 checks. The ERASE rejection tests assert unchanged state and durable callback counts. The commit-readback failure test asserts no success response and checks boot eligibility against the stored bytes. Run `python3 -B tools/escupdate/run_host_tests.py --strict`.
- FC `51cd96c294`: `./build-copter.sh` passed for the implementation. The synchronized corpus passes `python3 -B tools/escbus/test_fc.py` with 6,835 checks.
- Uploader `1c5aa30`: 73 uploader tests with pymavlink 2.4.50 and 48 HEX validation tests. Run `python3 -B -m unittest discover -s tools/escupdate -p 'test_*.py'` with pymavlink available and `python3 -B -m unittest discover -s firmware/DirectApp/tools -p 'test_image_manifest.py'` in the uploader worktree. Update planning now requires the v2 image record and opens no transport in dry-run mode.
- The synchronized ESC Bus corpus passes `python3 -B tools/escbus/run_host_tests.py --strict` with 1,068 protocol checks plus the UART ring and motor-state host regressions. Both `check_sync.py --other <paired-worktree>` runs pass against the 34-frame corpus.
- The offline interoperability probe fed the uploader's encoded BEGIN and ERASE into the actual FC parsers, passed the FC-encoded frame to the actual ESC parser and decoded a generated FC result with the uploader. This verifies those byte boundaries. Component tests exercise the state machines and invalid inputs. Physical transport and C251 target execution are pending.

Final application origin, complete C251 runtime, hardware verification and release remain open.
