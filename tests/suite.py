#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the on-TV test matrix (tests/tv-play.sh per case) and write one report per plugin.

  tests/suite.py --tv HOST --soundbar HOST [--mic DEVICE] [--volume N] [--samples DIR]
                 [--out DIR] [--only ID,...] [--report-only]

A case is a TV sound setting, a sample (container, audio codec) and an operation: play, pause /
resume / seek, start after a long load, change of audio track, change of the digital output. The
expected result of each phase of a case follows from the plugin's rules (passthrough only from
the start of a playback, a change of track in passthrough stays in it, ...). For each phase the
report gives the plugin's mode, what the soundbar showed and how long it took to lock, whether
the microphone heard the expected track, and pass or fail. Needs numpy and scipy (tests/mic.py)
and ffprobe. Samples: see DEVELOPMENT.md (Testing on a TV); the names are in CASES below.
"""
import argparse
import datetime
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
from scipy import signal

HERE = Path(__file__).resolve().parent

# setting: label, digital sound output, passthrough turned off in earcpass.conf
SETTINGS = {
    "P": ("直通", "passThrough", False),
    "A": ("自动", "auto", False),
    "C": ("PCM", "pcm", False),
    "D": ("直通 + 插件关闭直通", "passThrough", True),
}
STEPS = "wait:8,pause:5,play:7,seek:20000,wait:7"
STEPS_BD = "wait:8,pause:5,play:7,seek:30000,wait:7"
LOAD = "wait:8,play:12"
MULTI = "wait:7,track:2,wait:7,track:1,wait:7,track:0,wait:5"

# id, plugin, setting, sample, operation, steps, load only first, seconds
CASES = [
    ("E01", "earcpass", "P", "av-truehd-atmos.mkv", "播放", "", False, 15),
    ("E02", "earcpass", "P", "av-dts-core.mkv", "播放", "", False, 15),
    ("E03", "earcpass", "P", "av-dtshd-ma2.mkv", "播放", "", False, 15),
    ("E04", "earcpass", "P", "av-dtsx.mkv", "播放", "", False, 15),
    ("E05", "earcpass", "A", "av-truehd-atmos.mkv", "播放", "", False, 15),
    ("E06", "earcpass", "A", "av-dts-core.mkv", "播放", "", False, 15),
    ("E07", "earcpass", "A", "av-dtshd-ma2.mkv", "播放", "", False, 15),
    ("E08", "earcpass", "A", "av-dtsx.mkv", "播放", "", False, 15),
    ("E09", "earcpass", "C", "av-truehd-atmos.mkv", "播放", "", False, 15),
    ("E10", "earcpass", "C", "av-dtsx.mkv", "播放", "", False, 15),
    ("E11", "earcpass", "D", "av-truehd-atmos.mkv", "播放", "", False, 15),
    ("E12", "earcpass", "D", "av-dtshd-ma2.mkv", "播放", "", False, 15),
    ("E13", "earcpass", "P", "av-truehd-atmos.mp4", "播放", "", False, 15),
    ("E14", "earcpass", "A", "av-truehd-atmos.mp4", "播放", "", False, 15),
    ("E15", "earcpass", "P", "av-truehd-atmos.mkv", "暂停 / 继续 / 跳转", STEPS, False, 30),
    ("E16", "earcpass", "P", "av-dtshd-ma2.mkv", "暂停 / 继续 / 跳转", STEPS, False, 30),
    ("E17", "earcpass", "A", "av-dts-core.mkv", "暂停 / 继续 / 跳转", STEPS, False, 30),
    ("E18", "earcpass", "C", "av-dtsx.mkv", "暂停 / 继续 / 跳转", STEPS, False, 30),
    ("E19", "earcpass", "P", "av-truehd-atmos.mkv", "加载 8 秒后才播放", LOAD, True, 24),
    ("E20", "earcpass", "A", "av-dtshd-ma2.mkv", "加载 8 秒后才播放", LOAD, True, 24),
    ("E21", "earcpass", "P", "av-multi.mkv", "切换音轨", MULTI, False, 30),
    ("E22", "earcpass", "A", "av-multi.mkv", "切换音轨", MULTI, False, 30),
    ("E23", "earcpass", "P", "av-truehd-atmos.mkv", "播放中改数字输出",
     "wait:7,digital:auto,wait:7,digital:passThrough,wait:7", False, 26),
    ("E24", "earcpass", "P", "av-dtsx.mkv", "播放中改数字输出", "wait:7,digital:auto,wait:8", False, 20),
    ("E25", "earcpass", "A", "av-dtshd-ma2.mkv", "播放中改数字输出", "wait:7,digital:passThrough,wait:8",
     False, 20),
    ("E26", "earcpass", "P", "av-eac3.mkv", "播放（对照：电视自己的格式）", "", False, 15),
    ("E27", "earcpass", "A", "av-eac3.mkv", "播放（对照：电视自己的格式）", "", False, 15),
    ("E28", "earcpass", "P", "av-eac3-atmos.mkv", "播放（对照：电视自己的格式）", "", False, 15),
    ("E29", "earcpass", "P", "av-lgmulti.mkv", "切换音轨（对照：电视自己的两种格式）",
     "wait:7,track:1,wait:7,track:0,wait:7", False, 26),
    ("E30", "earcpass", "A", "av-lgmulti.mkv", "切换音轨（对照：电视自己的两种格式）",
     "wait:7,track:1,wait:7,track:0,wait:7", False, 26),
    ("E31", "earcpass", "P", "av-eac3.mkv", "播放中改数字输出（对照：电视自己的格式）",
     "wait:7,digital:auto,wait:8", False, 20),
    ("T01", "demuxers", "P", "real-truehd.m2ts", "播放", "", False, 15),
    ("T02", "demuxers", "P", "real-dtshd.m2ts", "播放", "", False, 15),
    ("T03", "demuxers", "A", "real-truehd.m2ts", "播放", "", False, 15),
    ("T04", "demuxers", "A", "real-dtshd.m2ts", "播放", "", False, 15),
    ("T05", "demuxers", "C", "real-truehd.m2ts", "播放", "", False, 15),
    ("T06", "demuxers", "P", "real-truehd.m2ts", "暂停 / 继续 / 跳转", STEPS_BD, False, 30),
    ("T07", "demuxers", "P", "real-dtshd.m2ts", "暂停 / 继续 / 跳转", STEPS_BD, False, 30),
    ("T08", "demuxers", "P", "real-truehd.m2ts", "加载 8 秒后才播放", LOAD, True, 24),
    ("T09", "demuxers", "P", "real-truehd.m2ts", "切换音轨", "wait:8,track:1,wait:8,track:0,wait:8",
     False, 28),
    ("T10", "demuxers", "P", "real-dtshd.m2ts", "切换音轨", "wait:8,track:1,wait:10", False, 22),
    ("T11", "demuxers", "P", "av-truehd-atmos.ts", "播放", "", False, 15),
    ("T12", "demuxers", "P", "av-dtshd-ma2.ts", "播放", "", False, 15),
    ("T13", "demuxers", "A", "av-truehd-atmos.ts", "播放", "", False, 15),
    ("T14", "demuxers", "P", "probe-dtshd.mp4", "播放", "", False, 15),
    ("T15", "demuxers", "A", "probe-dtshd.mp4", "播放", "", False, 15),
    ("T16", "demuxers", "P", "probe-dtshd.mp4", "暂停 / 继续 / 跳转", "wait:7,pause:5,play:6,seek:12000,wait:6",
     False, 28),
    ("T17", "demuxers", "P", "probe-dts3.avi", "播放", "", False, 15),
    ("T18", "demuxers", "A", "probe-dts3.avi", "播放", "", False, 15),
    ("T19", "demuxers", "P", "probe-dts.vob", "播放", "", False, 15),
    ("T20", "demuxers", "A", "probe-dts.vob", "播放", "", False, 15),
    ("T21", "demuxers", "P", "ctl-eac3.mp4", "播放（对照：电视自己的格式）", "", False, 15),
    ("T22", "demuxers", "P", "ctl-eac3.ts", "播放（对照：电视自己的格式）", "", False, 15),
    ("T23", "demuxers", "P", "probe-ac3.avi", "播放（对照：电视自己的格式）", "", False, 15),
]
OURS = ("truehd", "dts")
PHASE_NAMES = {"load": "加载中（未播放）", "start": "开始", "pause": "暂停", "resume": "继续", "seek": "跳转", "track": "换音轨",
               "digital": "改数字输出"}
QUIET = -33.0  # dB, a track's band-passed mix: below it the source itself is (nearly) silent
SETTLE = {"load": 0.5, "start": 3.0, "track": 3.0, "digital": 3.0, "resume": 2.0, "seek": 2.0, "pause": 0.5}


# ---- samples ----

def tracks_of(path):
    """audio tracks as the player lists them: one per stream id (an M2TS TrueHD stream's AC-3
    core shares its id); each with the index of its first stream among ffprobe's audio streams"""
    out = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "a", "-show_entries",
                          "stream=id,codec_name,profile", "-of", "json", str(path)],
                         capture_output=True, text=True, check=True).stdout
    streams = json.loads(out)["streams"]
    tracks, seen = [], set()
    for i, s in enumerate(streams):
        sid = s.get("id") if s.get("id") not in (None, "N/A") else None
        if sid and sid in seen:
            continue
        seen.add(sid)
        tracks.append({"codec": s["codec_name"], "label": label(s["codec_name"], s.get("profile", "")),
                       "stream": i})
    return tracks, [label(s["codec_name"], s.get("profile", "")) for s in streams]


def label(codec, profile):
    if codec == "truehd":
        return "TrueHD Atmos" if "Atmos" in profile else "TrueHD"
    if codec == "dts":
        return "DTS:X" if "DTS:X" in profile else "DTS-HD MA" if "MA" in profile else \
            "DTS-HD HRA" if "HRA" in profile else "DTS core"
    if codec == "eac3":
        return "E-AC3 Atmos" if "Atmos" in profile else "E-AC3"
    return {"ac3": "AC-3"}.get(codec, codec)


def source_levels(path, out):
    """per audio stream, the level (dB) of every 0.5 s of its mix in tests/mic.py's band"""
    cache = out / f"levels-{path.name}.json"
    if cache.exists():
        return json.loads(cache.read_text())
    sos = signal.butter(4, [150, 3500], "bandpass", fs=48000, output="sos")
    n = len(subprocess.run(["ffprobe", "-v", "error", "-select_streams", "a", "-show_entries",
                            "stream=index", "-of", "csv=p=0", str(path)], capture_output=True,
                           text=True).stdout.split())
    res = []
    for i in range(n):
        raw = subprocess.run(["ffmpeg", "-v", "error", "-i", str(path), "-map", f"0:a:{i}", "-ac", "6",
                              "-ar", "48000", "-f", "s16le", "-"], capture_output=True).stdout
        x = np.frombuffer(raw[: len(raw) // 12 * 12], "<i2").astype(np.float64).reshape(-1, 6).sum(1)
        x = signal.sosfilt(sos, x / 32768) if x.size else x
        res.append([round(10 * np.log10(np.mean(x[k:k + 24000] ** 2) + 1e-20), 1)
                    for k in range(0, len(x) - 23999, 24000)])
    cache.write_text(json.dumps(res))
    return res


def same_content(path, out, n):
    """which audio streams carry the same content (a 3 s excerpt of one found in the other), so
    the microphone cannot tell them apart"""
    cache = out / f"content-{path.name}.json"
    if cache.exists():
        return json.loads(cache.read_text())
    sos = signal.butter(4, [150, 3500], "bandpass", fs=8000, output="sos")
    mixes = []
    for i in range(n):
        raw = subprocess.run(["ffmpeg", "-v", "error", "-i", str(path), "-map", f"0:a:{i}", "-ac", "1",
                              "-ar", "8000", "-f", "s16le", "-"], capture_output=True).stdout
        mixes.append(signal.sosfilt(sos, np.frombuffer(raw[: len(raw) // 2 * 2], "<i2").astype(np.float64)))
    same = [[i == j for j in range(n)] for i in range(n)]
    for i in range(n):
        for j in range(n):
            y = mixes[j]
            for t0 in (5, 10, 15, 20):  # several excerpts: a quiet one alone matches poorly
                w = mixes[i][t0 * 8000:(t0 + 3) * 8000]
                if i == j or len(w) < 24000 or len(y) < len(w):
                    continue
                c = signal.fftconvolve(y, w[::-1], mode="valid")
                cum = np.concatenate([[0.0], np.cumsum(y ** 2)])
                seg = np.sqrt(np.maximum(cum[len(w):] - cum[:-len(w)], 1e-20))[: len(c)]
                if np.max(np.abs(c) / (seg * np.linalg.norm(w) + 1e-20)) > 0.5:
                    same[i][j] = True
    cache.write_text(json.dumps(same))
    return same


def container(sample):
    return {"mkv": "MKV", "mp4": "MP4", "m2ts": "Blu-ray M2TS", "ts": "TS（188 字节）", "avi": "AVI",
            "vob": "VOB（DVD）"}[
        sample.rsplit(".", 1)[1]]


# ---- running ----

def tv(host, cmd, timeout=30):
    return subprocess.run(["ssh", "-o", "BatchMode=yes", f"root@{host}", cmd], capture_output=True,
                          text=True, timeout=timeout).stdout


def clock_offset(host):
    """the TV's clock minus ours, from the shortest of 5 round trips to a waiting python"""
    p = subprocess.Popen(["ssh", "-o", "BatchMode=yes", f"root@{host}",
                          "python3 -u -c \"import sys,time\nfor l in iter(sys.stdin.readline, ''): "
                          "print(repr(time.time()), flush=True)\""],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    best = None
    for _ in range(5):
        a = time.time()
        p.stdin.write("x\n")
        p.stdin.flush()
        r = float(p.stdout.readline())
        b = time.time()
        if best is None or b - a < best[0]:
            best = (b - a, r - (a + b) / 2)
    p.stdin.close()
    p.wait()
    return best[1], best[0]


def run_case(case, args, out):
    cid, plugin, setting, sample, op, steps, load, secs = case
    _, digital, off = SETTINGS[setting]
    conf = "/media/developer/earcpass/earcpass.conf"
    offset, rtt = clock_offset(args.tv)
    meta = {"id": cid, "start": time.time(), "offset": offset, "rtt": rtt,
            "tv_tz": tv(args.tv, "date +%z").strip()}
    env = dict(os.environ, TV_HOST=args.tv, SOUNDBAR=args.soundbar, OUT="external_arc",
               OUT_DIGITAL=digital, TVPLAY_STEPS=steps, TVPLAY_PAUSED="1" if load else "",
               MIC=args.mic, MIC_REC=str(out / f"{cid}.wav"))
    env.pop("SOUNDBAR_VOL", None)
    if off:
        tv(args.tv, f"sed -i 's/^EARCPASS_PASSTHROUGH=1$/EARCPASS_PASSTHROUGH=0/' {conf}")
    try:
        with open(out / f"{cid}.log", "w") as log:
            subprocess.run([str(HERE / "tv-play.sh"), str(Path(args.samples) / sample), str(secs)],
                           stdout=log, stderr=subprocess.STDOUT, env=env, timeout=secs + 300)
    finally:
        if off:
            tv(args.tv, f"sed -i 's/^EARCPASS_PASSTHROUGH=0$/EARCPASS_PASSTHROUGH=1/' {conf}")
    (out / f"{cid}.meta.json").write_text(json.dumps(meta))


# ---- reading a case's log ----

def epoch(hms, ms, day, tz):
    h, m, s = map(int, hms.split(":"))
    return datetime.datetime.combine(day, datetime.time(h, m, s, int(ms or 0) * 1000), tz).timestamp()


def parse(out, cid):
    text = (out / f"{cid}.log").read_text(errors="replace")
    meta = json.loads((out / f"{cid}.meta.json").read_text())
    day = datetime.date.fromtimestamp(meta["start"])
    local_tz = datetime.datetime.now().astimezone().tzinfo
    z = meta["tv_tz"] or "+0000"
    tv_tz = datetime.timezone(datetime.timedelta(hours=int(z[:3]), minutes=int(z[0] + z[3:5])))
    off = meta["offset"]
    r = {"soundbar": [], "steps": [], "status": [], "modes": [], "earc": [], "inputs": [],
         "not_taken": 0, "libs": [], "errors": [], "plugin": [], "lg": {}}

    def fix(t):  # a time of day just after midnight belongs to the next day
        return t + 86400 if t < meta["start"] - 3600 else t

    section = None
    for line in text.splitlines():
        if line.startswith("--- "):
            section = "libs" if "libraries in use" in line else "plugin" if "earcpass.log" in line \
                else "mic" if line.startswith("--- microphone") else "lg" if "LG demuxer plugins" in line \
                else None
            if section == "mic":
                r["mic_summary"] = line.split(": ", 1)[1]
            continue
        if m := re.match(r"mic recording from ([\d.]+)", line):
            r["mic_from"] = float(m[1])
        elif m := re.match(r"player: clock ([\d.]+)", line):
            r["app0"] = float(m[1]) - off
        elif m := re.match(r"(\d\d:\d\d:\d\d)(?:\.(\d{3}))? soundbar input: (.*)", line):
            r["soundbar"].append((fix(epoch(m[1], m[2], day, local_tz)), m[3].strip()))
        elif m := re.match(r"player: step \+\s*([\d.]+)s (\w+)(?::(.*))?", line):
            r["steps"].append((float(m[1]), m[2], m[3]))
        elif m := re.match(r"player: status \+\s*([\d.]+)s (.*?): time ([\d.]+) (\w+)", line):
            r["status"].append((float(m[1]), m[2], float(m[3]), m[4]))
            if "ERROR" in line:
                r["errors"].append(line.split("ERROR", 1)[1].strip())
        elif m := re.match(r"eARC during playback: (.*)", line):
            r["earc_during"] = m[1].strip()
        elif section == "lg" and (m := re.match(r"(bound|LG's) +(libgst\w+\.so)", line)):
            r["lg"][m[2]] = m[1] == "bound"
        elif section == "libs" and (m := re.match(r"(\d+), (\d+): (.*)", line)):
            r["libs"].append((int(m[1]), int(m[2]), m[3].split()))
        elif section == "plugin" and (m := re.match(r"(\d\d:\d\d:\d\d)\.(\d{3}) \[\d+\] (.*)", line)):
            t, msg = fix(epoch(m[1], m[2], day, tv_tz)) - off, m[3]
            r["plugin"].append((t, msg))
            if mm := re.match(r"(bitstream|decoding) mode \((.*)\)", msg):
                r["modes"].append((t, mm[1], mm[2]))
            elif mm := re.match(r"eARC output type (.*)", msg):
                r["earc"].append((t, mm[1]))
            elif mm := re.match(r"earcpass \S+: input (.*)", msg):
                r["inputs"].append((t, mm[1]))
            elif mm := re.search(r"(\d+) frames not taken", msg):
                if msg.startswith("stopped"):
                    r["not_taken"] += int(mm[1])
    mic_json = out / f"{cid}.json"
    r["mic"] = json.loads(mic_json.read_text()) if mic_json.exists() else None
    return r


# ---- expectations and checks ----

def expected_format(mode, track, setting):
    if mode == "bitstream":
        return "DTS:X" if track["label"] == "DTS:X" else "DOLBY ATMOS" if track["codec"] == "truehd" \
            else "DTS AUDIO"
    if mode == "decoding":
        return "PCM"
    if mode == "lg" and setting == "P":
        return "DOLBY ATMOS" if "Atmos" in track["label"] else "DOLBY AUDIO"
    return None


def phases_of(case, tracks, r):
    """the phases of a playback with their expected state (the plugin's rules)"""
    cid, plugin, setting, sample, op, steps, load, secs = case
    app0 = r.get("app0")
    playing = [s for s in r["status"] if s[1] == "playing"]
    stops = [s for s in r["status"] if s[1].startswith('command {"cmd":"stop"')]
    if app0 is None or not playing:
        return []
    t0 = app0 + playing[0][0]
    end = app0 + (stops[0][0] if stops else r["status"][-1][0])
    sett = "P" if setting == "P" else "X"   # X: no passthrough from the start (A, C, D)
    cur = 0

    def start_mode(t):
        if t["codec"] in OURS:
            return "bitstream" if sett == "P" else "decoding"
        return "lg"

    mode = start_mode(tracks[0])
    eff = setting if setting != "D" else "A"
    ph = []
    loaded = [s for s in r["status"] if s[1] == "loadedmetadata"]
    if load and loaded and app0 + loaded[0][0] < t0 - 1:
        ph.append({"kind": "load", "t": app0 + loaded[0][0], "mode": mode, "track": 0, "setting": eff})
    ph.append({"kind": "start", "t": t0, "mode": mode, "track": 0, "setting": eff})
    for rel, what, arg in r["steps"]:
        t = app0 + rel
        if t < t0 - 0.5 or what == "wait" or (what == "play" and load and t <= t0 + 0.5):
            continue
        if what == "pause":
            ph.append({"kind": "pause", "t": t, "mode": mode, "track": cur, "setting": eff})
        elif what == "play":
            ph.append({"kind": "resume", "t": t, "mode": mode, "track": cur, "setting": eff})
        elif what == "seek":
            ph.append({"kind": "seek", "t": t, "mode": mode, "track": cur, "setting": eff})
        elif what == "track":
            cur = int(arg)
            ours = tracks[cur]["codec"] in OURS
            mode = ("bitstream" if mode == "bitstream" else "decoding") if ours else "lg"
            ph.append({"kind": "track", "t": t, "mode": mode, "track": cur, "setting": eff})
        elif what == "digital":
            eff = {"passThrough": "P", "auto": "A", "pcm": "C"}[arg]
            if mode == "bitstream" and eff != "P":
                mode = "decoding"
            ph.append({"kind": "digital", "t": t, "mode": mode, "track": cur, "setting": eff,
                       "arg": arg})
    for i, p in enumerate(ph):
        p["end"] = ph[i + 1]["t"] if i + 1 < len(ph) else end
        p["expect_fmt"] = None if p["kind"] in ("pause", "load") else expected_format(p["mode"], tracks[p["track"]],
                                                                            p["setting"])
        p["expect_heard"] = not (p["kind"] in ("pause", "load") or p["mode"] == "none")
    return ph


def soundbar_in(r, p):
    """(shown at the end of the phase, seconds until the expected format was shown for good)"""
    readings = r["soundbar"]

    def at(t):
        cur = None
        for tt, f in readings:
            if tt <= t:
                cur = f
        return cur

    shown = at(p["end"] - 0.3)
    lock = None
    if p["expect_fmt"] and shown == p["expect_fmt"]:
        lock = 0.0
        for tt, f in readings:
            if p["t"] < tt <= p["end"] - 0.3 and f != p["expect_fmt"]:
                lock = None
            if p["t"] < tt <= p["end"] - 0.3 and f == p["expect_fmt"] and lock is None:
                lock = tt - p["t"]
        if lock is None:
            lock = 0.0
    seen = []
    for tt, f in readings:
        if p["t"] < tt <= p["end"] and f != "NO SIGNAL" and (not seen or seen[-1] != f):
            seen.append(f)
    return shown, lock, seen


def media_pos(r, t):
    """the sample's position at time t, from the player's status reports"""
    last = None
    for rel, ev, mt, state in r["status"]:
        if r["app0"] + rel <= t:
            last = (r["app0"] + rel, mt, state)
    if not last:
        return None
    return last[1] + (t - last[0]) if last[2] == "playing" else last[1]


def mic_in(r, p, labels, levels, stream):
    m = r.get("mic")
    if not m or "mic_from" not in r:
        return None
    settle = SETTLE[p["kind"]]
    ws = [w for w in m["windows"] if r["mic_from"] + w["t"] >= p["t"] + settle
          and r["mic_from"] + w["t"] + m["window"] <= p["end"]]
    quiet = 0
    if p["expect_heard"] and levels and levels[stream]:
        loud = []
        for w in ws:
            pos = media_pos(r, r["mic_from"] + w["t"])
            seg = levels[stream][int(pos / 0.5):int((pos + m["window"]) / 0.5)] if pos is not None else []
            lvl = 10 * np.log10(np.mean(np.power(10, np.array(seg) / 10))) if seg else 0.0
            if lvl >= QUIET or w["heard"]:  # a quiet passage still heard counts
                loud.append(w)
        quiet = len(ws) - len(loud)
        ws = loud
    if not ws:
        return {"n": 0, "quiet": quiet}
    heard = [w for w in ws if w["heard"]]
    by = {}
    for w in heard:
        by[labels[w["track"]]] = by.get(labels[w["track"]], 0) + 1
    over = (sum(w["db"] for w in heard) / len(heard) - m["noise_db"]) if heard else None
    level = 10 * np.log10(np.mean([10 ** (w["db"] / 10) for w in ws])) - m["noise_db"]
    return {"n": len(ws), "heard": len(heard), "by": by, "over": over, "quiet": quiet, "level": level}


def evaluate(case, r, tracks, labels, levels, same):
    cid, plugin, setting, sample, op, steps, load, secs = case
    ph = phases_of(case, tracks, r)
    fails = []
    if not ph:
        fails.append("播放没有开始（播放器没有报告 playing）")
    for p in ph:
        p["shown"], p["lock"], p["seen"] = soundbar_in(r, p)
        p["mic"] = mic_in(r, p, labels, levels, tracks[p["track"]]["stream"])
        p["fails"] = []
        if p["expect_fmt"] and p["shown"] != p["expect_fmt"]:
            p["fails"].append(f"回音壁显示 {p['shown']}，应为 {p['expect_fmt']}")
        mi = p["mic"]
        if mi and mi["n"]:
            frac = mi["heard"] / mi["n"]
            if p["expect_heard"] and frac < 0.5:
                p["fails"].append(f"mic 只在 {mi['heard']}/{mi['n']} 个窗口听到")
            if not p["expect_heard"] and frac > 0.34:
                p["fails"].append(f"应当无声，mic 在 {mi['heard']}/{mi['n']} 个窗口听到")
            if len(tracks) > 1 and p["expect_heard"] and mi["by"]:
                top = max(mi["by"], key=mi["by"].get)
                want = tracks[p["track"]]["stream"]
                ok = [labels[j] for j in range(len(labels)) if same[want][j]]
                if top not in ok:
                    p["fails"].append(f"听到的是 {top} 音轨，应为 {tracks[p['track']]['label']}")
        elif mi is None:
            p["fails"].append("没有 mic 录音")
        fails += [f"{PHASE_NAMES[p['kind']]}：{f}" for f in p["fails"]]
    # the plugin's modes in order (a run of one mode counts once)
    want = []
    for p in ph:
        if p["mode"] in ("bitstream", "decoding") and (not want or want[-1] != p["mode"]):
            want.append(p["mode"])
    got = []
    for _, m, _ in r["modes"]:
        if not got or got[-1] != m:
            got.append(m)
    if got != want:
        fails.append(f"插件模式 {' → '.join(got) or '未调用'}，应为 {' → '.join(want) or '未调用'}")
    if r["not_taken"]:
        fails.append(f"{r['not_taken']} 帧未被打包")
    if r["errors"]:
        fails.append("播放器报错：" + "; ".join(r["errors"]))
    busy = max(r["libs"], key=lambda x: x[1])[2] if r["libs"] else []
    lib = {"mp4": "libgstisomp4.so", "ts": "libgstmpegtsdemux.so", "m2ts": "libgstmpegtsdemux.so",
           "avi": "libgstavi.so", "vob": "libgstmpegpsdemux.so"}.get(sample.rsplit(".", 1)[1])
    if lib and not r["lg"].get(lib):
        fails.append(f"{lib} 没有换成本项目的版本")
    if len(ph) == 1 and steps == "" and ph[0]["mode"] in ("bitstream", "decoding"):
        e = r.get("earc_during", "")
        v = e.split(",")
        if ph[0]["mode"] == "bitstream" and e != "2,6,0,0,0":
            fails.append(f"eARC 输出类型 {e}，应为 2,6,0,0,0")
        if ph[0]["mode"] == "decoding" and setting != "C" and not (len(v) > 2 and v[1] == "1" and int(v[2]) >= 6):
            fails.append(f"eARC 输出类型 {e}，应为多声道 PCM（2,1,6+,…）")
    return ph, fails, busy


# ---- report ----

MODE_ZH = {"bitstream": "直通", "decoding": "解码 PCM", "lg": "电视自己解码", "none": "未调用"}


def heard_short(mi):
    if not mi or not mi.get("n"):
        return "—"
    f = mi["heard"] / mi["n"]
    return "听到" if f >= 0.5 else "静音" if f <= 0.34 else "部分"


def heard_text(mi, expect):
    if mi is None:
        return "无录音"
    q = f"；片源静音段 {mi['quiet']} 个窗口不计" if mi.get("quiet") else ""
    if not mi["n"]:
        return "—" + (f"（{q[1:]}）" if q else "")
    if not mi["heard"]:
        return f"静音（0/{mi['n']}{q}）"
    tracks = "、".join(f"{k}" for k in mi["by"])
    return f"听到 {mi['heard']}/{mi['n']}（{tracks}，{mi['over']:+.0f} dB{q}）"


def report(plugin, results, env, path):
    rows = [x for x in results if x["case"][1] == plugin]
    ok = sum(1 for x in rows if not x["fails"])
    L = []
    title = {"earcpass": "earcpass（TrueHD / DTS 直通与解码）",
             "demuxers": "LG 读取器副本（MP4、TS、Blu-ray M2TS、AVI、VOB 里的 TrueHD / DTS）"}[plugin]
    L.append(f"# 测试报告：{title}\n")
    L.append(f"- 时间：{env['date']}；结果：**{ok}/{len(rows)} 通过**")
    L.append(f"- 电视：{env['tv']}；回音壁：LG S80TR（eARC），音量 {env['volume']}；mic：{env['mic']}，放在音箱前")
    L.append(f"- 插件：{env['plugins']}")
    L.append("- 方法：tests/suite.py 逐项用 tests/tv-play.sh 在测试播放器（应用窗口里的 HTML5 video，和 Jellyfin 网页客户端"
             "同样的播放方式）里播放，屏幕关闭；回音壁显示由它的网络协议读取（tests/soundbar.py），插件模式取自 "
             "/tmp/earcpass.log，eARC 输出类型取自 ALSA 控件（播放第 8 秒），读取文件用的解封装器取自播放进程加载的库。")
    L.append("- 能否听到：mic 录音每 0.5 秒取 3 秒窗口，与样片每条音轨做互相关（tests/mic.py）；相关 ≥ 0.3，"
             "或 ≥ 0.12 且相邻窗口在同一音轨里的位置前后衔接，记为听到（实测静音时相关不超过 0.09，位置随机跳）。括号里是匹配到的音轨和高出底噪的分贝数。每个阶段开头留出回音壁锁定的时间"
             "（开始、换音轨、改设置 3 秒，继续、跳转 2 秒）；片源本身安静（该音轨在 150 Hz–3.5 kHz 的电平"
             "低于 −33 dB，按播放器报告的播放位置算）而又没听到的窗口不计。")
    L.append("- 判定：每个阶段的回音壁显示、是否听到（暂停和加载中应无声）、插件模式序列、未打包帧数为 0、播放器无报错，"
             "单阶段用例另查 eARC 输出类型；预期由插件规则推出（直通只在播放开始时进入；直通中换 TrueHD/DTS "
             "音轨保持直通；播放中途进来的、或设置改回直通，都解码到下次播放）。\n")
    L.append("电视设置：声音输出均为“仅 eARC 回音壁”，eARC 开；“直通 / 自动 / PCM”是数字声音输出。"
             "eARC 输出类型（第 2 位编码，第 3 位声道，第 5 位是否经电视混音）：`2,6,0,0,0` 码流直通（TrueHD/MAT 通道，"
             "DTS 也走它）；`2,5,0,0,0` E-AC3 直通；`2,1,6,0,x` 6 声道 PCM；`2,1,0,0,1` 双声道 PCM（数字输出 PCM）；"
             "`2,7,0,0,1` 电视把混音后的 PCM 编成 Dolby MAT（数字输出自动）。\n")
    notes = Path(path).with_name(f"notes-{plugin}.md")
    if notes.exists():
        L.append(notes.read_text().strip() + "\n")
    L.append("## 总表\n")
    L.append("| 编号 | 电视设置 | 文件格式 | 音频编码 | 操作 | 插件模式 | 回音壁显示 | eARC | 能否听到 | 结果 |")
    L.append("|---|---|---|---|---|---|---|---|---|---|")
    for x in rows:
        cid, _, setting, sample, op, steps, load, secs = x["case"]
        ph, r = x["phases"], x["r"]
        codecs = " / ".join(t["label"] for t in x["tracks"]) if "track" in op or cid in ("E21", "E22") \
            else x["tracks"][0]["label"]
        modes = []
        for _, m, why in r["modes"]:
            z = MODE_ZH[m]
            if not modes or modes[-1] != z:
                modes.append(z)
        mode_txt = " → ".join(modes) if modes else "未调用"
        sb = " → ".join((p["shown"] or "—") if p["kind"] not in ("pause", "load") else
                        f"（{PHASE_NAMES[p['kind']][:2]}）" for p in ph) or "—"
        heard = " / ".join(heard_short(p["mic"]) for p in ph) or "—"
        res = "✅" if not x["fails"] else "❌"
        L.append(f"| {cid} | {SETTINGS[setting][0]} | {container(sample)} | {codecs} | {op} | {mode_txt} | "
                 f"{sb} | {r.get('earc_during', '—')} | {heard} | {res} |")
    L.append("\n“回音壁显示”“能否听到”按阶段列出，用 → 或 / 分隔，阶段见下面的明细。\n")
    fails = [x for x in rows if x["fails"]]
    L.append("## 未通过\n")
    if not fails:
        L.append("无。\n")
    for x in fails:
        L.append(f"- **{x['case'][0]}**：" + "；".join(x["fails"]))
    if fails:
        L.append("")
    pairs = {}
    for x in rows:
        cid, _, setting, sample, op, steps, load, secs = x["case"]
        if op == "播放" and setting in ("P", "A") and x["phases"] and x["phases"][0]["mic"] \
                and x["phases"][0]["mic"].get("heard"):
            pairs.setdefault(sample, {})[setting] = (cid, x["phases"][0]["mic"]["over"])
    pairs = {k: v for k, v in pairs.items() if len(v) == 2}
    if pairs:
        L.append("## 直通与解码的响度（同一文件、同一段；听到片源的窗口的 mic 电平，高于底噪）\n")
        L.append("| 文件 | 直通 | 解码（自动） | 差 |")
        L.append("|---|---|---|---|")
        for sample, v in pairs.items():
            d = v["A"][1] - v["P"][1]
            L.append(f"| `{sample}` | {v['P'][0]}：{v['P'][1]:+.1f} dB | {v['A'][0]}：{v['A'][1]:+.1f} dB | "
                     f"{d:+.1f} dB{' ⚠️' if abs(d) > 6 else ''} |")
        L.append("\n回音壁对 Dolby / DTS 码流和对 PCM 用同一音量；差超过 6 dB（⚠️）说明某一路的电平不对。\n")
    L.append("## 明细\n")
    for x in rows:
        cid, _, setting, sample, op, steps, load, secs = x["case"]
        r = x["r"]
        L.append(f"### {cid}：{SETTINGS[setting][0]}，{container(sample)}，{op}\n")
        L.append(f"样片 `{sample}`，音轨：" + "、".join(f"{i}. {t['label']}" for i, t in enumerate(x["tracks"])) +
                 (f"；操作 `{steps}`" if steps else "") + ("；先只加载" if load else "") +
                 f"；读取：{'、'.join(l.replace('libgst', '').replace('.so', '') for l in x['busy']) or '—'}" +
                 "".join(f"；{t} 内容相同，mic 分不出" for t in x["twins"]) + "\n")
        L.append("| 阶段 | 时间（s） | 预期 | 回音壁显示（锁定用时） | mic | 结果 |")
        L.append("|---|---|---|---|---|---|")
        t0 = x["phases"][0]["t"] if x["phases"] else 0
        for p in x["phases"]:
            name = PHASE_NAMES[p["kind"]] + (f" {p.get('arg')}" if p["kind"] == "digital" else "") + \
                (f" → {x['tracks'][p['track']]['label']}" if p["kind"] == "track" else "")
            exp = "无声" if p["kind"] in ("pause", "load") else \
                f"{MODE_ZH[p['mode']]}，{p['expect_fmt'] or '不检查'}"
            seen = " → ".join(p["seen"]) or "—"
            lock = f"（{p['lock']:.1f} s）" if p["lock"] is not None and p["expect_fmt"] else ""
            L.append(f"| {name} | {p['t'] - t0:.1f}–{p['end'] - t0:.1f} | {exp} | {seen}{lock} | "
                     f"{heard_text(p['mic'], p['expect_heard'])} | {'✅' if not p['fails'] else '❌ ' + '；'.join(p['fails'])} |")
        notes = []
        if r["modes"]:
            notes.append("插件：" + "，".join(f"{MODE_ZH[m]}（{why}）" for _, m, why in r["modes"]))
        if r["earc"]:
            notes.append("eARC 输出类型变化：" + " → ".join(v for _, v in r["earc"]))
        notes.append(f"未打包帧 {r['not_taken']}")
        if r.get("mic_summary"):
            notes.append(f"mic：{r['mic_summary']}")
        L.append("\n" + "；".join(notes) + f"。日志 `{x['log']}`\n")
    Path(path).write_text("\n".join(L) + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tv", required=True)
    ap.add_argument("--soundbar", required=True)
    ap.add_argument("--mic", default="plughw:0,0")
    ap.add_argument("--volume", type=int, default=3)
    ap.add_argument("--samples", default=str(HERE.parent / "build" / "samples"))
    ap.add_argument("--out", default=str(HERE.parent / "build" / "suite"))
    ap.add_argument("--only", default="")
    ap.add_argument("--report-only", action="store_true")
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    only = set(filter(None, args.only.split(",")))
    cases = [c for c in CASES if not only or c[0] in only]
    if not args.report_only:
        subprocess.run([sys.executable, "-I", str(HERE / "soundbar.py"), args.soundbar, "--volume",
                        str(args.volume)], check=True, stdout=subprocess.DEVNULL)
        for c in cases:
            print(f"{time.strftime('%H:%M:%S')} {c[0]} {c[3]} {c[4]}", flush=True)
            run_case(c, args, out)
        info = tv(args.tv, "sha256sum /media/developer/earcpass/plugins/*.so; f=/tmp/si.$$; "
                  "luna-send -i luna://com.webos.service.tv.systemproperty/getSystemInfo "
                  "'{\"keys\":[\"modelName\",\"firmwareVersion\",\"sdkVersion\"]}' >$f 2>&1 & p=$!; "
                  "sleep 1.5; kill $p; head -c 300 $f; rm -f $f")
        (out / "env.json").write_text(json.dumps({"date": time.strftime("%Y-%m-%d %H:%M"), "info": info,
                                                  "volume": args.volume, "mic": args.mic}))
    envj = json.loads((out / "env.json").read_text())
    shas = re.findall(r"([0-9a-f]{64})\s+\S*/(libgst\w+\.so)", envj["info"])
    model = re.search(r'"modelName":"([^"]*)"', envj["info"])
    fw = re.search(r'"firmwareVersion":"([^"]*)"', envj["info"])
    sdk = re.search(r'"sdkVersion":"([^"]*)"', envj["info"])
    env = {"date": envj["date"], "volume": envj["volume"],
           "mic": "DJI Wireless Mic Rx（USB）" if "plughw:0" in envj["mic"] else envj["mic"],
           "tv": f"LG {model[1] if model else '?'}，固件 {fw[1] if fw else '?'}，webOS SDK {sdk[1] if sdk else '?'}",
           "plugins": "；".join(f"{n} sha256 {h[:12]}…" for h, n in shas)}
    results = []
    for c in CASES:
        if not (out / f"{c[0]}.meta.json").exists():  # not run, or still running
            continue
        tracks, labels = tracks_of(Path(args.samples) / c[3])
        levels = source_levels(Path(args.samples) / c[3], out)
        same = same_content(Path(args.samples) / c[3], out, len(labels))
        r = parse(out, c[0])
        ph, fails, busy = evaluate(c, r, tracks, labels, levels, same)
        twins = sorted({" 与 ".join(sorted({labels[j] for j in range(len(labels)) if same[i][j]}))
                        for i in range(len(labels)) if len({labels[j] for j in range(len(labels)) if same[i][j]}) > 1})
        results.append({"case": c, "r": r, "phases": ph, "fails": fails, "busy": busy, "tracks": tracks,
                        "log": str(out / f"{c[0]}.log"), "twins": twins})
    for plugin in ("earcpass", "demuxers"):
        path = out / f"report-{plugin}.md"
        report(plugin, results, env, path)
        print(path)


if __name__ == "__main__":
    main()
