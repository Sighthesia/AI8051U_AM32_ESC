# ESC update tooling

Two host tools, both software-only:

- `provision_esc.py` discovers ESCs, blinks one so the operator can identify
  it, writes a persistent node ID, and produces the UID registry.
- `upload_serial_control.py` validates, plans and (with `--live`) uploads a
  BootApp image to an ESC that already has a node ID.

Neither tool opens a port unless `--live` is given, and neither has been run
against hardware.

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

## Provisioning (`provision_esc.py`)

| Subcommand | What it does |
|---|---|
| `discover` | Multi-round `PROV_DISCOVER`; prints `UID`, `node` (or `UNASSIGNED`) and `mode`, and flags duplicate UIDs/node conflicts and missing nodes |
| `identify --uid <14HEX>` | Blinks that ESC's P4.1 LED for `--duration-s` (default 3 s) |
| `assign --uid <14HEX> --node <1..6>` | Writes the `ESCN` record and verifies `COMPLETED` with the matching `assigned_node` |
| `wizard --registry <path>` | Discovery plus one blink/prompt per ESC, then writes a registry the uploader accepts |

```sh
# No transport is opened: every request is encoded and printed.
python3 tools/escupdate/provision_esc.py discover --dry-run
python3 tools/escupdate/provision_esc.py assign --dry-run \
  --uid 11223344556677 --node 3

# Live (SERIAL3_PROTOCOL=52 preflight is mandatory, exactly as for the uploader).
python3 tools/escupdate/provision_esc.py discover --live \
  --connect 'udp:127.0.0.1:14550' --device 103 --rounds 4 --json
```

Every request carries the v2 word `0x02E1`; replies are the same fixed 20-byte
`0x02E2` frame the update commands use, with `DISCOVERED` (6) added for the
announcements of a discovery round. `--dry-run` output always states
`transport_opened: false`, and the reports state `esc_bus_validated: false`.

Discovery repeats a broadcast round with a distinct nonzero seed; announcements
are merged by UID across rounds. Live mode draws a random base seed unless
`--seed` pins it, so two operators do not schedule the same slots.

### Interactive wizard

The wizard discovers the ESCs, prints the HEXA X map, then blinks and prompts
for each one:

| service_label | arm | node |
|---:|---|---:|
| 1 | `r` | 1 |
| 2 | `l` | 4 |
| 3 | `rf` | 6 |
| 4 | `rb` | 2 |
| 5 | `lb` | 3 |
| 6 | `lf` | 5 |

Accepted answers are a motor/node number `1..6`, an arm name `rb lb l lf rf`,
`r` to re-blink, `s` to skip and `q` to quit. A duplicate node is refused and
the prompt repeats; `q` (or a closed stdin) writes nothing. Because `r` is the
re-blink verb, the right arm is chosen by its number (`1`).

The registry is written atomically and re-read with the uploader's own
`load_registry` before it replaces the file, so a registry that the uploader
would reject is never left in place. `--firmware-track` is required;
`--isp-provenance` defaults to a `PROV_ASSIGN <UTC timestamp>` record. ESCs that
already carry a node are kept without a Flash write unless `--reassign-all` is
given. Warnings are printed for nodes no ESC claims, and stdout carries the
summary JSON while operator text goes to stderr.

## Dry run

```sh
python3 tools/escupdate/upload_serial_control.py --dry-run \
  --image firmware/BootApp/Objects/BootApp/AI8051U_BootApp.hex \
  --registry tools/escupdate/uid_registry.json --uid 11223344556677
```

The target is selected by `--uid` **or** by `--node 1..6`; the two are mutually
exclusive and one is required. `--node` resolves the unique matching registry
entry and then runs the same validation, so a plan produced by the wizard can
be targeted the same way the aircraft is wired:

```sh
python3 tools/escupdate/upload_serial_control.py --dry-run \
  --image firmware/BootApp/Objects/BootApp/AI8051U_BootApp.hex \
  --registry tools/escupdate/uid_registry.json --node 3
```

A registry entry is not created from an image or a guessed UID; it must contain
the manually recorded seven-byte MCU UID, service label, pictured motor,
existing ESC Bus Node, firmware track, and ISP provenance. The label order is
fixed as `1,4,6,2,3,5` for pictured motors. Node IDs remain the pictured motor
numbers. The output plan is review evidence only and is not a flash
authorization or a hardware compatibility result.

The dry run still never opens a transport.  Its `MAINT_ERASE` action and the
top-level plan carry the `origin` and `image_abi` read from the validated image
identity record, so an incompatible image is rejected in planning just as it is
before a live request.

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

### Image declaration

The uploader never takes the application origin or image ABI from a CLI flag or
a host constant.  The shared BootApp HEX validator must accept the file, and
the uploader requires a 16-byte image identity record at `origin + 0x200`:

| Offset | Size | Field | Required value |
|---:|---:|---|---|
| 0 | 4 | magic | `0x52494241` (flash bytes `41 42 49 52`, "ABIR") |
| 4 | 1 | record format | `1` |
| 5 | 1 | reserved | `0` |
| 6 | 2 | image ABI | `1` |
| 8 | 4 | link origin | `0xFF5000` |
| 12 | 4 | record CRC32/ISO-HDLC over bytes `0..11` | computed from the record |

The bytes must be explicit Intel HEX data records.  A record supplied only by
the validator's hole filling is rejected, and so is a file without it.  The
image span must be at least `0x210` bytes (the record ends there) and at most
`0xA600`.  The uploader reads `origin` and `image_abi` back from that validated
record and passes those exact values in ERASE; a wrong magic, format, reserved
byte, origin, image ABI or record CRC stops planning and live upload before any
request is sent.

### Wire contract used

Every request starts with the little-endian v2 word `0x02E1` (wire bytes
`E1 02`), followed by the command, the exact Node and the seven-byte UID.
Every request is sent with `flags=0`, `baudrate=0` and `timeout=0`; the FC
rejects any other value.

| Request | Payload length | Body |
|---|---:|---|
| BEGIN / ABORT | 11 | v2 prefix, command, Node, UID[7] |
| ERASE | 23 | v2 prefix, image length (2), image CRC32 (4), origin (4), image ABI (2) |
| DATA | 18..39 | v2 prefix, sequence (2), offset (3), chunk length (1), chunk (max 22) |
| VERIFY / RUN | 11 | v2 prefix, no body |

`EXIT` (command 3) is not part of the v2 path and is rejected; the client never
sends it and does not claim it restores normal output.  A legacy 9-byte
BEGIN/ABORT or a `0x01E1`-version request is also rejected, not reinterpreted.

DATA wire sequence starts at 1 and advances once per 22-byte chunk.  Offsets are
app-relative and start at 0.  The client checks the image with the shared
BootApp HEX validator and the identity record above, derives the CRC32 from the
validated image bytes, and validates the registry's label/motor/node mapping
before sending anything.  BEGIN must produce a correlated v2 `QUEUED` and then
`COMPLETED` result before ERASE is sent.

Every accepted request produces a reply-flagged `SERIAL_CONTROL` message with
the echoed device and a fixed 20-byte result payload beginning with the
little-endian word `0x02E2` (wire bytes `E2 02`).  The client accepts a result
only when the device, reply flag, source system/component, magic, command,
node, UID, sequence, offset and length all match the request.  A result with any
other version prefix stops the upload before ERASE instead of being accepted as
a v2 answer.  Status values are:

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
  does not parse as the bounded v2 typed contract.
- A BEGIN result with a version other than `0x02E2`, or a BEGIN reply that is
  not a correlated `QUEUED` then `COMPLETED` pair, stops the upload before
  ERASE. It is never downgraded, ignored as success, or replayed.
- An image whose identity record is missing, hole-filled, has the wrong magic,
  format, reserved byte, origin, image ABI or record CRC is rejected before any
  request is sent.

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
never calls the MAVLink entry point, the v2 wire shapes and status semantics,
exact reply correlation, queue interleaving, bounded deadlines, and that
ERASE/DATA/VERIFY/RUN are never replayed after a sent or uncertain result.
Image tests cover the explicit `ABIR` record, a hole-filled record, wrong
magic/format/reserved/origin/ABI/CRC and the `0x210` length floor.  A BEGIN
reply with the v1 `E2 01` prefix must fail before ERASE.
They also model the live preflight with fake
`mavfile.mav.param_request_read_send`/`recv_match` calls: non-SERIAL3 devices,
non-52 values, foreign source IDs, missing parameters and timeouts all leave
the `SERIAL_CONTROL` send log empty, while only `SERIAL3_PROTOCOL=52` proceeds
to the typed BEGIN.

`test_provision.py` pins the provisioning side the same way: the 7/12/12-byte
request layouts, the 20-byte `0x02E2` replies (including `DISCOVERED` and
node `0`), the rule that the update and provisioning parsers are disjoint,
multi-round discovery merge and duplicate/missing-node findings, the
IDENTIFY/ASSIGN completion rules (matching `assigned_node`, `PROV_OK`,
`FAILED`/`TIMEOUT`/`REJECTED` without replay) and the wizard. The wizard tests
feed injected stdin/stdout and check that the registry it writes validates
against `uid_registry.schema.json`, is accepted by the uploader's
`load_registry`, and can be selected by `--node`. Every `--dry-run` test asserts
that `open_mavlink_link` was never called.

The uploader's `--node` selector is tested for mutual exclusion, unknown nodes,
and target resolution in both planning and `--live`.
