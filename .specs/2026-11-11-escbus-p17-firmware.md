# ESC Bus P1.7 firmware build

## Requested deliverables

- [x] Build a new ESC MCU HEX for the previously requested P1.7 throttle-input investigation; do not present host tests or the FC image as an ESC firmware build.
- [x] Register both absolute repository paths in both AGENTS.md files and state that they form one coordinated project.

## Firmware acceptance

- [x] Named opt-in experimental P1.7 ESC Bus image; default DirectApp motor gate and empty Define remain intact.
- [x] Distinguish HDSEL-based P1.7 reception hypothesis from hardware verification. Document the CN3 diode path and direct pin connection distinction.
- [x] Enable ESC Bus address 1, 500000 baud 8-O-1, SERIAL_IN; isolate fixed-throttle bench injection and preserve zero-throttle arming handshake and timeout stop.
- [x] Bounded UART byte ingestion implemented for 22 us characters; no parsing or logging in ISR; no TEL output on experimental single-wire receiver.
- [x] Existing host tests and applicable static checks pass; new ingestion logic is meaningfully tested.
- [x] Keil reports zero errors, HEX exists, SHA256 and exact defines/source provenance are recorded. Do not overwrite archived baselines.
- [x] Commit implementation and build evidence with English messages. No flashing is requested in this turn.

## Confirmed context

The FC currently checked out at wifi-verify has legacy protocol 51/115200. AP_ESCBase protocol 52 exists on FC master. Software builds do not establish that either image is on the hardware or that a link works. P1.7 is ordinary UART TX, P1.6 RX; HDSEL bit 3 is documented, but the specific single-wire receive route is not established on hardware. The user insists on P1.7 input. A compiled experimental image must retain this uncertainty explicitly.

## Documentation commits

- FC: afd31b468b
- ESC: cc9ac32

## Verification evidence

- Source implementation: `4289f75d928d545860bdbd0fbea7ba4f9272629b`.
- HEX: `firmware/DirectApp/bench-variants/escbus_p17_rx/AI8051U_BenchRun_escbus_p17_rx.hex`.
- SHA256: `e0c883d827d8c6e9228cfc70fbdca94b079da2fabc7d3f52af54300d16042abd`.
- Keil: 0 errors, 162 warnings; code 18015, const 2744, edata+hdata 1157, xdata 479, data 26.5 bytes. Warnings remain in the build log; this is not a warning-free build.
- Host protocol tests: 130 checks / 0 failures; production UART ring ordering, wrap, full/overflow and recovery tests passed.
- Static verification: 222 checks / 0 failures / 9 warnings. Protocol/vector mirror check passed.
- Independent review found a provenance omission; corrected by building committed source, recording 94 source hashes and excluding generated archives from the source patch.
- HEX checksums, record lengths, EOF, reset vector and address range `0xFF0000..0xFF5116` verified. Provenance hashes match all recorded source files.
- Archived ss15hold and ss15hold221 hashes unchanged. Default DirectApp Define remains empty, verified by existing static checks.
- No flashing or hardware reception/motor tests were performed. P1.7 HDSEL receive routing, CN3 diode transfer and interrupt latency/throughput remain unverified.

