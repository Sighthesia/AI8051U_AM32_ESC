#!/usr/bin/env python3
"""Static safety checks for the fixed-duty motor test gate."""

from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]


def main():
    module = (ROOT / "app/Src/motor_test.c").read_text()
    header = (ROOT / "app/Inc/motor_test.h").read_text()
    debug = (ROOT / "app/Mcu/8051u/Src/debug_uart.c").read_text()
    main = (ROOT / "app/Src/main.c").read_text()

    assert "MOTOR_TEST_MAX_DUTY_PERCENT 20U" in header
    assert "MOTOR_TEST_MAX_DURATION_MS  2000U" in header
    assert "!test_armed" in module
    assert "ESC_MOTOR_TEST_ENABLE" in module
    assert "driverFaultPresent" in module and "driverFaultLatched" in module
    assert "motorTestStop();" in module
    assert "allOff();" in module and "driverDisable();" in module
    assert "motorTestArm" in debug
    assert "motorTestRun" in debug
    assert "motorTestStop" in debug
    assert "motorTestPoll" in main
    assert "motorTestTick" in module
    print("motor-test safety checks: PASS")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as exc:
        print("motor-test safety checks: FAIL: %s" % exc, file=sys.stderr)
        raise SystemExit(1)
