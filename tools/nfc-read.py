#!/usr/bin/env python3
"""Read an NTAG/Ultralight (Type 2) tag via the kernel NFC stack.

Kernel-side only test harness (no neard): brings the PN547 up via
generic-netlink DEV_UP, starts poll, activates the found target over
a raw SEQPACKET socket (NFC_PROTO_MIFARE/T2T framing, no CRC - the
PN547 transparent mode adds CRC-A itself), READs pages sequentially
and parses the first NDEF text record.

Usage: python3 tools/nfc-read.py
Requires: root (netlink admin + CAP_NET_RAW), tag held still against
the phone back. Verified on SN110U + NTAG (UID 04B21D15110189):
prints "testing NFC card from s21+".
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


def parse_ndef_text(data):
    i = 0
    while i + 2 <= len(data):
        if data[i] == 0x03:  # NDEF TLV
            ln = data[i + 1]
            i += 2
            rec = data[i:i + ln]
            if len(rec) >= 4 and rec[0] & 0x07 == 1 and rec[3:4] == b"T":
                plen = rec[2]
                payload = rec[4:4 + plen]
                if payload:
                    langlen = payload[0] & 0x3F
                    return payload[1 + langlen:].decode("utf-8", "replace")
            return "<non-text NDEF>"
        elif data[i] == 0xFE:  # terminator
            break
        else:
            break
    return "<no NDEF TLV>"


def main():
    ns = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 16)
    ns.settimeout(3)
    ns.send(msg(16, 3, attr(2, b"nfc\x00")))  # CTRL_CMD_GETFAMILY
    fid = struct.unpack("=H", attrs_of(ns.recv(4096), 20)[1][:2])[0]

    def dev_cmd(cmd, seq):
        ns.settimeout(6)
        ns.send(msg(fid, cmd, attr(1, struct.pack("=I", 0)), seq=seq))

    dev_cmd(2, 3)  # DEV_UP (ack delivery to this socket is unreliable; ignore)
    time.sleep(2)
    dev_cmd(7, 10)  # STOP_POLL (clean slate)
    time.sleep(0.5)
    # START_POLL with IM_PROTOCOLS = all (0xfe)
    ns.send(msg(fid, 6, attr(1, struct.pack("=I", 0)) +
                attr(13, struct.pack("=I", 0xFE)), seq=11))

    def get_target():
        ns.settimeout(2)
        ns.send(msg(fid, 8, attr(1, struct.pack("=I", 0)), seq=12, flags=0x301))
        t0 = time.time()
        while time.time() - t0 < 3:
            try:
                d = ns.recv(8192)
            except socket.timeout:
                return None
            ln, tp, fl, sq, pid = struct.unpack_from("=IHHII", d, 0)
            if tp == fid and ln > 20:
                at = attrs_of(d, 20)
                if 4 in at:
                    return at
            if fl & 4 or tp == 3:
                return None
        return None

    target = None
    for _ in range(10):
        time.sleep(1)
        target = get_target()
        if target:
            break
    if not target:
        print("no target - hold card still against phone back", file=sys.stderr)
        return 1
    tidx = struct.unpack("=I", target[4][:4])[0]
    print("target:", {k: v.hex() for k, v in target.items()})

    libc = ctypes.CDLL("libc.so.6", use_errno=True)
    fd = libc.socket(39, 5, 0)  # AF_NFC, SOCK_SEQPACKET, NFC_SOCKPROTO_RAW
    addr = struct.pack("=HxxIII", 39, 0, tidx, 2)  # NFC_PROTO_MIFARE (T2T)
    buf = ctypes.create_string_buffer(addr, len(addr))
    if libc.connect(fd, buf, len(addr)) < 0:
        print(f"connect failed errno={ctypes.get_errno()}", file=sys.stderr)
        return 1

    def xchg(cmd):
        if libc.send(fd, bytes(cmd), len(cmd), 0) < 0:
            return None
        p = select.poll()
        p.register(fd, select.POLLIN)
        if not p.poll(2500):
            return None
        rbuf = ctypes.create_string_buffer(1024)
        n = libc.recv(fd, rbuf, 1024, 0)
        return rbuf.raw[:n] if n >= 0 else None

    time.sleep(0.2)
    mem = b""
    for pg in range(0, 48, 4):
        r = None
        for _ in range(3):
            r = xchg([0x30, pg])  # READ, no CRC (chip adds it)
            if r is not None:
                break
            time.sleep(0.3)
        if r is None:
            break
        if len(r) == 17 and r[0] == 0:
            r = r[1:]
        mem += r
        time.sleep(0.15)
    libc.close(fd)
    dev_cmd(7, 13)  # STOP_POLL

    print("mem:", mem.hex(" "))
    print("TEXT:", parse_ndef_text(mem[16:]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
