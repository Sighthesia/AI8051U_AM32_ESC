# P1.7 ESC Bus receive experiment

Build with `python3 firmware/DirectApp/tools/build_escbus_p17.py` from this
repository. Output is `firmware/DirectApp/bench-variants/escbus_p17_rx/`.
The build preserves the original Keil target defines and does not prune or
replace other image archives. `SHA256SUMS`, `build.log`, `firmware.map` and
`provenance.json` identify the image. This command does not flash hardware.

This is a bench experiment, not verified P1.7 input support or flight firmware.
The UART1 mapping is P1.6 RX / P1.7 TX (`P_SW1.S1_S=10`), with HDSEL single-wire
mode enabled (`USARTCR2=0x0E`) at 500000 baud, 8-O-1. The manual documents HDSEL
but does not explicitly identify its receive pin. Reception through TXD/P1.7
must therefore be proven on hardware. The GPIO is released as a high-impedance
input. Firmware sends no TEL or printf bytes in this mode.

The netlist routes MCU P1.7 through 33 ohms and a BAT54 diode to CN3.1; P1.6 is
connected through 100 ohms to CN3.2. Direct probing/driving at the MCU side of
P1.7 and driving CN3.1 through the diode are different experiments. Neither
path has been validated by compiling this image. Both MCUs share CN3.

Node address is 1. EEPROM settings select SERIAL_IN; fixed-throttle bench
injection is disabled. Only valid ESC Bus CTRL frames from the FC can supply
input. Wire throttle zero maps to internal AM32 zero; 1..255 map to normalized
47..2047. ARM=1 grants permission for the existing zero-input arming handshake,
not forced arming. ARM=0 and the 100 ms link timeout clear input, duty, arming
counters and switching state. UART ISR only enqueues bytes; foreground parses
at most eight bytes per pass. Queue overflow discards pending data and resets
the parser. Physical 500 kbaud throughput and interrupt latency remain untested.

BenchRun gates permit motor coil energization (including startup tones), but
this image retains the bench duty ceiling and does not force nonzero throttle.
Use a prop-free secured motor and current-limited supply. The bench protections
are not qualified; a low ceiling is not overcurrent protection. The default
DirectApp target keeps its empty Define field and existing safe-idle gates.

The companion FC repository is
`/home/Sighthesia/0_Files/Producing/Hardware/MCU/Infineon/ardupilot`.
Use its AP_ESCBase protocol 52 implementation from master with polling disabled;
its wifi-verify branch's protocol 51 / 115200 KISS broadcast is incompatible.
A build on either side does not identify the firmware actually flashed.

Run `python3 tools/escbus/run_host_tests.py --strict`,
`python3 firmware/DirectApp/tools/verify_direct_app.py` and
`python3 tools/escbus/check_sync.py` before archiving an image.
