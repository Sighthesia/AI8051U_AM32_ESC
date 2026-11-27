---
name: escupdate-contract
description: Project-specific ESC update contract traps and dry-run verification rules.
---

## Wire Versus Task-2 Sequence Numbers

- **Symptom**: protocol vectors and FC wire frames start `MAINT_DATA.sequence` at 1, while the original C90 Task-2 session state starts its internal `next_sequence` at 0.
- **Cause**: the semantic session predates the mirrored wire contract; treating the two fields as identical makes the first documented DATA block fail closed as `ERR_SEQUENCE`.
- **Rule**: keep the existing internal host model stable until all fixtures are migrated; translate at the adapter boundary (`wire 1..N` to internal `0..N-1`) and reject wire sequence 0. ACK `series` echoes the wire sequence low byte.
- **Evidence**: `tools/escupdate/run_host_tests.py --strict` passes 322 adapter checks after the boundary translation; shared docs and vectors remain sequence-1 based.
- **Deployment boundary**: the adapter is host-only until BootApp `.uvproj`, UART dispatch, safe-output callbacks and real IAP callbacks are integrated and independently reviewed.

## Dry-Run Uploader Boundary

- The host planner must import `firmware/DirectApp/tools/image_manifest.py`; do not create another HEX parser.
- Registry entries require manually recorded UID/provenance and exact label/motor/Node mapping. Empty registry means no selectable target.
- `--dry-run` reports `transport_opened=false` and `isp_called=false`. Exercise updater transport with injected in-memory links for offline acceptance.

## Bound Transfer Fixtures

- After ERASE, assert admission before entering a DATA loop. Stop the fixture on a failed transition or unchanged offset and cap the number of iterations.
- The G6 v2 migration exposed a loop in `test_escupdate_protocol.c` when a legacy ERASE fixture was refused and `received` never advanced. The bounded loop in `372b512` passed the strict update suite with 13,380 checks. Limit host test runtime and diagnostic output during protocol migrations.
