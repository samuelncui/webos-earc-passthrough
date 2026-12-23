#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Query an LG network soundbar over its local control protocol (TCP 9741).

    tests/soundbar.py HOST [MSG ...]      e.g. FUNC_VIEW_INFO SPK_LIST_VIEW_INFO
    tests/soundbar.py HOST --watch SECONDS
    tests/soundbar.py HOST --volume [N]       print the volume, then set it to N
    tests/soundbar.py HOST --eq [N]           print the sound mode, then set it to N (0 Standard,
                                              19 AI Sound Pro: temescal's numbering)
    tests/soundbar.py HOST --model            print the soundbar's model (empty: it gave none)

Each message is {"cmd": "get", "msg": MSG}; replies are printed as JSON. --watch polls the
format of the audio the soundbar receives (s_audio_source of SPK_LIST_VIEW_INFO, e.g. "PCM",
"Dolby Atmos") every 0.5 s and prints each change with the time. The framing and the
fixed AES-256-CBC key are those of the open-source temescal library (Home Assistant's
lg_soundbar integration): 0x10, 4-byte big-endian length, encrypted JSON.
"""
import json
import socket
import struct
import sys
import time

from cryptography.hazmat.primitives import padding
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

KEY = b"T^&*J%^7tr~4^%^&I(o%^!jIJ__+a0 k"
IV = b"'%^Ur7gy$~t+f)%@"


def encrypt(data):
    p = padding.PKCS7(128).padder()
    data = p.update(data) + p.finalize()
    e = Cipher(algorithms.AES(KEY), modes.CBC(IV)).encryptor()
    return e.update(data) + e.finalize()


def decrypt(data):
    d = Cipher(algorithms.AES(KEY), modes.CBC(IV)).decryptor()
    out = d.update(data) + d.finalize()
    u = padding.PKCS7(128).unpadder()
    try:
        return u.update(out) + u.finalize()
    except ValueError:
        return out.rstrip(b"\x00")


def recv_exact(sock, n):
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError
        buf += chunk
    return buf


def send(sock, msg):
    body = encrypt(json.dumps({"cmd": "get", "msg": msg}).encode())
    sock.sendall(b"\x10" + struct.pack(">I", len(body)) + body)


def replies(sock, wait):
    """decoded replies until nothing arrives for WAIT seconds"""
    sock.settimeout(wait)
    while True:
        try:
            if recv_exact(sock, 1) != b"\x10":
                continue
            (n,) = struct.unpack(">I", recv_exact(sock, 4))
            yield json.loads(decrypt(recv_exact(sock, n)).decode(errors="replace"))
        except (socket.timeout, EOFError):
            return


def eq(sock):
    send(sock, "EQ_VIEW_INFO")
    for r in replies(sock, 1):
        mode = (r.get("data") or {}).get("i_curr_eq")
        if mode is not None:
            return mode
    return None


def volume(sock):
    send(sock, "SPK_LIST_VIEW_INFO")
    for r in replies(sock, 1):
        vol = (r.get("data") or {}).get("i_vol")
        if vol is not None:
            return vol
    return None


def model(sock):
    send(sock, "PRODUCT_INFO")
    for r in replies(sock, 1):
        name = (r.get("data") or {}).get("s_model_name")
        if name:
            return name
    return None


def watch(sock, seconds):
    last, end = None, time.time() + seconds
    while time.time() < end:
        send(sock, "SPK_LIST_VIEW_INFO")
        for r in replies(sock, 0.5):
            src = (r.get("data") or {}).get("s_audio_source")
            if src is not None and src.strip() != last:
                last = src.strip()
                now = time.time()
                print(f"{time.strftime('%H:%M:%S', time.localtime(now))}.{int(now % 1 * 1000):03d} "
                      f"soundbar input: {last}", flush=True)
        time.sleep(0.5)


def main():
    host = sys.argv[1]
    sock = socket.create_connection((host, 9741), timeout=5)
    if len(sys.argv) > 3 and sys.argv[2] == "--watch":
        watch(sock, float(sys.argv[3]))
    elif len(sys.argv) > 2 and sys.argv[2] == "--model":
        print(model(sock) or "")
    elif len(sys.argv) > 2 and sys.argv[2] == "--volume":
        print(volume(sock))
        if len(sys.argv) > 3:
            want = int(sys.argv[3])
            # the soundbar ignores a change while it re-syncs its input: check and retry
            for _ in range(5):
                body = encrypt(json.dumps({"cmd": "set", "data": {"i_vol": want},
                                           "msg": "SPK_LIST_VIEW_INFO"}).encode())
                sock.sendall(b"\x10" + struct.pack(">I", len(body)) + body)
                list(replies(sock, 1))
                if volume(sock) == want:
                    break
                time.sleep(1)
            else:
                sys.exit(f"soundbar volume still not {want}")
    elif len(sys.argv) > 2 and sys.argv[2] == "--eq":
        mode = eq(sock)
        print(mode)
        if len(sys.argv) > 3 and mode != int(sys.argv[3]):
            body = encrypt(json.dumps({"cmd": "set", "data": {"i_curr_eq": int(sys.argv[3])},
                                       "msg": "EQ_VIEW_INFO"}).encode())
            sock.sendall(b"\x10" + struct.pack(">I", len(body)) + body)
            list(replies(sock, 1))
            if eq(sock) != int(sys.argv[3]):
                sys.exit(f"soundbar sound mode still not {sys.argv[3]}")
    else:
        for m in sys.argv[2:] or ["FUNC_VIEW_INFO", "SPK_LIST_VIEW_INFO", "SETTING_VIEW_INFO",
                                  "PRODUCT_INFO", "EQ_VIEW_INFO"]:
            send(sock, m)
        for r in replies(sock, 2):
            print(json.dumps(r, ensure_ascii=False))
    sock.close()


if __name__ == "__main__":
    main()
