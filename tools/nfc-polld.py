#!/usr/bin/env python3
"""t2s-nfc-poll: minimal NFC tag poll daemon for the Galaxy S21+.

Brings the PN547 up (generic-netlink DEV_UP), starts discovery for
all protocols, and logs tag found/lost transitions to stdout
(journal). Event-driven where possible (NFC_EVENT_TARGETS_FOUND /
TARGET_LOST multicast), with a periodic GET_TARGET fallback check.
No tag-content reading - see tools/nfc-read.py for that.

Installed as /usr/local/bin/t2s-nfc-poll.py by pushroot; run by
t2s-nfc.service (created in rootfs.sh.in).
"""
import os
import signal
import socket
import struct
import sys
import time

NFC_CMD_GET_DEVICE = 1
NFC_CMD_DEV_UP = 2
NFC_CMD_DEV_DOWN = 3
NFC_CMD_START_POLL = 6
NFC_CMD_STOP_POLL = 7
NFC_CMD_GET_TARGET = 8
NFC_EVENT_TARGETS_FOUND = 9
NFC_EVENT_TARGET_LOST = 12

running = True


def log(*a):
    print(f"t2s-nfc-poll [{time.strftime('%H:%M:%S')}]", *a, flush=True)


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


class NfcGenl:
    def __init__(self):
        self.s = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 16)
        try:
            self.s.setsockopt(270, 1, 1)  # NETLINK_ADD_MEMBERSHIP grp1 (events)
        except OSError:
            pass
        self.s.settimeout(2)
        self.s.send(msg(16, 3, attr(2, b"nfc\x00")))
        self.fid = struct.unpack("=H", attrs_of(self.s.recv(4096), 20)[1][:2])[0]
        self.seq = 100

    def cmd(self, c, with_poll_mask=False):
        self.seq += 1
        a = attr(1, struct.pack("=I", 0))
        if with_poll_mask:
            a += attr(13, struct.pack("=I", 0xFE))  # IM_PROTOCOLS = all
        self.s.send(msg(self.fid, c, a, seq=self.seq))

    def powered(self):
        try:
            self.s.settimeout(2)
            self.seq += 1
            self.s.send(msg(self.fid, NFC_CMD_GET_DEVICE,
                            attr(1, struct.pack("=I", 0)), seq=self.seq))
            d = self.s.recv(8192)
            at = attrs_of(d, 20)
            return at.get(12, b"\x00")[0] == 1  # NFC_ATTR_DEVICE_POWERED
        except OSError:
            return False

    def targets(self):
        """GET_TARGET dump -> {uid_hex: (sens_res, sel_res, proto_mask)}"""
        out = {}
        self.s.settimeout(2)
        self.seq += 1
        self.s.send(msg(self.fid, NFC_CMD_GET_TARGET,
                        attr(1, struct.pack("=I", 0)), seq=self.seq, flags=0x301))
        t0 = time.time()
        while time.time() - t0 < 3:
            try:
                d = self.s.recv(8192)
            except socket.timeout:
                break
            ln, tp, fl, sq, pid = struct.unpack_from("=IHHII", d, 0)
            if tp == self.fid and ln > 20:
                at = attrs_of(d, 20)
                uid = at.get(7, b"").hex()
                if 4 in at:
                    out[uid or f"idx{at[4].hex()}"] = (
                        at.get(5, b"").hex(), at.get(6, b"").hex(),
                        at.get(3, b"").hex())
            if fl & 4 or tp == 3:
                break
        return out


def handle(_sig, _frm):
    global running
    running = False


def main():
    signal.signal(signal.SIGTERM, handle)
    signal.signal(signal.SIGINT, handle)

    # wait for the NFC device node (driver probe is async)
    for _ in range(60):
        if os.path.exists("/sys/class/nfc/nfc0"):
            break
        time.sleep(1)
    else:
        log("nfc0 never appeared, giving up")
        return 1

    nfc = NfcGenl()
    for attempt in range(5):
        nfc.cmd(NFC_CMD_DEV_UP)
        time.sleep(2)
        if nfc.powered():
            break
        log(f"DEV_UP attempt {attempt + 1} not powered yet, retrying")
    else:
        log("device not powered after retries")
        return 1
    log("device up, starting poll")
    nfc.cmd(NFC_CMD_START_POLL, with_poll_mask=True)

    seen = {}
    last_check = 0.0
    while running:
        try:
            d = nfc.s.recv(8192)
        except socket.timeout:
            d = None
        if d is not None:
            ln, tp, fl, sq, pid = struct.unpack_from("=IHHII", d, 0)
            if tp == nfc.fid and len(d) > 16:
                cmd = d[16]
                if cmd in (NFC_EVENT_TARGETS_FOUND, NFC_EVENT_TARGET_LOST):
                    continue  # handled by periodic check below
        now = time.time()
        if now - last_check >= 2:
            last_check = now
            cur = nfc.targets()
            for uid, info in cur.items():
                if uid not in seen:
                    log(f"tag found uid={uid} sens_res={info[0]} "
                        f"sel_res={info[1]} proto_mask={info[2]}")
            for uid in seen:
                if uid not in cur:
                    log(f"tag lost uid={uid}")
            seen = cur

    log("stopping poll, powering down")
    nfc.cmd(NFC_CMD_STOP_POLL)
    time.sleep(0.3)
    nfc.cmd(NFC_CMD_DEV_DOWN)
    return 0


if __name__ == "__main__":
    sys.exit(main())
