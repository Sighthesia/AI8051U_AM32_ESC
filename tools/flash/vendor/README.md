# Vendored dependencies for `tools/flash/stcgal_flash.py`

This directory exists so the flashing tool runs from a checkout of this
repository on any machine with a stock Python 3 and a USB-serial adapter.  No
`pip install`, no virtualenv, no patching of a system package.

| Directory | Version | Licence | Source |
|---|---|---|---|
| `stcgal/` | 1.10 + local patches (see below) | MIT | https://github.com/grigorig/stcgal |
| `tqdm/` | 4.70.1 | MPL-2.0 / MIT | https://github.com/tqdm/tqdm |
| `serial/` | pyserial 3.5 | BSD-3-Clause | https://github.com/pyserial/pyserial |

`*-METADATA.txt` are the original wheel metadata files, kept so the licence and
version of each vendored package stay checkable without network access.

Nothing here is imported by the firmware build.  These are host-side Python
packages only; Keil/C251 never sees them.

## Why stcgal is vendored instead of installed

Upstream stcgal 1.10 has **no AI8051U entry**.  A stock installation cannot
even print the chip identity, because its "unknown model" fallback constructs
the 8-field `MCUModel` namedtuple from 5 arguments:

```
WARNING: Unknown model 78B4!
Unexpected error: MCUModel.__new__() missing 3 required positional
arguments: 'iap', 'calibrate', and 'mcs251'
```

The vendored copy carries four edits, each marked in place with a comment:

| File | Edit | Reason |
|---|---|---|
| `models.py` | `AI8051U-34K64`, magic `0x78B4`, 64 KB code, `iap=True`, `mcs251=True` | model lookup; `mcs251=True` also makes stcgal reject a HEX without a type-04 record |
| `protocols.py` | auto-detect `AI8051U` -> `stc8d` | selects the STC32 / MCS-251 handler |
| `protocols.py` | UNKNOWN fallback supplies all namedtuple fields | keeps the tool honest for future unknown parts |
| `frontend.py` | `--skip-options` | option/fuse bytes are **not** written; their AI8051U meaning is unverified |

`tools/flash/stcgal_flash.py` re-checks all four on every run and refuses to
flash if any is missing, so a half-copied vendor tree cannot silently produce a
wrong image.

Reference: https://github.com/grigorig/stcgal (issue #117, still open); the
magic value was cross-checked against https://github.com/cx693/StcFlash .

## Updating

```fish
# in a scratch venv
python3 -m venv /tmp/stcgal-update
/tmp/stcgal-update/bin/pip install stcgal tqdm pyserial
# copy the three package directories over tools/flash/vendor/, re-apply the
# four edits above, then run: python3 tools/flash/stcgal_flash.py --selftest
```
