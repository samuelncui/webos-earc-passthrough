#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Watch real playbacks (any app) and log on one timeline what reached the receiver.

  tests/watch.py --tv HOST --soundbar HOST [--jellyfin URL --jellyfin-token-file FILE
                 --jellyfin-user NAME] [--log FILE]

Sources:
  - the input format an LG network soundbar reports (tests/soundbar.py), polled every 0.5 s;
  - on the TV, over SSH: the plugin log (/tmp/earcpass.log) and the audio service's codec
    reports (NL_SOUND lines of /var/log/messages: input codec, eARC output codec);
  - optionally the Jellyfin session of a user: item, audio track, play method, pause, resume,
    seek and stop (as the client reports them).
Runs until interrupted (Ctrl-C, SIGTERM), then prints a summary per playback: the audio track,
how it was played, the soundbar formats seen and how long the soundbar took to settle after each
start, resume and seek.
"""
import argparse
import json
import queue
import re
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import soundbar  # noqa: E402

events = queue.Queue()
stop = threading.Event()
SETTLE = 10.0  # seconds after an event in which the soundbar is expected to settle


def emit(source, text, **data):
    events.put((time.time(), source, text, data))


def watch_soundbar(host):
    last = None
    while not stop.is_set():
        try:
            sock = socket.create_connection((host, 9741), timeout=5)
            while not stop.is_set():
                soundbar.send(sock, "SPK_LIST_VIEW_INFO")
                for r in soundbar.replies(sock, 0.5):
                    src = (r.get("data") or {}).get("s_audio_source")
                    if src is not None and src.strip() != last:
                        last = src.strip()
                        emit("soundbar", last, format=last)
                time.sleep(0.5)
        except OSError as e:
            emit("soundbar", f"connection: {e}")
            stop.wait(3)


def watch_tv(host, path, name, keep):
    """tail -F PATH on the TV; a pty so that the remote tail ends with the connection"""
    while not stop.is_set():
        p = subprocess.Popen(["ssh", "-tt", "-o", "BatchMode=yes", f"root@{host}", f"tail -n 0 -F {path}"],
                             stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        procs.append(p)
        for line in p.stdout:
            line = line.rstrip("\r\n")
            if keep(line):
                emit(name, re.sub(r"^.*?(NL_SOUND|\[\d+\]) ", r"\1 ", line))
        p.wait()
        stop.wait(3)


class Jellyfin:
    def __init__(self, url, token, user):
        self.url, self.token, self.user = url.rstrip("/"), token, user
        self.uid = next(u["Id"] for u in self.get("/Users") if u["Name"] == user)

    def get(self, path, **params):
        q = "?" + urllib.parse.urlencode(params) if params else ""
        req = urllib.request.Request(self.url + path + q, headers={"Authorization": f'MediaBrowser Token="{self.token}"'})
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.load(r)

    def audio(self, item_id, index):
        """the audio stream INDEX of the item (default: its first audio stream), as text"""
        item = self.get(f"/Users/{self.uid}/Items/{item_id}", Fields="MediaSources")
        streams = [s for s in item["MediaSources"][0]["MediaStreams"] if s["Type"] == "Audio"]
        s = next((s for s in streams if s["Index"] == index), streams[0] if streams else None)
        return s and " ".join(x for x in (s.get("Codec"), s.get("Profile"), f"{s.get('Channels')}ch") if x)

    def watch(self):
        # item id, paused, reported position, audio index, method, poll time, seconds played since
        # the reported position last changed (clients report it every few seconds)
        cur = None
        while not stop.is_set():
            try:
                sessions = self.get("/Sessions", ActiveWithinSeconds=60)
            except OSError as e:
                emit("jellyfin", f"error: {e}")
                stop.wait(5)
                continue
            s = next((s for s in sessions if s.get("UserName") == self.user and s.get("NowPlayingItem")), None)
            now = time.time()
            if not s:
                if cur:
                    emit("jellyfin", "stop", event="stop")
                    cur = None
                stop.wait(0.5)
                continue
            item, ps = s["NowPlayingItem"], s.get("PlayState", {})
            paused, pos, idx = ps.get("IsPaused", False), ps.get("PositionTicks", 0) / 1e7, ps.get("AudioStreamIndex")
            tc = s.get("TranscodingInfo")
            method = ps.get("PlayMethod", "?") + (f", audio {'direct' if tc.get('IsAudioDirect') else 'to ' + str(tc.get('AudioCodec'))}" if tc else "")
            name = " ".join(x for x in (item.get("SeriesName"), item.get("Name")) if x)
            if not cur or cur[0] != item["Id"]:
                if cur:
                    emit("jellyfin", "stop", event="stop")
                emit("jellyfin", f"start {name}: audio {self.audio(item['Id'], idx)}, {method}", event="start",
                     item=name, audio=self.audio(item["Id"], idx), method=method)
            else:
                if paused != cur[1]:
                    emit("jellyfin", "pause" if paused else "resume", event="pause" if paused else "resume")
                played = cur[6] + (0 if cur[1] else now - cur[5])
                if pos != cur[2]:
                    if abs(pos - cur[2] - played) > 15:
                        emit("jellyfin", f"seek to {int(pos // 60)}:{int(pos % 60):02d}", event="seek")
                    played = 0
                if idx != cur[3]:
                    a = self.audio(item["Id"], idx)
                    emit("jellyfin", f"audio track: {a}", event="track", audio=a)
                if method != cur[4]:
                    emit("jellyfin", f"play method: {method}", method=method)
            played = played if cur and cur[0] == item["Id"] else 0
            cur = (item["Id"], paused, pos, idx, method, now, played)
            stop.wait(0.5)


def summary(timeline):
    """per playback: track, method, soundbar formats, settling after start/resume/seek"""
    plays, fmt, pending = [], None, []
    for t, src, text, data in timeline:
        if src == "soundbar" and "format" in data:
            fmt = data["format"]
            for p in plays[-1:]:
                if not p.get("end"):
                    p["formats"].append((t, fmt))
        ev = data.get("event")
        mode = re.search(r"\] (bitstream|decoding) mode \((.*)\)", text) if src == "plugin" else None
        if ev == "start":
            plays.append({"start": t, "item": data["item"], "audio": [data["audio"]], "method": data["method"],
                          "formats": [(t, fmt)], "events": [("start", t)],
                          "modes": [m for mt, m in pending if t - mt < 3]})
            pending = []
        elif mode and (not plays or plays[-1].get("end")):
            pending.append((t, f"{mode.group(1)} ({mode.group(2)})"))
        elif plays and not plays[-1].get("end"):
            p = plays[-1]
            if ev == "stop":
                p["end"] = t
            elif ev in ("pause", "resume", "seek", "track"):
                p["events"].append((ev, t))
                if ev == "track":
                    p["audio"].append(data["audio"])
            elif mode:
                p["modes"].append(f"{mode.group(1)} ({mode.group(2)})")
    lines = []
    for p in plays:
        end = p.get("end", time.time())
        lines.append(f"\n{time.strftime('%H:%M:%S', time.localtime(p['start']))} {p['item']}")
        lines.append(f"  audio: {' -> '.join(p['audio'])}; {p['method']}; earcpass: {', '.join(p['modes']) or 'not used'}")
        dur = {}
        for (t0, f), (t1, _) in zip(p["formats"], p["formats"][1:] + [(end, None)]):
            dur[f] = dur.get(f, 0) + t1 - t0
        lines.append("  soundbar: " + ", ".join(f"{f} {d:.0f}s" for f, d in dur.items() if f))
        for ev, t in p["events"]:
            if ev == "pause":
                lines.append(f"  pause at +{t - p['start']:.0f}s")
                continue
            window = [(ft, f) for ft, f in p["formats"] if t <= ft <= min(t + SETTLE, end)]
            before = [f for ft, f in p["formats"] if ft < t]
            settled = window[-1][1] if window else (before[-1] if before else None)
            delay = window[-1][0] - t if window else 0
            lines.append(f"  {ev} at +{t - p['start']:.0f}s: {settled} after {delay:.1f}s")
    return "\n".join(lines)


procs = []


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tv", required=True)
    ap.add_argument("--soundbar", required=True)
    ap.add_argument("--jellyfin")
    ap.add_argument("--jellyfin-token-file")
    ap.add_argument("--jellyfin-user")
    ap.add_argument("--log")
    a = ap.parse_args()
    threading.Thread(target=watch_soundbar, args=(a.soundbar,), daemon=True).start()
    threading.Thread(target=watch_tv, args=(a.tv, "/tmp/earcpass.log", "plugin", lambda l: bool(l.strip())),
                     daemon=True).start()
    threading.Thread(target=watch_tv, args=(a.tv, "/var/log/messages", "audio", lambda l: '"input_codec"' in l),
                     daemon=True).start()
    if a.jellyfin:
        jf = Jellyfin(a.jellyfin, Path(a.jellyfin_token_file).read_text().strip(), a.jellyfin_user)
        threading.Thread(target=jf.watch, daemon=True).start()
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    log = open(a.log, "a") if a.log else None
    timeline = []
    try:
        while not stop.is_set():
            try:
                ev = events.get(timeout=0.5)
            except queue.Empty:
                continue
            timeline.append(ev)
            t, src, text, _ = ev
            line = f"{time.strftime('%H:%M:%S', time.localtime(t))}.{int(t % 1 * 10)} {src:8} {text}"
            print(line, flush=True)
            if log:
                print(line, file=log, flush=True)
    except KeyboardInterrupt:
        pass
    stop.set()
    for p in procs:
        p.terminate()
    s = "\n=== summary" + summary(timeline)
    print(s, flush=True)
    if log:
        print(s, file=log, flush=True)


if __name__ == "__main__":
    main()
