#!/usr/bin/env python3
"""DialLink bench tool: talk to any DialLink node over a serial port.

Works with:
  * zprobe-c6-usb-test (XIAO ESP32-C6, USB-Serial-JTAG, any baud)
  * dialcore-diag      (classic ESP32 via the CH340 side of the USB-C, 921600)

Usage examples:
  dialink_cli.py -p /dev/ttyACM0 hello
  dialink_cli.py -p /dev/ttyACM0 ping -n 200
  dialink_cli.py -p /dev/ttyACM0 stream --len 512 --count 2000 [--reliable]
  dialink_cli.py -p /dev/ttyACM0 edscan --dwell 50 --passes 2
  dialink_cli.py -p /dev/ttyUSB0 -b 921600 tone --freq 880 --ms 300
  dialink_cli.py -p /dev/ttyACM0 monitor
  dialink_cli.py selftest            # no hardware: codec round-trip checks

Frame format (see docs/03-protocolo-dialink.md):
  COBS( header[8] | payload | CRC-32 IEEE LE ) 0x00
  header = ver<<4|prio<<2, flags, seq u16, ref u16, type u16 (little endian)

Requires pyserial (pip install pyserial) except for "selftest".
"""
import argparse
import os
import random
import statistics
import struct
import sys
import time
import zlib

PROTO_VERSION = 1
MAX_PAYLOAD = 1024

F_ACK_REQ, F_ACK, F_NAK, F_RESPONSE, F_ERROR, F_MORE, F_EVENT = 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40
PRIO_BULK, PRIO_NORMAL, PRIO_HIGH, PRIO_CONTROL = 0, 1, 2, 3


def T(svc, msg):
    return (svc << 8) | msg


SYS_HELLO, SYS_GET_INFO, SYS_GET_CAPS, SYS_GET_STATUS, SYS_HEARTBEAT = (T(0, i) for i in (1, 2, 3, 4, 5))
SYS_REBOOT, SYS_GET_STATS, SYS_RESULT = T(0, 0x09), T(0, 0x0A), T(0, 0x7F)
TEST_PING, TEST_ECHO, TEST_STREAM_START, TEST_STREAM_STOP, TEST_STREAM_DATA, TEST_GET_COUNTERS = (
    T(2, i) for i in (1, 2, 3, 4, 5, 6))
INPUT_KNOB2 = T(4, 1)
AUDIO_TONE, AUDIO_MUTE = T(5, 1), T(5, 2)
ZB_SET_CHANNEL, ZB_ED_SCAN = T(0x10, 1), T(0x10, 2)

NAMES = {v: k for k, v in globals().items() if k.isupper() and isinstance(v, int) and "_" in k
         and not k.startswith(("F_", "PRIO_", "PROTO", "MAX"))}

ROLES = {1: "DialOS", 2: "DialCore", 3: "ZProbe radio", 4: "Cardputer", 5: "Universal client", 6: "bench"}
CHIPS = {0: "host", 1: "ESP32", 9: "ESP32-S3", 13: "ESP32-C6"}
HELLO_FMT = "<BBBBII6sH16s16sI"  # 56 bytes, matches dl_hello_t
HELLO_SIZE = struct.calcsize(HELLO_FMT)
assert HELLO_SIZE == 56


# ------------------------------------------------------------------ codec


def cobs_encode(data: bytes) -> bytes:
    out = bytearray([0])
    code_pos, code = 0, 1
    for b in data:
        if b == 0:
            out[code_pos] = code
            code_pos, code = len(out), 1
            out.append(0)
        else:
            out.append(b)
            code += 1
            if code == 0xFF:
                out[code_pos] = code
                code_pos, code = len(out), 1
                out.append(0)
    out[code_pos] = code
    return bytes(out)


def cobs_decode(data: bytes):
    out = bytearray()
    i = 0
    while i < len(data):
        code = data[i]
        if code == 0 or i + code > len(data):
            return None
        out += data[i + 1:i + code]
        i += code
        if code < 0xFF and i < len(data):
            out.append(0)
    return bytes(out)


def encode(seq, ref, typ, payload=b"", flags=0, prio=PRIO_NORMAL) -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("payload too large")
    raw = struct.pack("<BBHHH", (PROTO_VERSION << 4) | ((prio & 3) << 2), flags, seq, ref, typ) + payload
    raw += struct.pack("<I", zlib.crc32(raw) & 0xFFFFFFFF)
    return cobs_encode(raw) + b"\x00"


class Frame:
    __slots__ = ("ver", "prio", "flags", "seq", "ref", "type", "payload")

    def __repr__(self):
        fl = "".join(c for c, m in zip("ANRrEMV", (1, 2, 4, 8, 16, 32, 64)) if self.flags & m) or "-"
        return (f"<{NAMES.get(self.type, hex(self.type))} seq={self.seq} ref={self.ref} "
                f"flags={fl} len={len(self.payload)}>")


class Decoder:
    def __init__(self):
        self.buf = bytearray()
        self.crc_errors = self.cobs_errors = self.overflows = 0

    def feed(self, data: bytes):
        frames = []
        for b in data:
            if b != 0:
                if len(self.buf) > MAX_PAYLOAD + 64:
                    self.overflows += 1
                    self.buf.clear()
                self.buf.append(b)
                continue
            if not self.buf:
                continue
            raw = cobs_decode(bytes(self.buf))
            self.buf.clear()
            if raw is None or len(raw) < 12:
                self.cobs_errors += 1
                continue
            body, crc = raw[:-4], struct.unpack("<I", raw[-4:])[0]
            if zlib.crc32(body) & 0xFFFFFFFF != crc:
                self.crc_errors += 1
                continue
            f = Frame()
            h0, f.flags, f.seq, f.ref, f.type = struct.unpack("<BBHHH", body[:8])
            f.ver, f.prio = h0 >> 4, (h0 >> 2) & 3
            if f.ver != PROTO_VERSION:
                self.cobs_errors += 1
                continue
            f.payload = bytes(body[8:])
            frames.append(f)
        return frames


# ------------------------------------------------------------------- link


class Link:
    """Minimal host-side DialLink endpoint: ACKs, retransmission, de-dup."""

    def __init__(self, port, baud, verbose=False):
        import serial  # pyserial

        self.ser = serial.Serial(port, baud, timeout=0.005, write_timeout=2)
        # USB-Serial-JTAG: keep RTS low or the C6 resets; DTR high opens the port.
        try:
            self.ser.rts = False
            self.ser.dtr = True
        except Exception:
            pass
        self.dec = Decoder()
        self.seq = random.randint(1, 0xFFF0)
        self.pending = {}  # seq -> (wire, sent_at, retries)
        self.seen = []
        self.verbose = verbose
        self.retransmits = 0
        self.rx_text = bytearray()

    def _next_seq(self):
        self.seq = (self.seq + 1) & 0xFFFF or 1
        return self.seq

    def send(self, typ, payload=b"", flags=0, prio=PRIO_NORMAL, reliable=True, ref=0):
        seq = self._next_seq()
        if reliable:
            flags |= F_ACK_REQ
        wire = encode(seq, ref, typ, payload, flags, prio)
        self.ser.write(wire)
        if reliable:
            self.pending[seq] = [wire, time.monotonic(), 0]
        return seq

    def poll(self):
        data = self.ser.read(4096)
        out = []
        if data:
            for f in self.dec.feed(data):
                if f.flags & (F_ACK | F_NAK):
                    self.pending.pop(f.ref, None)
                    continue
                if f.flags & F_ACK_REQ:
                    self.ser.write(encode(0, f.seq, 0, b"", F_ACK, PRIO_CONTROL))
                    if f.seq in self.seen:
                        continue
                    self.seen.append(f.seq)
                    del self.seen[:-64]
                if self.verbose:
                    print("rx", f, file=sys.stderr)
                out.append(f)
        now = time.monotonic()
        for seq, p in list(self.pending.items()):
            if now - p[1] > 0.05 * (1 + p[2]):
                if p[2] >= 8:
                    del self.pending[seq]
                    continue
                self.ser.write(p[0])
                p[1], p[2] = now, p[2] + 1
                self.retransmits += 1
        return out

    def request(self, typ, payload=b"", timeout=2.0, prio=PRIO_NORMAL):
        seq = self.send(typ, payload, prio=prio)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            for f in self.poll():
                if f.flags & F_RESPONSE and f.ref == seq:
                    return f
        raise TimeoutError(f"no response to {NAMES.get(typ, hex(typ))}")


def parse_hello(p):
    v = struct.unpack(HELLO_FMT, p[:HELLO_SIZE])
    return {
        "proto": v[0], "role": ROLES.get(v[1], v[1]), "chip": CHIPS.get(v[2], v[2]), "rev": v[3],
        "boot_id": f"{v[4]:08x}", "uptime_s": v[5] / 1000, "mac": ":".join(f"{b:02x}" for b in v[6]),
        "max_payload": v[7], "fw": v[8].rstrip(b"\0").decode(errors="replace"),
        "version": v[9].rstrip(b"\0").decode(errors="replace"), "caps": f"{v[10]:08x}",
    }


def result_text(f):
    if f.type == SYS_RESULT and len(f.payload) >= 2:
        code = struct.unpack("<h", f.payload[:2])[0]
        return f"{code} {f.payload[2:].rstrip(b'\0').decode(errors='replace')}"
    return repr(f)


def pct(values, p):
    s = sorted(values)
    return s[min(len(s) - 1, int(len(s) * p / 100))]


# --------------------------------------------------------------- commands


def cmd_hello(link, a):
    f = link.request(SYS_GET_INFO)
    for k, v in parse_hello(f.payload).items():
        print(f"{k:12} {v}")
    s = link.request(SYS_GET_STATUS).payload
    up, free, minfree, cpu, rr, svc = struct.unpack("<IIIBBH", s[:16])
    print(f"{'heap':12} {free // 1024} KB free, min {minfree // 1024} KB, reset reason {rr}")


def cmd_ping(link, a):
    rtts = []
    for i in range(a.n):
        t0 = time.perf_counter()
        link.request(TEST_PING, struct.pack("<I", i), prio=PRIO_HIGH, timeout=1.0)
        rtts.append((time.perf_counter() - t0) * 1000)
    print(f"ping x{a.n}: min {min(rtts):.2f}  p50 {pct(rtts, 50):.2f}  p95 {pct(rtts, 95):.2f}  "
          f"max {max(rtts):.2f} ms  (retransmits {link.retransmits})")


def cmd_echo(link, a):
    bad = 0
    t0 = time.perf_counter()
    for i in range(a.n):
        data = os.urandom(a.len)
        f = link.request(TEST_ECHO, data)
        bad += f.payload != data
    dt = time.perf_counter() - t0
    print(f"echo x{a.n} of {a.len} B: {bad} mismatches, {2 * a.n * a.len / dt / 1024:.1f} KB/s round-trip")


def cmd_stream(link, a):
    cfg = struct.pack("<HHIB", a.rate, a.len, a.count, 1 if a.reliable else 0)
    print("start:", result_text(link.request(TEST_STREAM_START, cfg)))
    expected, got, gaps, bad, nbytes = 0, 0, 0, 0, 0
    t0 = t_last = time.monotonic()
    while got < a.count and time.monotonic() - t_last < 2.0:
        for f in link.poll():
            if f.type != TEST_STREAM_DATA:
                continue
            t_last = time.monotonic()
            c = struct.unpack("<I", f.payload[:4])[0]
            if c != expected:
                gaps += 1
            expected = c + 1
            want = bytes(((c * 31 + i) & 0xFF) for i in range(4, len(f.payload)))
            bad += f.payload[4:] != want
            got += 1
            nbytes += len(f.payload)
    dt = max(t_last - t0, 1e-6)
    try:
        link.request(TEST_STREAM_STOP, timeout=1.0)
    except TimeoutError:
        pass
    print(f"stream: {got}/{a.count} frames, {gaps} gaps, {bad} corrupt, "
          f"{nbytes / dt / 1024:.1f} KB/s payload, {got / dt:.0f} frames/s; "
          f"host decoder crc={link.dec.crc_errors} cobs={link.dec.cobs_errors}")


def cmd_counters(link, a):
    p = link.request(TEST_GET_COUNTERS).payload
    names = ["stream_sent", "echo", "ping", "rx_frames", "rx_crc_err", "rx_cobs_err", "rx_overflow",
             "tx_retransmit", "tx_give_up"]
    for n, v in zip(names, struct.unpack("<9I", p[:36])):
        print(f"{n:14} {v}")


def cmd_edscan(link, a):
    mask = sum(1 << ch for ch in range(11, 27))
    f = link.request(ZB_ED_SCAN, struct.pack("<IHB", mask, a.dwell, a.passes), timeout=30)
    if f.type != ZB_ED_SCAN:
        print("error:", result_text(f))
        return
    print("ch   max   avg  n")
    for i in range(0, len(f.payload) - 3, 4):
        ch, mx, avg, n = struct.unpack("<BbbB", f.payload[i:i + 4])
        bar = "#" * max(0, (mx + 100) // 2)
        print(f"{ch:2}  {mx:4} {avg:5} {n:2}  {bar}")


def cmd_tone(link, a):
    print(result_text(link.request(AUDIO_TONE, struct.pack("<HHB", a.freq, a.ms, a.volume))))


def cmd_reboot(link, a):
    print(result_text(link.request(SYS_REBOOT, bytes([a.mode]))))


def cmd_monitor(link, a):
    print("listening, Ctrl+C to stop")
    try:
        while True:
            for f in link.poll():
                extra = ""
                if f.type in (SYS_HELLO,) and len(f.payload) >= HELLO_SIZE:
                    h = parse_hello(f.payload)
                    extra = f" {h['fw']} {h['version']} {h['chip']} boot {h['boot_id']}"
                elif f.type == INPUT_KNOB2 and f.payload:
                    extra = f" steps {struct.unpack('<b', f.payload[:1])[0]:+d}"
                print(f"{time.strftime('%H:%M:%S')} {f!r}{extra}")
    except KeyboardInterrupt:
        pass


def cmd_selftest(_link, _a):
    assert zlib.crc32(b"123456789") == 0xCBF43926
    rng = random.Random(1)
    for n in list(range(0, 600)) + [1024 + 12]:
        d = bytes(rng.choice([0, 0, 1, 0xFF, rng.randrange(256)]) for _ in range(n))
        e = cobs_encode(d)
        assert 0 not in e and cobs_decode(e) == d, n
    dec = Decoder()
    wire = b"".join(encode(i, 0, TEST_ECHO, os.urandom(i % 300), F_ACK_REQ) for i in range(1, 200))
    noisy = bytearray(b"\x00\x13\x37garbage\x00" + wire)
    frames = dec.feed(bytes(noisy))
    assert [f.seq for f in frames] == list(range(1, 200)), "round trip"
    flipped = bytearray(encode(5, 0, TEST_PING, b"abcd"))
    flipped[3] ^= 0x10
    assert not Decoder().feed(bytes(flipped))
    print("selftest ok")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port")
    ap.add_argument("-b", "--baud", type=int, default=921600)
    ap.add_argument("-v", "--verbose", action="store_true")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("hello")
    s = sub.add_parser("ping"); s.add_argument("-n", type=int, default=100)
    s = sub.add_parser("echo"); s.add_argument("-n", type=int, default=100); s.add_argument("--len", type=int, default=256)
    s = sub.add_parser("stream")
    s.add_argument("--len", type=int, default=256); s.add_argument("--count", type=int, default=1000)
    s.add_argument("--rate", type=int, default=0); s.add_argument("--reliable", action="store_true")
    sub.add_parser("counters")
    s = sub.add_parser("edscan"); s.add_argument("--dwell", type=int, default=50); s.add_argument("--passes", type=int, default=1)
    s = sub.add_parser("tone"); s.add_argument("--freq", type=int, default=880); s.add_argument("--ms", type=int, default=300)
    s.add_argument("--volume", type=int, default=30)
    s = sub.add_parser("reboot"); s.add_argument("--mode", type=int, default=0)
    sub.add_parser("monitor")
    sub.add_parser("selftest")
    a = ap.parse_args()
    if a.cmd == "selftest":
        return cmd_selftest(None, a)
    if not a.port:
        ap.error("--port is required")
    link = Link(a.port, a.baud, a.verbose)
    globals()["cmd_" + a.cmd](link, a)


if __name__ == "__main__":
    main()
