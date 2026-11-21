# ESC update tooling

`upload_serial_control.py` has two modes:

- **Dry run** (explicit `--dry-run`; never opens a transport): validate an
  experimental BootApp HEX, check an operator-maintained UID registry, and
  print a deterministic update plan. It never opens a serial port, calls ISP,
  resets a device, or writes Flash.
- **Live typed upload** (`--live`, explicit opt-in): after a mandatory
  `SERIAL3_PROTOCOL` preflight, send only the flight controller's bounded
  `SERIAL_CONTROL` update requests over MAVLink. This is still software-only
  work; no physical ESC Bus, FC transfer, reset or ESC-side update path has
  been validated.

## Dry run

```sh
python3 tools/escupdate/upload_serial_control.py --dry-run \
  --image firmware/BootApp/Objects/BootApp/AI8051U_BootApp.hex \
  --registry tools/escupdate/uid_registry.json --uid 11223344556677
```

A registry entry is not created from an image or a guessed UID; it must contain
the manually recorded seven-byte MCU UID, service label, pictured motor,
existing ESC Bus Node, firmware track, and ISP provenance. The label order is
fixed as `1,4,6,2,3,5` for pictured motors. Node IDs remain the pictured motor
numbers. The output plan is review evidence only and is not a flash
authorization or a hardware compatibility result.

The `attempts` and `timeout_ms` fields in the dry-run actions are planning
annotations for the expected ESC-side sequence. They are not the live retry
policy: the live client sends every ERASE/DATA/VERIFY/RUN request at most once.

The registry schema is intentionally empty in this repository. Populate it only
from separately authorized, manually recorded ISP/HELLO evidence. No real UID
entry is checked in.

## Live typed upload

**This is not hardware authorization.** The physical return path, settings
preservation and ESC-side update gates remain separate. A successful
software-only run of this client is not evidence that a physical transfer is
safe; do not run `--live` against hardware until those gates are separately
resolved.

`--live` requires an explicit MAVLink connection string and `--device 103`
(`SERIAL_CONTROL_SERIAL3`). SERIAL3 is the product's ESCBus port and must be
configured with `SERIAL3_PROTOCOL=52` (`SerialProtocol_ESCBase`). The client
rejects every other `SERIAL_CONTROL` device before it opens the link: other
devices are not owned by the typed AP_ESCBase handler and would fall through
the FC's generic raw-write path. `--device` is not a raw serial tunnel
selector.

The live-only dependency is pinned separately so the default planner and the
host tests stay dependency-free:

```sh
python3 -m pip install -r tools/escupdate/requirements-live.txt
```

### SERIAL3_PROTOCOL preflight

After the heartbeat resolves the target FC and before the first
`SERIAL_CONTROL` request, the client sends a `PARAM_REQUEST_READ` for
`SERIAL3_PROTOCOL` over the same MAVLink link. It accepts only a `PARAM_VALUE`
from the target system and component whose numeric value is exactly `52`
(`SerialProtocol_ESCBase`).

If the parameter is missing, the reply times out, the value is not numeric or
not 52, or the reply comes from any other source, the client fails closed: it
closes the link and exits without sending any `SERIAL_CONTROL` request,
including BEGIN. There is no flag or environment override; a device number
alone is not evidence that the port is configured for ESCBase.

Example:

```sh
python3 tools/escupdate/upload_serial_control.py --live \
  --connect 'udp:127.0.0.1:14550' --device 103 \
  --image firmware/BootApp/Objects/BootApp/AI8051U_BootApp.hex \
  --registry tools/escupdate/uid_registry.json --uid 11223344556677
```

The client targets the first FC heartbeat from component 1 (or the explicit
`--target-system`/`--target-component`). Its own source system/component become
the FC session owner, so changing them changes the owner identity.

### Wire contract used

Every request is sent with `flags=0`, `baudrate=0` and `timeout=0`; the FC
rejects any other value.

| Request | Payload length | Body |
|---|---:|---|
| Session BEGIN / ABORT / EXIT | 9 | command, node, UID[7] |
| ERASE | 17 | versioned `0x01E1` envelope, image length, image CRC32 |
| DATA | 18..39 | versioned `0x01E1` envelope, sequence, offset, chunk length, chunk (max 22) |
| VERIFY / RUN | 11 | versioned `0x01E1` envelope, no body |

DATA wire sequence starts at 1 and advances once per 22-byte chunk. Offsets are
app-relative and start at 0. The client checks the image with the shared BootApp
HEX validator, derives the CRC32 from the validated image bytes, and validates
the registry's label/motor/node mapping before sending anything.

Every accepted request produces a reply-flagged `SERIAL_CONTROL` message with
the echoed device and a fixed 20-byte result payload beginning with the
little-endian word `0x01E2`. The client accepts a result only when the device,
reply flag, source system/component, magic, command, node, UID, sequence,
offset and length all match the request. Status values are:

| Value | Status | Meaning |
|---:|---|---|
| 0 | `QUEUED` | Admitted; **not** durable completion |
| 1 | `COMPLETED` | Terminal durable result for that command |
| 2 | `REJECTED` | Terminal refusal |
| 3 | `FAILED` | Terminal failure with the ESC status byte |
| 4 | `TIMEOUT` | Terminal bounded timeout |
| 5 | `ABORTED` | Terminal fail-closed abort |

The client requires the `QUEUED` event before trusting a terminal accepted
result, but it never treats `QUEUED` as completion. It drains stale replies
before each request, skips foreign/mismatched replies, and waits through a
bounded per-command deadline (begin 5 s, ERASE 6 s, DATA 2 s, VERIFY 6 s, RUN
2 s, ABORT 2 s by default). These are larger than the FC's own admission and
transfer windows, so a reachable FC reports its own terminal result first.

### Fail-closed behavior

- Only `SERIAL_CONTROL_SERIAL3` (103) is accepted, and only after the same
  live link reports numeric `SERIAL3_PROTOCOL=52` from the target FC. A correct
  device number cannot bypass the parameter preflight.
- ERASE, DATA, VERIFY and RUN are sent at most once. Once such a request may
  have reached the FC, the client never retransmits it, even after an uncertain
  timeout or transport error.
- An uncertain result stops the upload. If the FC has not already reported its
  own terminal `FAILED`/`TIMEOUT`/`ABORTED` abort, the client sends one bounded
  typed ABORT and then stops. ABORT is not a replay.
- A late completion that arrives after a client timeout is not acted on; the
  upload has already failed closed.
- `COMPLETED` must carry the command's ESC success status (`ACCEPTED` for
  ERASE/DATA/BEGIN, `VERIFIED` for VERIFY, `COMMITTED` for RUN); a contradictory
  status fails closed.
- There is no `--raw`/raw-byte mode. The live adapter refuses any payload that
  does not parse as the bounded typed contract.

### What the client does not claim

- The FC locks all six nodes and then performs HELLO and ENTER for the target
  node internally after BEGIN is admitted. The host only observes the bounded
  BEGIN result; it does not see or verify the six LOCK acknowledgements, HELLO
  or ENTER.
- The current FC update session has no accepted EXIT/recovery path. After RUN
  `COMPLETED`, the client reports `fc_session_exit_supported: false` and
  `normal_output_restored: false`; output remains blocked until an external
  restart/recovery.
- The result contract has no host request nonce. Matching is exact on
  command/node/UID/sequence/offset/length and requires `QUEUED` first, but a
  stale same-shape event remains a bounded residual risk.
- MAVLink `SERIAL_CONTROL` is not cryptographic authentication. Use a trusted
  GCS link.
- No hardware was connected, no ISP or reset was issued, and no motor command
  was sent. The live report always carries `hardware_validated: false`,
  `esc_bus_validated: false` and `fc_transfer_validated: false`.

## Tests

```sh
python3 -B -m unittest discover -s tools/escupdate -p 'test_*.py'
```

The tests use injected fake links only. They prove the default/dry-run path
never calls the MAVLink entry point, the wire shapes and status semantics,
exact reply correlation, queue interleaving, bounded deadlines, and that
ERASE/DATA/VERIFY/RUN are never replayed after a sent or uncertain result.
They also model the live preflight with fake
`mavfile.mav.param_request_read_send`/`recv_match` calls: non-SERIAL3 devices,
non-52 values, foreign source IDs, missing parameters and timeouts all leave
the `SERIAL_CONTROL` send log empty, while only `SERIAL3_PROTOCOL=52` proceeds
to the typed BEGIN.
