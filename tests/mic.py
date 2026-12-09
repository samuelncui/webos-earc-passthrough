#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""What was heard, and was it only the track's sound? Compares a room recording with a sample's
audio tracks.

  tests/mic.py REC.wav TRACK0.raw [TRACK1.raw ...] [--events T1,T2,...]
      (tracks: 48 kHz s16le, 6 channels; empty files are skipped; events: seconds from the start
       of the recording at which the content may change: the start of the playback, a pause, a
       resume, a seek, a change of track)

The recording (48 kHz, first channel) and each track's mix are band-passed (150 Hz - 3.5 kHz)
and brought to 8 kHz. Every 0.5 s, a 3 s window of the recording is matched against every
track at every position (normalised cross-correlation); the best match gives the track, the
position in it and the correlation. A window counts as heard at a correlation of MATCH, or of
FOLLOW when a neighbouring window matches the same track at the position that follows on (a quiet
or diffuse passage: in silence the best positions jump at random). The noise floor is the first
second of the recording, which tv-play.sh starts before the player.

The heard windows then align the recording with the content: a run of them with the same content
(tracks with the same audio count as one) at the same offset between recording time and track
position is a stretch of playback. Between two stretches the content changed at an event in the
gap: the stretch before ends at the first such event, the next begins at the last (without one,
they meet in the middle of the last window before); the first stretch begins at the last event
before it, the last one ends at the first event after it. In a stretch, the track at the aligned
position, its level fitted to the recording's (per band, the median difference over +-1.5 s where
its windows were heard), is what the recording should have, 10 ms by 10 ms (a band's noise floor
here: its quietest 5 % of frames, as the first second may already have sound):
- extra sound: EXTRA dB or more over the aligned track in each band of EXTRA_BANDS, allowing for
  the room's reverberation (DECAY dB per frame) and SLACK frames of misalignment: a click or a
  noise burst (where the room and the speakers render the content's own sound differently, the
  difference stays in some of the bands);
- a dropout: DROP s or more in which the aligned track has sound (150 Hz - 3.5 kHz, CONTENT dB
  over the noise floor) but the recording is within SILENT dB of the noise floor.
With --events, the content counts as heard after an event from the start of the first heard
window at or after it.

Writes REC.json, with the stretches, the extra sounds and dropouts (start, length) and the events,
and prints one line: noise floor, windows heard, the tracks heard and their level over the noise
floor, then the extra sounds and dropouts (start, in seconds from the start of the recording) and,
with --events, how long after each event the content was heard.
"""
import argparse
import json
import os
import subprocess
import tempfile
import warnings

import numpy as np
from scipy import signal
from scipy.io import wavfile


def read_wav(path):
    """wavfile.read, also for a recording that ffmpeg left unfinished (no sizes in its header, a
    partial last frame): its whole frames, rewritten by ffmpeg"""
    try:
        return wavfile.read(path)
    except ValueError:
        with tempfile.TemporaryDirectory() as d:
            fixed = os.path.join(d, "rec.wav")
            subprocess.run(["ffmpeg", "-v", "quiet", "-i", path, "-c:a", "pcm_s24le", fixed], check=True)
            return wavfile.read(fixed)


FS, RATE, WIN, HOP = 48000, 8000, 3.0, 0.5
MATCH = 0.3  # heard from this correlation on (silence stays below 0.1)
FOLLOW = 0.12  # or from this one, when the next or previous window matches the same track 0.5 s on
SAME = 0.1  # s: windows whose offsets differ by less belong to the same stretch
FRAME = 0.01  # s
EXTRA = 20.0  # dB over the aligned track in every band of EXTRA_BANDS (2026-12-08 recordings: the
# content's own sound up to 15 dB, a 0.3 s noise burst at a change of track 29 dB)
DECAY = 1.0  # dB per frame (100 dB/s): the room's reverberation after a sound
SLACK = 3  # frames: alignment tolerance
DROP = 0.3  # s
CONTENT = 20.0  # dB over the noise floor: the aligned track has sound
SILENT = 5.0  # dB over the noise floor: the recording has none
MID = (150, 3500)
EXTRA_BANDS = ((2000, 4000), (4000, 6000), (6000, 9000), (9000, 14000))
LOCAL = 150  # frames: the level is fitted over +-1.5 s
FIT = 50  # frames needed to fit it


def db(x):
    return float(10 * np.log10(max(x, 1e-20)))


def bandpass(x, band):
    return signal.sosfilt(signal.butter(4, band, "bandpass", fs=FS, output="sos"), x)


def prepare(x):
    return signal.resample_poly(bandpass(x, MID), 1, FS // RATE)


def frames(y, i0, n):
    """the level (dB) of n frames of y from sample i0 on; NaN outside y"""
    k = int(FS * FRAME)
    out = np.full(n, np.nan)
    a = -(i0 // k) if i0 < 0 else 0  # frames before y
    b = min(n, (len(y) - i0) // k)
    if b > a:
        out[a:b] = 10 * np.log10(np.mean(y[i0 + a * k:i0 + b * k].reshape(-1, k) ** 2, axis=1) + 1e-20)
    return out


def runs(mask, gap):
    """[first, last] frame of each run of True, runs gap frames apart or less joined"""
    out = []
    for i in np.flatnonzero(mask):
        if out and i - out[-1][1] <= gap + 1:
            out[-1][1] = i
        else:
            out.append([i, i])
    return out


def same_content(tracks):
    """each track's lowest-numbered track with the same audio at the same position (within 0.2 s)"""
    first, lag = {}, int(0.2 * RATE)
    for i, (t, _, _) in tracks.items():
        first[i] = i
        for j, (u, _, _) in tracks.items():
            if j < i and first[j] == j:
                n = min(len(t), len(u))
                c = signal.fftconvolve(t[:n], u[n - 1::-1])[n - 1 - lag:n + lag]
                if np.max(np.abs(c)) > 0.5 * np.linalg.norm(t[:n]) * np.linalg.norm(u[:n]):
                    first[i] = j
                    break
    return first


def stretches(windows, pos, first, events):
    """runs of heard windows with the same content at the same offset: (begin, end, track, offset,
    first heard window's start, last one's end)"""
    groups = []
    for k, w in enumerate(windows):
        if not w["heard"]:
            continue
        g = groups[-1] if groups else None
        if g and first[windows[g[-1]]["track"]] == first[w["track"]] and \
                abs(pos[k] - w["t"] - np.median([pos[j] - windows[j]["t"] for j in g])) <= SAME:
            g.append(k)
        else:
            groups.append([k])
    out = []
    for g in groups:
        corr = {}
        for k in g:
            corr[windows[k]["track"]] = corr.get(windows[k]["track"], 0) + windows[k]["corr"]
        first_t, last_t = windows[g[0]]["t"], windows[g[-1]]["t"]
        # an event between the stretch before and this one is where the content changed: the
        # stretch before up to the first such event, this one from the last (between them, a
        # pause); without one, they meet in the middle of the window before
        e = [x for x in events if (out[-1][5] if out else -WIN) < x < first_t + WIN]
        if out:
            out[-1][1] = min(e) if e else out[-1][5] + WIN / 2
        begin = max(e) if e else out[-1][1] if out else first_t
        out.append([begin, last_t + WIN, max(corr, key=corr.get),
                    float(np.median([pos[k] - windows[k]["t"] for k in g])), first_t, last_t])
    if out:
        e = [x for x in events if x > out[-1][5]]
        out[-1][1] = min(e + [out[-1][1]])
    return [(*s[:5], s[5] + WIN) for s in out if s[1] > s[0]]


def aligned(rec, tracks, parts, band):
    """per frame in a band: the recording's level, the aligned track's level fitted to it (NaN
    outside the stretches), and the noise floor"""
    n = len(rec) // int(FS * FRAME)
    got = frames(bandpass(rec, band), 0, n)
    floor = float(np.percentile(got, 5))  # the quietest frames: before the player starts, after it stops
    want = np.full(n, np.nan)
    cache = {}
    for begin, end, i, off, heard0, heard1 in parts:
        if i not in cache:
            cache[i] = bandpass(tracks[i][2], band)
        k0, k1 = int(round(begin / FRAME)), min(n, int(round(end / FRAME)))
        ref = frames(cache[i], int(round((k0 * FRAME + off) * FS)), k1 - k0)
        t = np.arange(k0, k1) * FRAME
        ok = ~np.isnan(ref) & (got[k0:k1] > floor + 10) & (ref > np.nanmax(ref, initial=-200) - 40) & \
            (t >= heard0) & (t < heard1)  # fitted where the windows were heard
        if ok.sum() < FIT:
            continue  # too little heard to fit the level
        d = np.where(ok, got[k0:k1] - ref, np.nan)
        near = np.lib.stride_tricks.sliding_window_view(np.pad(d, LOCAL, constant_values=np.nan), 2 * LOCAL + 1)
        gain = np.where(np.sum(~np.isnan(near), axis=1) >= FIT, np.nanmedian(near, axis=1), np.nanmedian(d))
        want[k0:k1] = ref + gain
    return got, want, floor


def excess(got, want, floor):
    """dB of the recording over the aligned track, allowing for reverberation and misalignment"""
    rev = want.copy()
    for k in range(1, len(rev)):
        if rev[k - 1] - DECAY > rev[k]:
            rev[k] = rev[k - 1] - DECAY
    near = np.nanmax(np.lib.stride_tricks.sliding_window_view(np.pad(rev, SLACK, constant_values=np.nan),
                                                              2 * SLACK + 1), axis=1)
    return got - 10 * np.log10(10 ** (near / 10) + 10 ** (floor / 10))


def compare(rec, tracks, parts):
    """extra sounds and dropouts against the aligned tracks"""
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", RuntimeWarning)  # medians and maxima of nothing
        over = np.min([excess(*aligned(rec, tracks, parts, b)) for b in EXTRA_BANDS], axis=0)
        got, want, floor = aligned(rec, tracks, parts, MID)
    extra = [{"t": round(a * FRAME, 2), "len": round((b - a + 1) * FRAME, 2),
              "db": round(float(np.max(over[a:b + 1])), 1)} for a, b in runs(over >= EXTRA, int(0.1 / FRAME))]
    drops = [{"t": round(a * FRAME, 2), "len": round((b - a + 1) * FRAME, 2)}
             for a, b in runs((want > floor + CONTENT) & (got < floor + SILENT), int(0.1 / FRAME))
             if (b - a + 1) * FRAME >= DROP]
    return extra, drops, over


def analyse(rec_path, track_paths, events):
    rate, rec = read_wav(rec_path)
    assert rate == FS, rec_path
    rec = rec[:, 0] if rec.ndim > 1 else rec
    rec = rec.astype(np.float64) / (2 ** 31 if rec.dtype == np.int32 else 2 ** 15)
    noise = db(np.mean(rec[:FS] ** 2))
    r = prepare(rec)

    tracks = {}
    for i, p in enumerate(track_paths):
        raw = np.fromfile(p, dtype="<i2")
        if raw.size >= 6 * FS * WIN:
            x = raw[: raw.size // 6 * 6].reshape(-1, 6).astype(np.float64).sum(axis=1) / 32768
            t = prepare(x)
            tracks[i] = (t, np.concatenate([[0.0], np.cumsum(t ** 2)]), x)

    n, windows, pos = int(WIN * RATE), [], []
    for k in range(int((len(r) - n) / (HOP * RATE)) + 1):
        start = int(k * HOP * RATE)
        w = r[start:start + n]
        lvl = db(np.mean(rec[int(start * FS / RATE):int((start + n) * FS / RATE)] ** 2))
        best = (None, 0.0, 0.0)
        wn = np.linalg.norm(w)
        for i, (t, cum, _) in tracks.items():
            c = signal.fftconvolve(t, w[::-1], mode="valid")
            seg = np.sqrt(np.maximum(cum[n:] - cum[:-n], 1e-20))[: len(c)]
            corr = np.abs(c) / (seg * wn + 1e-20)
            j = int(np.argmax(corr))
            if corr[j] > best[2]:
                best = (i, j / RATE, float(corr[j]))
        windows.append({"t": k * HOP, "db": round(lvl, 1), "track": best[0], "pos": round(best[1], 2),
                        "corr": round(best[2], 3)})
        pos.append(best[1])

    for k, w in enumerate(windows):
        follows = any(0 <= k + d < len(windows) and windows[k + d]["track"] == w["track"] and
                      windows[k + d]["corr"] >= FOLLOW and
                      abs(windows[k + d]["pos"] - w["pos"] - d * HOP) <= 0.25 for d in (-1, 1))
        w["heard"] = w["corr"] >= MATCH or (w["corr"] >= FOLLOW and follows)

    parts = stretches(windows, pos, same_content(tracks), sorted(events)) if tracks else []
    extra, drops, _ = compare(rec, tracks, parts) if parts else ([], [], None)
    heard_from = []
    for e in events:
        after = [w["t"] for w in windows if w["heard"] and w["t"] >= e - 1e-6]
        heard_from.append({"t": e, "heard": after[0] if after else None})
    return {"noise_db": round(noise, 1), "match": MATCH, "window": WIN, "hop": HOP, "windows": windows,
            "stretches": [[round(b, 2), round(e, 2), i, round(o, 3), h0, h1] for b, e, i, o, h0, h1 in parts],
            "extra": extra, "dropouts": drops, "events": heard_from}


def summary(res):
    """the one line: noise floor, windows heard, tracks heard, then the new fields"""
    noise, windows = res["noise_db"], res["windows"]
    heard = [w for w in windows if w["heard"]]
    per = {}
    for w in heard:
        per.setdefault(w["track"], []).append(w["db"])
    parts = [f"track {i} {len(v)} windows at {np.mean(v) - noise:+.0f} dB" for i, v in sorted(per.items())]
    line = f"noise {noise:.1f} dBFS; heard {len(heard)} of {len(windows)} windows" \
           f"{' (' + ', '.join(parts) + ')' if parts else ''}"
    line += f"; extra sound {len(res['extra'])}" + \
        "".join(f"{', ' if i else ' at '}{x['t']:.1f} s" for i, x in enumerate(res["extra"][:10]))
    line += f"; dropouts {len(res['dropouts'])}" + \
        "".join(f"{', ' if i else ' at '}{x['t']:.1f} s ({x['len']:.1f} s)" for i, x in enumerate(res["dropouts"][:10]))
    if res["events"]:
        line += "; heard after the events: " + ", ".join(
            f"{e['heard'] - e['t']:.1f} s" if e["heard"] is not None else "never" for e in res["events"])
    return line


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rec")
    ap.add_argument("tracks", nargs="+")
    ap.add_argument("--events", default="", help="seconds from the start of the recording, comma-separated")
    args = ap.parse_args()
    res = analyse(args.rec, args.tracks, [float(e) for e in args.events.split(",") if e])
    res["summary"] = summary(res)
    with open(args.rec.rsplit(".", 1)[0] + ".json", "w") as f:
        json.dump(res, f)
    print(res["summary"])


if __name__ == "__main__":
    main()
