#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""On the TV: play a media file in an app window, as media apps do (HTML5 video), with the test
player app (tests/player), so the TV's pipeline has the focus and its audio routing and codec
reports are the real ones.

  python3 /tmp/tv-app.py PLAYER_DIR FILE SECONDS

Installs the player from PLAYER_DIR when the installed copy differs, serves FILE over HTTP on
localhost (with byte ranges, as a media server does), launches the player on it, then waits
SECONDS or follows TVPLAY_STEPS="wait:10,pause:3,play:5,seek:20000,track:1,wait:8" (pause/play
then wait the given seconds; seek to milliseconds, or switch the audio track, then wait 1 s;
digital:auto|pcm|passThrough sets the digital sound output, which takes 1 s).
TVPLAY_PAUSED=1 only loads the file, as a player does while it buffers; a play step starts it.
Prints the player's status reports, then closes it.
"""
import http.server
import io
import json
import os
import struct
import subprocess
import sys
import tarfile
import threading
import time
import zlib

player_dir, path, secs = sys.argv[1], sys.argv[2], float(sys.argv[3])
info = json.load(open(os.path.join(player_dir, "appinfo.json")))
app = info["id"]
installed = "/media/developer/apps/usr/palm/applications/" + app
port = 8765
ext = os.path.splitext(path)[1].lstrip(".").lower()
TYPES = {"mkv": "video/x-matroska", "mp4": "video/mp4", "mov": "video/quicktime", "ts": "video/mp2t",
         "m2ts": "video/mp2t", "avi": "video/x-msvideo", "vob": "video/mpeg", "mpg": "video/mpeg"}


def call(url, body, wait=1.2):
    p = subprocess.Popen(["luna-send", "-i", url, json.dumps(body)],
                         stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    time.sleep(wait)
    p.kill()
    out = p.stdout.read().decode(errors="replace").strip().splitlines()
    return out[0] if out else ""


def icon():
    """an 80x80 black PNG"""
    raw = b"".join(b"\0" + b"\0\0\0" * 80 for _ in range(80))
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 80, 80, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def tgz(files):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w:gz") as t:
        for name, data in files:
            ti = tarfile.TarInfo(name)
            ti.size, ti.mode, ti.mtime = len(data), 0o644, int(time.time())
            t.addfile(ti, io.BytesIO(data))
    return buf.getvalue()


def ipk():
    """the player as an ipk (ar archive: debian-binary, control.tar.gz, data.tar.gz)"""
    files = [(n, open(os.path.join(player_dir, n), "rb").read()) for n in sorted(os.listdir(player_dir))]
    files.append(("icon.png", icon()))
    control = (f"Package: {app}\nVersion: {info['version']}\nSection: misc\nPriority: optional\n"
               f"Architecture: all\nMaintainer: {info['vendor']}\nDescription: {info['title']}\n")
    members = [("debian-binary", b"2.0\n"), ("control.tar.gz", tgz([("./control", control.encode())])),
               ("data.tar.gz", tgz([(f"./usr/palm/applications/{app}/{n}", d) for n, d in files]))]
    out = b"!<arch>\n"
    for name, data in members:
        out += f"{name:<16}{int(time.time()):<12}{0:<6}{0:<6}{100644:<8}{len(data):<10}`\n".encode()
        out += data + (b"\n" if len(data) % 2 else b"")
    return out


def install():
    same = all(os.path.exists(os.path.join(installed, n)) and
               open(os.path.join(installed, n), "rb").read() == open(os.path.join(player_dir, n), "rb").read()
               for n in os.listdir(player_dir))
    if same:
        return
    open("/tmp/tv-app.ipk", "wb").write(ipk())
    p = subprocess.Popen(["luna-send", "-i", "luna://com.webos.appInstallService/dev/install",
                          json.dumps({"id": app, "ipkUrl": "/tmp/tv-app.ipk", "subscribe": True})],
                         stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    until = time.time() + 60
    for line in p.stdout:
        state = json.loads(line).get("details", {}).get("state", "") if line.startswith("{") else ""
        if state in ("installed", "failed") or '"returnValue":false' in line or time.time() > until:
            print("install:", state or line.strip()[:200], flush=True)
            break
    p.kill()


statuses = []
started = time.time()
print(f"clock {started:.3f}", flush=True)  # the TV's time of +0.0s


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        size = os.path.getsize(path)
        start, end = 0, size - 1
        rng = self.headers.get("Range", "")
        if rng.startswith("bytes="):
            a, _, b = rng[6:].split(",")[0].partition("-")
            start, end = (int(a), int(b) if b else size - 1) if a else (size - int(b), size - 1)
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        else:
            self.send_response(200)
        self.send_header("Content-Type", TYPES.get(ext, "application/octet-stream"))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(end - start + 1))
        self.end_headers()
        with open(path, "rb") as f:
            f.seek(start)
            left = end - start + 1
            try:
                while left > 0:
                    chunk = f.read(min(left, 1 << 16))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    left -= len(chunk)
            except (BrokenPipeError, ConnectionResetError):
                pass

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        self.send_response(204)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        try:
            s = json.loads(body)
        except ValueError:
            return
        statuses.append(s)
        tracks = ",".join(t["label"] or t["language"] or "?" for t in s.get("audioTracks", []) if t.get("enabled"))
        print(f"status +{time.time() - started:5.1f}s {s['event'][:60]}: time {s['time']:.1f} "
              f"{'paused' if s['paused'] else 'playing'} ready {s['readyState']}"
              f"{' track ' + tracks if tracks else ''}{' ERROR ' + s['error'] if s['error'] else ''}",
              flush=True)


http.server.ThreadingHTTPServer.allow_reuse_address = True
server = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()

install()
base = f"http://127.0.0.1:{port}"
paused = os.environ.get("TVPLAY_PAUSED") == "1"  # load only; TVPLAY_STEPS starts the playback
print("launch:", call("luna://com.webos.applicationManager/launch",
                      {"id": app, "params": {"url": f"{base}/media.{ext}", "report": base + "/status",
                                             "paused": paused}})[:120],
      flush=True)
for _ in range(100):
    if any(s["event"] == ("loadedmetadata" if paused else "playing") for s in statuses):
        break
    time.sleep(0.2)


def command(params):
    call("luna://com.webos.applicationManager/launch", {"id": app, "params": params}, 0.8)


steps = os.environ.get("TVPLAY_STEPS")
if steps:
    for step in steps.split(","):
        what, _, arg = step.partition(":")
        print(f"step +{time.time() - started:5.1f}s {step}", flush=True)
        if what == "digital":
            call("luna://com.webos.settingsservice/setSystemSettings",
                 {"category": "sound", "settings": {"soundOutputDigital": arg}}, 1)
        elif what in ("pause", "play"):
            command({"cmd": what})
            time.sleep(float(arg or 0))
        elif what == "seek":
            command({"seek": int(arg) / 1000})
            time.sleep(1)
        elif what == "track":
            command({"audioTrack": int(arg)})
            time.sleep(1)
        else:
            time.sleep(float(arg or 0))
else:
    time.sleep(secs)
command({"cmd": "stop"})
time.sleep(1)
print("close:", call("luna://com.webos.applicationManager/closeByAppId", {"id": app})[:120])
server.shutdown()
