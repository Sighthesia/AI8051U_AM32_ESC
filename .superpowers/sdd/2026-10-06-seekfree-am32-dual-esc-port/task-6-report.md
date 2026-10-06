# Task 6 Report: Image Profiles and Build Isolation

## Status

Implemented profile selection and production/service isolation. The checked-in
selector is production. Production keeps the KISS receiver and AM32 control
flow, while the reply function compiles to an empty body with no UART TX calls.
Service enables the addressed read-only reply path. Bench and full-bringup
profiles are separately named artifacts but currently compile the same
supported console capability; unsupported write, motor-test, telemetry, LED,
and isolated-UART features remain disabled.

The profile helper temporarily selects a profile, builds both targets, copies
HEX files into `app/Objects/<profile>/`, removes default-path HEX files, restores
production, rebuilds it, and verifies the selector. Direct `build-app.sh`
invocation refuses a non-production selector unless invoked by the helper.

Added `debug-uart-smoke.py` for node 1 or 2, with an optional wrong-node
silence check. It explicitly states that production should not answer.

## Verification

- `tools/build-profile.sh --list`: pass.
- `tools/build-profile.sh production`: A/B targets each 0 errors; archived under
  `app/Objects/production/`; production defaults rebuilt.
- `tools/build-profile.sh service`: A/B targets each 0 errors; archived under
  `app/Objects/service/`; production defaults rebuilt.
- `python3 tools/verify-image-profile.py`: pass; selector production and all
  forbidden switches off.
- `python3 tools/verify-esc-build-contract.py --selftest`: pass; 23 mutations
  rejected, including production TX-path and profile switches.
- `python3 tools/verify-esc-build-contract.py --source-only`,
  `verify-esc-protocol.py`, `verify-app-project.py`, and
  `verify-isr-shared-state.py`: pass.
- Python byte-compilation, smoke-tool `--help`, shell syntax checks, and
  `git diff --check`: pass.

Production builds report 38 linker warnings and `code=8876`; service builds
report 34 linker warnings and `code=9898`. No build reported errors. The C251
warning-category gate was not run against preserved per-target build logs.

## Concerns

- The current checkout has no runtime-config, motor-test, isolated UART
  bring-up, LED beacon, or ISR timing-probe implementations. Their switches are
  therefore hard-disabled in every profile. `bench` and `full-bringup` are
  currently console-only aliases in capability, not implementations of the
  older promised bench/beacon features.
- UART interaction was not tested on physical hardware. The smoke test is
  implemented but not run against a board.
- `docs/bringup/ai8051u-am32-validation.md` was already deleted in the worktree;
  it remains untouched and excluded from this commit. Existing
  `.superpowers/.../progress.md` changes are likewise excluded.
