#!/usr/bin/env python3
"""Write an NDEF text record to an NTAG/Ultralight (Type 2) tag.

Kernel-side only (no neard): page-by-page WRITE (0xA2, no CRC - the
PN547 transparent mode adds CRC-A itself; FAST_WRITE 0xA6 was
silently rejected by the test tag). Each page needs a fresh
activation (the socket tears down after every WRITE exchange), and
discovery target indices churn between poll cycles, so per page the
flow is: START_POLL -> wait for target -> STOP_POLL (freeze the
target list) -> connect -> WRITE -> close, with retries.

Usage: python3 tools/nfc-write.py "hello from s21 mainline"
Requires: root, tag held still against the phone back.
Overwrites the NDEF message at page 4 (old trailing bytes after the
new FE terminator are ignored by readers). Verify with
tools/nfc-read.py.
"""
import ctypes
import os
import select
import socket
import struct
import sys
import time


def align4(n):
    return (n + 3) & ~3


def attr(t, data):
    ln = 4 + len(data)
    return struct.pack("=HH", ln, t) + data + b"\x00" * (align4(ln) - ln)


def msg(fam, cmd, attrs=b"", seq=1, flags=1):
    p = struct.pack("=BBH", cmd, 1, 0) + attrs
    return struct.pack("=IHHII", 16 + len(p), fam, flags, seq, os.getpid()) + p


def attrs_of(d, off):
    o = {}
    while off + 4 <= len(d):
        ln, t = struct.unpack_from("=HH", d, off)
        if ln < 4:
            break
        o[t] = d[off + 4:off + ln]
        off += align4(ln)
    return o


def build_tlv(text: bytes) -> bytes:
    payload = b"\x02en" + text
    rec = bytes([0xD1, 0x01, len(payload), 0x54]) + payload
    tlv = bytes([0x03, len(rec)]) + rec + b"\xFE"
    while len(tlv) % 4:
        tlv += b"\x00"
    return tlv


class Nfc:
    def __init__(self):
        self.ns = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 16)
        self.ns.settimeout(3)
        self.ns.send(msg(16, 3, attr(2, b"nfc\x00")))
        self.fid = struct.unpack("=H", attrs_of(self.ns.recv(4096), 20)[1][:2])[0]
        self.libc = ctypes.CDLL("libc.so.6", use_errno=True)

    def cmd(self, c, seq, attrs=b""):
        self.ns.settimeout(3)
        self.ns.send(msg(self.fid, c, attrs, seq=seq))

    def get_target(self):
        self.ns.settimeout(2)
        self.ns.send(msg(self.fid, 8, attr(1, struct.pack("=I", 0)),
                         seq=12, flags=0x301))
        t0 = time.time()
        while time.time() - t0 < 3:
            try:
                d = self.ns.recv(8192)
            except socket.timeout:
                return None
            ln, tp, fl, sq, pid = struct.unpack_from("=IHHII", d, 0)
            if tp == self.fid and ln > 20:
                at = attrs_of(d, 20)
                if 4 in at:
                    return struct.unpack("=I", at[4][:4])[0]
            if fl & 4 or tp == 3:
                return None
        return None

    def find_and_stop(self):
        self.cmd(7, 10)  # STOP_POLL
        time.sleep(0.4)
        self.cmd(6, 11, attr(1, struct.pack("=I", 0)) +
                 attr(13, struct.pack("=I", 0xFE)))  # START_POLL, all protos
        for _ in range(12):
            time.sleep(0.7)
            t = self.get_target()
            if t is not None:
                self.cmd(7, 13)  # freeze target list
                time.sleep(0.2)
                return t
        return None

    def write_page(self, pg, data):
        """One page per activation; retry whole flow on failure."""
        for attempt in range(15):
            tidx = self.find_and_stop()
            if tidx is None:
                continue
            fd = self.libc.socket(39, 5, 0)
            addr = struct.pack("=HxxIII", 39, 0, tidx, 2)
            buf = ctypes.create_string_buffer(addr, len(addr))
            if self.libc.connect(fd, buf, len(addr)) < 0:
                self.libc.close(fd)
                time.sleep(0.8)
                continue
            time.sleep(0.15)
            cmd = [0xA2, pg] + list(data)
            if self.libc.send(fd, bytes(cmd), len(cmd), 0) < 0:
                self.libc.close(fd)
                time.sleep(0.8)
                continue
            p = select.poll()
            p.register(fd, select.POLLIN)
            p.poll(2000)
            rbuf = ctypes.create_string_buffer(256)
            self.libc.recv(fd, rbuf, 256, 0)
            self.libc.close(fd)
            print(f"page {pg}: wrote {bytes(data).hex(' ')}")
            return True
        return False


def main():
    text = (sys.argv[1] if len(sys.argv) > 1 else "hello from s21 mainline").encode()
    tlv = build_tlv(text)
    pages = [tlv[i:i + 4] for i in range(0, len(tlv), 4)]
    print(f"text={text!r} tlv={len(tlv)}B pages={len(pages)} from page 4")
    nfc = Nfc()
    # ensure powered (ack delivery to this socket is unreliable; ignore)
    nfc.cmd(2, 3)
    time.sleep(2)
    for i, chunk in enumerate(pages):
        if not nfc.write_page(4 + i, chunk):
            print(f"page {4 + i}: FAILED", file=sys.stderr)
            return 1
        time.sleep(0.5)
    print("DONE - verify with tools/nfc-read.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
