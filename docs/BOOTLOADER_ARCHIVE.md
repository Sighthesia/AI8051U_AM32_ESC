# Bootloader archive (2026-11)

The AI8051U ESC bootloader is **paused as a delivery mechanism**. The
field-update chain was never completed on hardware, so the deployed firmware is
built per node with a compile-time address and flashed over ISP. The loader
stays in the image only as a boot shim. This note records what was proven, what
was ruled out, and what a future attempt must not repeat.

## Status

Proven on the UluluDriveDayun bench:

- ISP install of a merged image
  (`firmware/release/nodeN/install_nodeN.hex`, loader + BootApp + committed
  manifest, from `build_release_images.py --node N`).
- Loader entry without a power cycle: after an accepted ENTER the BootApp writes
  the 18-byte hand-off mailbox and soft-resets into the loader
  (`firmware/Src/escbus_app.c`, `bootloader_handoff_mailbox.c`).
- Maintenance `LOCK` / `HELLO` / `ENTER`.
- `ERASE` of 81 pages with per-page progress.
- `DATA` 1309 / 1309 chunks.
- A per-node fixed identity answering maintenance frames with no `ASSIGN`.

Never proven:

- `VERIFY` never returned a reply, so no image ever committed through the
  update path.
- After the failed session the node stopped answering, including broadcast
  provisioning. A real full power cycle, an ISP re-flash of the merged image,
  and erasing the EEPROM data area through STC-ISP each changed nothing.

The working pieces therefore do not add up to a usable field update, and every
later bench cycle reproduced the silent node instead of narrowing the cause.

## Measured evidence that bounded the fault

- **The flight controller transmits.** `PRT13_IN = 0x101` (RX and TX idle
  high), `PRT13_CFG = 0x6A`; scope C1 on the FC TX pin shows `3.39 Vpp` at
  `250 kHz`, a full-swing UART stream.
- **The ESC never transmits.** Scope C2 on the ESC TX pin shows `0.32 Vpp`,
  idle high (MAX 3.40 V, MIN 3.08 V): crosstalk only, no frame leaves the ESC.
- **The ESC does receive.** A bench loader blinks the lamp from the receive
  path at ~7.6 Hz whenever any byte arrives.
- **Baud and port agree.** `SERIAL3_BAUD=500` (500 kbaud) matches
  `SERIAL3_PROTOCOL=52` (`SerialProtocol_ESCBase`).
- **The option bytes are right.** IRC 40.000 MHz, 44 K EEPROM. 44 K puts the
  data area base at `0xFF5000`, so the IAP offsets match `APP_ORIGIN`.

## The two candidates a future attempt must separate

1. **Frames arrive but never decode** — framing, CRC, version or the address
   filter/self-drop rejects every request before the typed gate sees it.
2. **A frame decodes but the ESC's transmit path never emits an answer** — UART
   TX, ACK encode or the drain/hand-off order is at fault.

The instrument already exists: the bench lamp in
`firmware/Bootloader/Src/bootloader_target_main.c` (commits `fdc1869`,
`00e9164`). On `P4.1`, steady = no byte ever arrived; ~7.6 Hz = bytes arrive;
~30 Hz = at least one frame decoded, so the missing answer is a TX fault. On
this bench the lamp blinked at ~7.6 Hz, so the fault is candidate 1 or 2, not
the harness. A future attempt must add a counter or lamp state that separates
"frame decoded" from "reply queued/drained" before changing code.

## What the deployed firmware is now

- One image per node, built with `ESCBUS_FIXED_NODE=n` (commit `0fb7f0f`). The
  node answers as `n` from reset and never reads the identity page.
- Flashed per node over ISP. The `--node N` build also produces the merged
  `install_nodeN.hex` with a committed manifest.
- `BOOT_WINDOW_TIMEOUT_US = 2000000` (2 s), a boot-shim delay only. A committed
  manifest hands control to the BootApp; a missing, pending or invalid one
  keeps the node in the loader.
- The loader is a boot shim, not a field-update path. The host updater's target
  list is the hand-edited `tools/escupdate/node_map.json` in the escupdate-tools
  repository; its upload path is retired.

## How to resume

Branches and commits:

- ESC firmware: `feat/am32-bootloader-passthrough`, tag
  `archive/bootloader-2026-11`. Key commits: `0fb7f0f` fixed node, `fdc1869` /
  `00e9164` receive/decode lamp, `0e5a9c8` VERIFY answer marker, `34f9994` TX
  drain before hand-off, `0f7f064` release refresh.
- Host tooling: `feat/escupdate-host-uploader` in the escupdate-tools
  repository (`138b44c` fixed-node map and uploader target list).

Build and test (from the ESC repository root):

```sh
python3 -B firmware/Bootloader/tools/build_release_images.py
python3 -B firmware/Bootloader/tools/build_release_images.py --node N
python3 -B tools/escupdate/run_host_tests.py
python3 -B tools/escupdate/check_layout_constants.py
python3 -B firmware/Bootloader/tools/verify_bootloader_validation.py
python3 -B firmware/Bootloader/tools/test_verify_boot_profiles.py
python3 -B firmware/DirectApp/tools/test_image_manifest.py
```

Hard constraints:

- The loader must stay below `0xFF5000` (the 20,480-byte loader window);
  `build_release_images.py` rejects an image whose highest byte reaches the
  application origin.
- The C251 stack is fixed at 256 bytes (`?STACK = 0x100`). The loader links no
  startup of its own, so declaring a larger segment changes the map but not the
  image; keep every maintenance chain under that budget.
- Do not write `0xFFFA00`. The identity page is not part of this design any
  more; an IAP erase there stopped the part until a power cycle.
