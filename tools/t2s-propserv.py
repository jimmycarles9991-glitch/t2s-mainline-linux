#!/usr/bin/env python3
"""Minimal Android legacy property service (old socket protocol).

Binds /dev/socket/property_service and serves Bionic's old
property protocol: 128-byte requests {u32 cmd, name[32], value[92]}.
cmd=1 SETPROP -> store + reply {1, 0}; cmd=2 GETPROP -> reply
{2, len} + value bytes. Bionic clients (tzdaemon) fall back to
/dev/__properties__ files for reads when present; the socket path
is what tzdaemon uses when they are absent. Run as root.
"""
import os
import socket, os
import struct
import threading

SOCK_PATH = "/dev/socket/property_service"
props = {}
lock = threading.Lock()


def handle(conn):
    try:
        data = conn.recv(4096)
        if len(data) < 128:
            return
        cmd, = struct.unpack_from("<I", data, 0)
        name = data[4:36].split(b"\0")[0].decode("utf-8", "replace")
        value = data[36:128].split(b"\0")[0].decode("utf-8", "replace")
        if cmd == 1:  # SETPROP
            with lock:
                props[name] = value
            conn.sendall(struct.pack("<II", 1, 0))
        elif cmd == 2:  # GETPROP (legacy response: {cmd, len} + value)
            with lock:
                v = props.get(name, "").encode()
            conn.sendall(struct.pack("<II", 2, len(v)) + v)
    except OSError:
        pass
    finally:
        conn.close()


def main():
    os.makedirs("/dev/socket", exist_ok=True)
    try:
        os.unlink(SOCK_PATH)
    except FileNotFoundError:
        pass
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.bind(SOCK_PATH)
    os.chmod("/dev/socket/property_service", 0o777)
    s.listen(16)
    while True:
        conn, _ = s.accept()
        threading.Thread(target=handle, args=(conn,), daemon=True).start()


if __name__ == "__main__":
    main()
