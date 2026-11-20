# ESC update dry-run tool

`upload_serial_control.py` validates an experimental BootApp HEX, checks an
operator-maintained UID registry, and prints a deterministic update plan. It
never opens a serial port, calls ISP, resets a device, or writes Flash.

Use `--dry-run` explicitly. Any non-dry-run transport request is rejected. A
registry entry is not created from an image or a guessed UID; it must contain
the manually recorded seven-byte MCU UID, service label, pictured motor,
existing ESC Bus Node, firmware track, and ISP provenance.

The label order is fixed as `1,4,6,2,3,5` for pictured motors. Node IDs remain
the pictured motor numbers. The output plan is evidence for review only and is
not a flash authorization or a hardware compatibility result.

Example:

```sh
python3 tools/escupdate/upload_serial_control.py --dry-run \
  --image firmware/BootApp/Objects/BootApp/AI8051U_BootApp.hex \
  --registry tools/escupdate/uid_registry.json --uid 11223344556677
```

The registry schema is intentionally empty in this repository. Populate it
only from separately authorized, manually recorded ISP/HELLO evidence.
