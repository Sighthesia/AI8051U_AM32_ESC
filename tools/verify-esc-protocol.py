#!/usr/bin/env python3
"""Host-side reference tests for the FC-to-ESC broadcast protocol."""

from dataclasses import dataclass


def crc8(data):
    crc = 0
    for value in data:
        crc ^= value
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def make_throttle_frame(erpm, throttle, counter):
    if len(erpm) != 4:
        raise ValueError("exactly four eRPM slots are required")
    frame = bytearray([0x0F, *erpm, throttle, counter & 0xFF,
                       throttle ^ (counter & 0xFF)])
    frame.append(crc8(frame))
    return bytes(frame)


@dataclass
class Decode:
    accepted: bool
    input_us: int = 0
    slot: int = 0


class Decoder:
    def __init__(self, node):
        self.node = node
        self.counter = None
        self.buf = bytearray()
        self.ascii = bytearray()
        self.overflow = False
        self.stop_latched = False
        self.input_seen = True

    def frame(self, frame):
        if len(frame) != 9 or frame[0] != 0x0F:
            return Decode(False)
        if frame[7] != (frame[5] ^ frame[6]) or crc8(frame[:8]) != frame[8]:
            return Decode(False)
        if self.counter is not None:
            delta = (frame[6] - self.counter) & 0xFF
            if not 0 < delta < 128:
                return Decode(False)
        if self.stop_latched:
            return Decode(False)
        self.counter = frame[6]
        self.input_seen = True
        return Decode(True, 1000 + frame[5] * 1000 // 255, self.node - 1)

    def feed(self, data):
        frames, lines = [], []
        for byte in data:
            if self.buf:
                self.buf.append(byte)
                if len(self.buf) == 9:
                    decoded = self.frame(self.buf)
                    if decoded.accepted:
                        frames.append(decoded)
                    self.buf.clear()
                continue
            if byte == 0x0F:
                self.buf = bytearray([byte])
                self.ascii.clear()
            elif byte in (10, 13):
                if self.ascii and not self.overflow:
                    lines.append(self.ascii.decode("ascii"))
                self.ascii.clear()
                self.overflow = False
            elif 0x20 <= byte <= 0x7E and not self.overflow:
                if len(self.ascii) < 47:
                    self.ascii.append(byte)
                else:
                    self.ascii.clear()
                    self.overflow = True
        return frames, lines

    def rx_overflow(self):
        self.buf.clear()
        self.ascii.clear()
        self.overflow = False

    def command(self, line):
        result = route_command(line, self.node)
        if result.execute and line.strip().endswith("stop"):
            self.stop_latched = True
        elif result.execute and line.strip().endswith("resume") and self.stop_latched:
            self.stop_latched = False
            self.input_seen = False
        return result


@dataclass
class Route:
    execute: bool
    reply: str


def route_command(line, node):
    line = line.strip()
    target = None
    if line.startswith("@"):
        prefix, sep, line = line.partition(" ")
        if not sep or prefix not in ("@0", "@*", "@1", "@2"):
            return Route(False, "silent")
        target = prefix[1:]
    addressed = target in ("1", "2")
    execute = not addressed or int(target) == node
    if not execute:
        return Route(False, "silent")
    if not addressed:
        return Route(line == "stop", "silent")
    if line not in ("ping", "status", "report", "stop", "resume", "?"):
        return Route(False, "silent")
    return Route(True, "target")


def run_tests():
    frame = make_throttle_frame([11, 22, 33, 44], 128, 7)
    assert len(frame) == 9
    assert Decoder(1).frame(frame).input_us == 1501
    node2 = Decoder(2).frame(frame)
    assert node2.slot == 1
    assert frame[1 + node2.slot] == 22
    decoder = Decoder(1)
    bad = bytearray(frame); bad[8] ^= 1
    assert decoder.frame(bad).accepted is False
    assert decoder.frame(frame).accepted
    assert decoder.frame(frame).accepted is False
    assert decoder.frame(make_throttle_frame([11, 22, 33, 44], 128, 6)).accepted is False
    partial = Decoder(1)
    assert partial.feed(frame[:4])[0] == []
    assert partial.feed(frame[4:])[0][0].accepted
    badxor = bytearray(make_throttle_frame([1, 2, 3, 4], 4, 9)); badxor[7] ^= 2
    assert Decoder(1).frame(badxor).accepted is False
    stream = Decoder(1)
    frames, lines = stream.feed(b"@1 pi\r\n@2 ping\n" + bytes(badxor))
    assert lines == ["@1 pi", "@2 ping"]
    assert frames == []
    embedded = Decoder(1)
    embedded.feed(bytes([0x0F, ord('A'), ord('@'), ord('1'), 0, 0, 1, 1, 0]))
    assert embedded.ascii == bytearray()
    overflow = Decoder(1)
    overflow.feed(b"x" * 70)
    overflow.rx_overflow()
    assert overflow.feed(frame)[0][0].accepted
    multi = Decoder(1)
    _, multi_lines = multi.feed(b"@1 ping\r\n@1 status\n")
    assert multi_lines == ["@1 ping", "@1 status"]
    assert route_command("@1 ping", 1).reply == "target"
    assert route_command("@1 ping", 2).reply == "silent"
    assert route_command("@* stop", 1).reply == "silent"
    assert route_command("@0 stop", 2).execute
    assert route_command("stop", 1).execute
    assert route_command("status", 1).reply == "silent"
    # Header-valued bytes anywhere after byte zero are payload, not resync.
    special = Decoder(1)
    special_frame = bytearray(make_throttle_frame([15, 13, 10, 44], 15, 13))
    special_frame[8] = 15
    # Search valid sequences with CR, LF and 0x0F in all binary payload positions.
    for throttle in range(256):
        for counter in range(256):
            candidate = make_throttle_frame([15, 13, 10, 44], throttle, counter)
            if all(value in candidate[1:] for value in (15, 13, 10)):
                special_frame = candidate
                break
        else:
            continue
        break
    assert all(value in special_frame[1:] for value in (15, 13, 10))
    assert special.feed(special_frame)[0][0].accepted
    consecutive = Decoder(1)
    f1 = make_throttle_frame([1, 2, 3, 4], 10, 1)
    f2 = make_throttle_frame([1, 2, 3, 4], 20, 2)
    published, _ = consecutive.feed(f1 + f2)
    assert [item.input_us for item in published] == [1039, 1078]
    consecutive.rx_overflow()
    assert consecutive.feed(f2)[0] == []
    f3 = make_throttle_frame([1, 2, 3, 4], 30, 3)
    assert consecutive.feed(f3)[0][0].accepted
    latched = Decoder(1)
    latched.command("@* stop")
    assert latched.stop_latched and latched.feed(f1)[0] == []
    latched.input_seen = False
    assert latched.command("@1 resume").execute
    assert not latched.stop_latched and not latched.input_seen
    assert latched.feed(f1)[0][0].accepted
    assert route_command("@* stop", 1).reply == "silent"
    print("OK: frame fields/CRC/slots/counter, streaming recovery, address routing")


if __name__ == "__main__":
    run_tests()
