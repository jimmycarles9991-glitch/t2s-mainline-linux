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
import ctypes
import glob
import os
import select
import signal
import socket
import struct
import subprocess
import threading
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



URI_PREFIXES = [
    "", "http://www.", "https://www.", "http://", "https://", "tel:", "+tel:",
    "sms:", "sms:", "geo:", "geo:", "tel:", "mailto:", "mailto:", "ftp://",
    "ftp://", "http://", "https://", "http://www.", "https://www.",
    "http://", "https://", "urn:", "urn:", "urn:nfc:", "urn:nfc:wkt",
    "urn:nfc:wkt:", "urn:nfc:ext:", "urn:nfc:ext:", "http://www.",
    "https://www.", "http://", "https://", "tel:", "mailto:",
]


def parse_ndef(mem):
    """Return ('text', str) or ('uri', url) or None from raw tag memory."""
    i = 16  # NDEF TLV starts at page 4
    if i + 2 > len(mem) or mem[i] != 0x03:
        return None
    ln = mem[i + 1]
    i += 2
    if ln == 0xFF:
        ln = int.from_bytes(mem[i:i + 2], "big")
        i += 2
    rec = mem[i:i + ln]
    if len(rec) < 4 or (rec[0] & 0x07) != 1:
        return None
    typelen = rec[1]
    pos = 2
    if rec[0] & 0x10:  # SR: short record, 1-byte payload length
        plen = rec[pos]; pos += 1
    else:
        plen = int.from_bytes(rec[pos:pos + 4], "big"); pos += 4
    idlen = 0
    if rec[0] & 0x08:  # ID present: 1-byte id length after payload length
        idlen = rec[pos]; pos += 1
    typ = rec[pos:pos + typelen]; pos += typelen + idlen
    payload = rec[pos:pos + plen]
    if typ == b"T" and payload:
        langlen = payload[0] & 0x3F
        return ("text", payload[1 + langlen:].decode("utf-8", "replace"))
    if typ == b"U" and payload:
        code = payload[0]
        prefix = URI_PREFIXES[code] if code < len(URI_PREFIXES) else ""
        return ("uri", prefix + payload[1:].decode("utf-8", "replace"))
    return None


class Notifier:
    """GNOME notifications via notify-send on the alarm user session.

    The session bus rejects root, so notifications run as user
    `alarm` via runuser. Link notifications use notify-send's
    -A/--wait action support: a background thread blocks on the
    action name and opens the URL with xdg-open when clicked.
    """

    def __init__(self):
        self.ok = True

    def pump(self):
        pass

    def open_url(self, url):
        if not url.startswith(("http://", "https://", "tel:", "mailto:", "sms:")):
            log(f"refusing to open non-web uri: {url!r}")
            return
        wl = glob.glob("/run/user/1000/wayland-*")
        wl = os.path.basename(wl[0]) if wl else "wayland-1"
        log(f"opening {url}")
        subprocess.Popen(
            ["runuser", "-u", "alarm", "--", "env",
             "XDG_RUNTIME_DIR=/run/user/1000", f"WAYLAND_DISPLAY={wl}",
             "xdg-open", url],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def notify(self, summary, body, url=None):
        argv = ["runuser", "-u", "alarm", "--", "env",
                "XDG_RUNTIME_DIR=/run/user/1000",
                "DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus",
                "notify-send", "-a", "t2s-nfc", "-t",
                "60000" if url else "10000"]
        if url:
            argv += ["-A", "open=Open link", "-w"]
        argv += [summary, body]
        try:
            if url:
                proc = subprocess.Popen(argv, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, text=True)

                def waiter():
                    try:
                        out = proc.communicate(timeout=120)[0]
                    except Exception:
                        return
                    if out.strip() == "open":
                        self.open_url(url)

                threading.Thread(target=waiter, daemon=True).start()
                log(f"notification sent (link, awaiting click): {summary!r}")
            else:
                subprocess.run(argv, timeout=10, check=True)
                log(f"notification sent: {summary!r} body={body!r}")
        except Exception as e:
            log(f"notify failed: {e}")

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

    def read_tag(self, uid, tidx_hint):
        """Activate target (T2T) and READ all pages -> raw memory bytes.

        Discovery churns target indices every cycle, so look the UID
        up fresh and retry connect until it sticks."""
        libc = ctypes.CDLL("libc.so.6", use_errno=True)
        fd = None
        last_err = None
        for attempt in range(20):
            tidx = tidx_hint if attempt == 0 else None
            if tidx is None:
                cur = self.targets()
                if uid not in cur:
                    time.sleep(0.4)
                    continue
                tidx = cur[uid][3]
            fd = libc.socket(39, 5, 0)  # AF_NFC, SOCK_SEQPACKET, SOCKPROTO_RAW
            addr = struct.pack("=HxxIII", 39, 0, tidx, 2)  # NFC_PROTO_MIFARE
            buf = ctypes.create_string_buffer(addr, len(addr))
            if libc.connect(fd, buf, len(addr)) < 0:
                last_err = ctypes.get_errno()
                libc.close(fd)
                fd = None
                time.sleep(0.4)
                continue
            break
        if fd is None:
            raise OSError(f"connect errno={last_err}")

        def xchg(cmd):
            if libc.send(fd, bytes(cmd), len(cmd), 0) < 0:
                return None
            p = select.poll()
            p.register(fd, select.POLLIN)
            if not p.poll(2500):
                return None
            b = ctypes.create_string_buffer(1024)
            n = libc.recv(fd, b, 1024, 0)
            return b.raw[:n] if n >= 0 else None

        time.sleep(0.2)
        mem = b""
        try:
            for pg in range(0, 48, 4):
                r = None
                for _ in range(3):
                    r = xchg([0x30, pg])
                    if r is not None:
                        break
                    time.sleep(0.3)
                if r is None:
                    break
                if len(r) == 17 and r[0] == 0:
                    r = r[1:]
                mem += r
                time.sleep(0.15)
        finally:
            libc.close(fd)
        return mem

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
                        at.get(3, b"").hex(),
                        struct.unpack("=I", at[4][:4])[0])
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
    notifier = Notifier()
    nfc.cmd(NFC_CMD_START_POLL, with_poll_mask=True)

    seen = {}
    last_check = 0.0
    while running:
        notifier.pump()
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
                    # read NDEF content and notify (text or clickable link)
                    try:
                        # poll stays running: STOP_POLL would clear the
                        # target list and connect() would fail EINVAL
                        mem = nfc.read_tag(uid, info[3])
                        log(f"read {len(mem)} bytes: {mem[:48].hex(' ')}")
                        parsed = parse_ndef(mem)
                        if parsed and parsed[0] == "text":
                            notifier.notify("NFC tag", parsed[1])
                        elif parsed and parsed[0] == "uri":
                            notifier.notify("NFC link", parsed[1], url=parsed[1])
                        elif parsed:
                            notifier.notify("NFC tag", str(parsed[1]))
                        else:
                            notifier.notify("NFC tag", f"uid={uid} (no NDEF text/URI)")
                    except Exception as e:
                        log(f"tag read failed for {uid}: {e}")
                    finally:
                        nfc.cmd(NFC_CMD_STOP_POLL)
                        time.sleep(0.3)
                        nfc.cmd(NFC_CMD_START_POLL, with_poll_mask=True)
                        seen[uid] = info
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
