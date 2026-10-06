# Task 6 Report: Image Profiles and Build Isolation

## Status

Implemented profile selection and production/service isolation. The checked-in
selector is production. Production keeps the KISS receiver and AM32 control
flow, while the reply function compiles to an empty body with no UART TX calls.
Service enables the addressed read-only reply path. Bench and full-bringup
are compatibility aliases that compile the same supported console capability;
runtime writes, motor test, telemetry, LED beacon, timing probe, and isolated
UART features remain disabled. `--list` and build output call these aliases out.

The profile helper temporarily selects a profile, builds both targets, copies
HEX files into `app/Objects/<profile>/`, removes default-path HEX files, restores
production, rebuilds it, and verifies the selector. Production archives retain
`AM32_AI8051U.hex` and `AM32_AI8051U_b.hex`; service archives use the profile
suffix and are accepted through `APP_HEX`. On any unsuccessful path the helper
restores the selector and removes both default-path HEX files. Direct `build-app.sh`
invocation refuses a non-production selector unless invoked by the helper.

Added `debug-uart-smoke.py` for node 1 or 2, with an optional wrong-node
silence check. It explicitly states that production should not answer.

## Verification

- `tools/build-profile.sh --list`: pass.
- `tools/build-profile.sh production`: A/B targets each 0 errors and 0 compiler
  `warning C`; 37 linker warnings per target; archived under
  `app/Objects/production/` using canonical `AM32_AI8051U.hex` and
  `AM32_AI8051U_b.hex` names; defaults rebuilt.
- `tools/build-profile.sh service`: A/B targets each 0 errors and 0 compiler
  `warning C`; 34 linker warnings per target; archived under
  `app/Objects/service/` as `AM32_AI8051U_service.hex` and
  `AM32_AI8051U_b_service.hex`; production defaults rebuilt.
- `python3 tools/verify-image-profile.py`: pass; selector production and all
  forbidden switches off.
- `python3 tools/verify-esc-build-contract.py --selftest`: pass; 21 mutations
  rejected, including production TX-path and profile switches.
- `python3 tools/verify-esc-build-contract.py --source-only`,
  `verify-esc-protocol.py`, `verify-app-project.py`, and
  `verify-isr-shared-state.py`: pass.
- Python byte-compilation, smoke-tool `--help`, shell syntax checks, and
  `git diff --check`: pass.
- `python3 tools/test-build-profile.py`: injected profile build, archive copy,
  selector-restore, and production build failures leave the selector on
  production and both default HEX files absent; success preserves A/B archives
  and rebuilt production defaults. Production archives are also checked for
  their canonical names.

Production builds report 37 linker warnings and `code=8876`; service builds
report 34 linker warnings and `code=9898`. Both profiles built A/B with
`0 Error(s)` and zero compiler `warning C`; remaining warnings are linker-level.

## Concerns

- The current checkout has no runtime-config, motor-test, isolated UART
  bring-up, LED beacon, or ISR timing-probe implementations. Their switches are
  hard-disabled in every profile. `bench` and `full-bringup` are console-only
  aliases and do not imply those unavailable capabilities.
- UART interaction was not tested on physical hardware. The smoke test is
  implemented but not run against a board.
- `docs/bringup/ai8051u-am32-validation.md` was already deleted in the worktree;
  it remains untouched and excluded from this commit. Existing
  `.superpowers/.../progress.md` changes are likewise excluded.
