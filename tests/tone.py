#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Test-signal clips for the transition tests, and what a room recording of one shows.

  tests/tone.py --make OUTDIR
  tests/tone.py REC.wav --sample NAME [--events T1,T2,... [--phases KIND[:TRACK],...]]
  tests/tone.py REC.wav --freqs FL,FR,FC,LFE,SL,SR     (other steady tones, no pilot)

Clips (--make; the files in CLIPS): 60 s, 48 kHz 5.1 in MKV with a black video track. Each
channel has one steady sine at LEVEL (5 ms fades at the ends); the five main channels' tones are a
group (GROUPS: one group per audio track, so the microphone tells the tracks apart), the LFE's is
the same in all. FC also carries the position pilot, a linear sweep: its frequency at position p
seconds is PILOT_F0 + PILOT_RATE * p.

Detector (REC.wav: the room recording, 48 kHz, first channel; events: seconds from its start, as
tests/mic.py takes them; phases: the kind of each event and the track expected from it on, as
tests/suite.py names them):
- residual noise, per frame (WIN s Hann window every HOP s): the lowest of the four NOISE_BANDS'
  levels over their median in the recording's first second, with all carriers and their 2nd and
  3rd harmonics (+-CARRIER_GAP) and the pilot where found (+-PILOT_GAP) left out;
- each carrier (the groups' tones and the LFE's) as a magnitude over the same frames; its floor is
  the median over the first second; its steady level per phase the median over the frames where
  its group sounds (two of its carriers STEADY dB over their floor, no residual noise), kept where
  that is STEADY dB over the floor (the carrier is usable); it is present above
  max(floor + PRESENT, steady - BELOW);
- a group is heard where GROUP_MIN of its carriers are present, or all usable ones when fewer (at
  least two: in the room FL, FR and SL can stay below that), for MIN_HEARD s or more; a group does
  not start or stop within residual noise of NOTE dB (it lifts every carrier);
- where a group is heard, the pilot's frequency (PILOT_WIN s window, zero-padded FFT, parabolic
  interpolation) gives the position; d = position - recording time; a stretch is a span of one
  group with d within +-SAME s; a gap in the group's sound ends a stretch when it holds an event,
  when the stretch was playing at an event less than EVENT_LAG s before it, or when it comes less
  than EVENT_LAG s after a change of the setting (the soundbar locks again, at times more than
  once while the TV switches its output), else it is a dropout;
- dropout: in a stretch, from AFTER_START s after it began, DROP_MIN carriers (or all usable
  ones) DROP dB or more below their steady level for DROP_LEN s or more;
- extra sound: a group heard where its phase does not expect it (the group before an event may
  go on for GRACE s, after a change of track until the new one is heard, at most TRACK_TAIL s),
  or residual noise of NOISE dB or more for NOISE_LEN s or more, not within
  EDGE s of a group's start or end; NOTE dB or more only goes into the notes;
- jump: a group's d (the median of JUMP_N readings before and after) changes by more than JUMP s
  without an event in EVENT_LAG s before or EVENT_EARLY s after;
- level: per stretch and phase, each carrier's median level against the group's previous one in
  the recording (reported only, LEVEL_TOL dB);
- heard after each event: the first moment the phase's expected sound (its main stretch: the
  expected group's stretch with the most frames in the phase) is heard, its position and d, and
  the main stretch before (its d, until when it was heard, whether it came back).
Writes REC.json with the fields tests/mic.py writes (windows, stretches, extra, dropouts, events,
summary) and the tone-specific ones (tone, notes, jumps, levels), and prints the summary.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import warnings

import numpy as np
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


FS = 48000
LENGTH = 60.0  # s
LEVEL = -20.0  # dBFS of each tone
# f_i = 410 * 1.17445^i, i = 0..14, interleaved: FL, FR, FC, SL, SR of each group
GROUPS = {"A": (410, 664, 1076, 1743, 2824),
          "B": (482, 780, 1264, 2047, 3316),
          "C": (566, 916, 1484, 2404, 3895)}
LFE = 73  # Hz, in every group; checked for presence only (FFmpeg's DTS encoder puts it 11 dB lower)
PILOT_F0, PILOT_RATE, PILOT_LEVEL = 4500.0, 100.0, -26.0  # Hz, Hz per s, dBFS: on FC
CODECS = {"truehd": ["truehd"], "dca": ["dca", "-b:a:{i}", "1509k"], "eac3": ["eac3", "-b:a:{i}", "640k"],
          "pcm": ["pcm_s16le"]}
# the clips: their audio tracks in order (group, codec); tone-multi.mkv as av-multi.mkv
CLIPS = {"tone-truehd.mkv": [("A", "truehd")],
         "tone-dts.mkv": [("B", "dca")],
         "tone-multi.mkv": [("A", "truehd"), ("C", "eac3"), ("B", "dca")],
         "tone-pcm.mkv": [("C", "pcm")],  # LG's own path: the baseline for room and microphone
         "tone-eac3.mkv": [("C", "eac3")]}  # LG's own decoder: the baseline for its timing

WIN, HOP = 0.04, 0.01  # s: carrier window (Hann) and frame step
FLOOR_S = 1.0  # s: the recording's first second, before the player starts
STEADY = 20.0  # dB over the floor: frames for the steady level
PRESENT, BELOW = 15.0, 12.0  # dB: present over floor + PRESENT and over steady - BELOW
GROUP_MIN, MIN_HEARD = 3, 0.05  # carriers of a group present, for this long (s)
PILOT_WIN, PILOT_FFT, PILOT_BAND, PILOT_SNR = 0.1, 16384, (4300, 10700), 20.0  # s, -, Hz, dB over the band's median
SAME = 0.05  # s: d within +-SAME is one stretch
AFTER_START, DROP, DROP_MIN, DROP_LEN = 0.2, 12.0, 3, 0.02  # s, dB, carriers, s
NOISE_BANDS = ((2000, 4000), (4000, 6000), (6000, 9000), (9000, 14000))
NOISE, NOTE, NOISE_LEN, EDGE = 35.0, 15.0, 0.03, 0.04  # dB, dB, s, s
CARRIER_GAP, PILOT_GAP = 60.0, 200.0  # Hz left out of the noise bands around them
GRACE = 0.5  # s the group before an event may go on
TRACK_TAIL = 1.5  # s: after a change of track, the old track until the new one is heard, at most this
# long (the old track's audio queued in front of LG's sink, about a second, plays out)
JUMP, JUMP_N, EVENT_LAG = 0.06, 20, 4.0  # s, frames per side, s: a change of d this soon after an event is the event's
EVENT_EARLY = 0.3  # s: a change this long before an event's logged time is the event's too
# (LG's own PCM drifts up to about 0.03 s within a playback)
LEVEL_TOL, LEVEL_N = 3.0, 30  # dB, frames needed


# ---- clips ----

def signal_of(group):
    """the six channels (FL FR FC LFE SL SR), int16"""
    t = np.arange(int(LENGTH * FS)) / FS
    a, p = 10 ** (LEVEL / 20), 10 ** (PILOT_LEVEL / 20)
    fl, fr, fc, sl, sr = GROUPS[group]
    sweep = p * np.sin(2 * np.pi * (PILOT_F0 * t + PILOT_RATE / 2 * t * t))
    x = np.stack([a * np.sin(2 * np.pi * f * t) for f in (fl, fr, fc, LFE, sl, sr)], axis=1)
    x[:, 2] += sweep
    ramp = np.linspace(0, 1, int(0.005 * FS))[:, None]
    x[:len(ramp)] *= ramp
    x[-len(ramp):] *= ramp[::-1]
    return np.round(x * 32767).astype("<i2")


def make(outdir):
    os.makedirs(outdir, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        for g in GROUPS:
            signal_of(g).tofile(os.path.join(tmp, f"{g}.raw"))
        for name, tracks in CLIPS.items():
            cmd = ["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "color=c=black:s=1280x720:r=24"]
            for g, _ in tracks:
                cmd += ["-f", "s16le", "-ar", str(FS), "-ch_layout", "5.1(side)", "-i", os.path.join(tmp, f"{g}.raw")]
            cmd += ["-map", "0:v"] + [a for i in range(len(tracks)) for a in ("-map", f"{i + 1}:a")]
            # a key frame every second: LG's player seeks to the key frame before the position asked
            cmd += ["-t", str(LENGTH), "-c:v", "libx264", "-preset", "ultrafast", "-tune", "stillimage",
                    "-g", "24", "-pix_fmt", "yuv420p"]
            for i, (_, codec) in enumerate(tracks):
                c = CODECS[codec]
                cmd += [f"-c:a:{i}", c[0]] + [a.format(i=i) for a in c[1:]]
            subprocess.run(cmd + ["-strict", "experimental", os.path.join(outdir, name)], check=True)
            print(os.path.join(outdir, name))


# ---- detector ----

def read(path):
    rate, x = read_wav(path)
    assert rate == FS, path
    x = x[:, 0] if x.ndim > 1 else x
    return x.astype(np.float64) / (2 ** 31 if x.dtype == np.int32 else 2 ** 15)


N, H = int(WIN * FS), int(HOP * FS)


def times(k):
    """a frame's time: the centre of its window"""
    return np.asarray(k) * HOP + WIN / 2


def frames(x):
    return np.lib.stride_tricks.sliding_window_view(x, N)[::H]


def carriers(x, freqs):
    """dB per frame and carrier; a sine of amplitude a gives 20 log10(a)"""
    w = np.hanning(N)
    e = w[:, None] * np.exp(-2j * np.pi * np.outer(np.arange(N), freqs) / FS) * 2 / w.sum()
    fr = frames(x)
    out = np.empty((len(fr), len(freqs)))
    for i in range(0, len(fr), 4096):
        out[i:i + 4096] = np.abs(fr[i:i + 4096] @ e)
    return 20 * np.log10(out + 1e-12)


def pilot(x, ks):
    """the pilot's frequency at frames ks (NaN where it is not PILOT_SNR dB over the band)"""
    n, w = int(PILOT_WIN * FS), np.hanning(int(PILOT_WIN * FS))
    f = np.fft.rfftfreq(PILOT_FFT, 1 / FS)
    band = np.flatnonzero((f >= PILOT_BAND[0]) & (f <= PILOT_BAND[1]))
    out = np.full(len(ks), np.nan)
    for j in range(0, len(ks), 256):
        kk = np.asarray(ks[j:j + 256])
        idx = (kk * H + N // 2 - n // 2)[:, None] + np.arange(n)
        ok = (idx[:, 0] >= 0) & (idx[:, -1] < len(x))
        seg = np.zeros(idx.shape)
        seg[ok] = x[idx[ok]]
        s = np.abs(np.fft.rfft(seg * w, PILOT_FFT, axis=1))[:, band] + 1e-20
        m = np.clip(np.argmax(s, axis=1), 1, len(band) - 2)
        r = np.arange(len(kk))
        a, b, c = (np.log(s[r, m + o]) for o in (-1, 0, 1))
        snr = 20 * np.log10(s[r, m] / np.median(s, axis=1))
        delta = 0.5 * (a - c) / np.where(a - 2 * b + c == 0, -1e-20, a - 2 * b + c)
        out[j:j + len(kk)] = np.where(ok & (snr >= PILOT_SNR), f[band[m]] + delta * FS / PILOT_FFT, np.nan)
    return out


def runs(mask, gap=0):
    """[first, last] of each run of True, runs gap frames apart or less joined"""
    out = []
    for i in np.flatnonzero(mask):
        if out and i - out[-1][1] <= gap + 1:
            out[-1][1] = i
        else:
            out.append([i, i])
    return out


def residual(x, excl, pilots):
    """per frame, the lowest of the NOISE_BANDS' levels (power per bin left) over their median in
    the first second; left out: excl +-CARRIER_GAP, the frame's pilot (NaN: none) +-PILOT_GAP"""
    w = np.hanning(N)
    f = np.fft.rfftfreq(N, 1 / FS)
    keep = np.all([np.abs(f - c) > CARRIER_GAP for c in excl], axis=0)
    fr = frames(x)
    lv = np.empty((len(fr), len(NOISE_BANDS)))
    bands = np.stack([(f >= a) & (f < b) for a, b in NOISE_BANDS], axis=1).astype(float)
    for i in range(0, len(fr), 2048):
        p = np.abs(np.fft.rfft(fr[i:i + 2048] * w, axis=1)) ** 2
        m = np.tile(keep, (len(p), 1))
        m &= ~(np.abs(f[None, :] - np.nan_to_num(pilots[i:i + len(p)], nan=-1e9)[:, None]) <= PILOT_GAP)
        lv[i:i + len(p)] = 10 * np.log10(((p * m) @ bands) / np.maximum(m.astype(float) @ bands, 1) + 1e-30)
    ref = np.median(lv[times(np.arange(len(lv))) < FLOOR_S], axis=0)
    return np.min(lv - ref, axis=1)


def nanmedian(a, **kw):
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", RuntimeWarning)
        return np.nanmedian(a, **kw)


def analyse(path, groups, tracks, lfe, use_pilot, events, phases):
    """groups: name -> five carriers; tracks: the sample's tracks' groups; phases: per event
    (kind, expected group or None), or None"""
    x = read(path)
    names = list(groups)
    freqs = [f for g in names for f in groups[g]] + [lfe]
    col = {g: list(range(5 * i, 5 * i + 5)) for i, g in enumerate(names)}
    lv = carriers(x, freqs)
    K = len(lv)
    t = times(np.arange(K))
    floor = np.median(lv[t < FLOOR_S], axis=0)
    fp = pilot(x, np.arange(K)) if use_pilot else np.full(K, np.nan)
    # residual noise first: broadband noise lifts every group's carriers, so it must not start or
    # end a group (2nd and 3rd harmonics of all groups' carriers left out, not only the group heard)
    over = residual(x, [h * f for f in freqs for h in (1, 2, 3)], fp)
    noisy = over >= NOTE
    events = sorted(events)
    phase = np.searchsorted(events, t, side="right")  # 0: before the first event
    # steady level per phase: a group's carriers over the frames where the group sounds (two of
    # them STEADY dB over their floor: one alone may be the room's rumble), kept where it is STEADY
    # dB over the floor; the LFE's over its own such frames. Some carriers stay below that in the
    # room (build/probe/sig: FL, FR, SL 33-42 dB below FC): a group is then heard on fewer than
    # GROUP_MIN, and at least 2, usable carriers.
    steady = np.full((len(events) + 1, len(freqs)), np.nan)
    for i in range(len(events) + 1):
        inside = (phase == i) & ~noisy
        for c in [col[g] for g in names] + [[len(freqs) - 1]]:
            on = inside & (np.sum(lv[:, c] > floor[c] + STEADY, axis=1) >= min(2, len(c)))
            if on.sum() >= 5:
                med = np.median(lv[on][:, c], axis=0)
                steady[i, c] = np.where(med > floor[c] + STEADY, med, np.nan)
    st = steady[phase]  # per frame
    present = lv > np.fmax(floor + PRESENT, st - BELOW)
    usable = {g: (~np.isnan(st[:, col[g]])).sum(axis=1) for g in names}
    heard = {}
    for g in names:
        m = (present[:, col[g]].sum(axis=1) >= np.minimum(GROUP_MIN, usable[g])) & (usable[g] >= 2)
        for a, b in runs(noisy):  # no change of state in broadband noise
            m[a:b + 1] = a > 0 and m[a - 1] and b + 1 < K and m[b + 1]
        heard[g] = np.zeros(K, bool)
        for a, b in runs(m):
            if (b - a + 1) * HOP >= MIN_HEARD - 1e-9:
                heard[g][a:b + 1] = True
    anyh = np.any([heard[g] for g in names], axis=0)

    # positions and stretches
    d = np.full(K, np.nan)
    if use_pilot and anyh.any():
        d = np.where(anyh, (fp - PILOT_F0) / PILOT_RATE - t, np.nan)
        win = np.lib.stride_tricks.sliding_window_view(np.pad(d, 2, constant_values=np.nan), 5)
        d = np.where(anyh, nanmedian(win, axis=1), np.nan)  # one stray reading does not split a stretch

    relock = [e for e, (kind, _) in zip(events, phases or []) if kind == "digital"]

    def splits(t0, t_last, t_next):
        """a gap in a group's sound ends its stretch when an event lies in it, when the sound
        (since t0) was playing at an event less than EVENT_LAG before (the change it made), or
        less than EVENT_LAG after a change of the setting (the soundbar locks again, at times
        more than once); else it is a dropout"""
        return any(t_last < e < t_next or t0 < e <= t_last < e + EVENT_LAG for e in events) or \
            any(e <= t_last < e + EVENT_LAG for e in relock)

    edge_n = int(round(PILOT_WIN / 2 / HOP))
    stretches = []
    for g in names:
        dg = d.copy()  # the pilot's window reaches past the start and the end of the sound
        for a, b in runs(heard[g]):
            dg[a:a + edge_n] = dg[max(a, b - edge_n + 1):b + 1] = np.nan
        pieces = []
        for k in np.flatnonzero(heard[g]):
            if not pieces or k - pieces[-1][-1] > 2 and splits(t[pieces[-1][0]], t[pieces[-1][-1]], t[k]):
                pieces.append([])
            pieces[-1].append(k)
        for piece in pieces:  # in a piece, a new stretch where d moves by more than SAME
            cur, pending = None, []
            for k in piece:
                if np.isnan(dg[k]):
                    (cur["ks"] if cur else pending).append(k)
                    continue
                if cur is None or abs(dg[k] - np.median(cur["ds"][-50:])) > SAME:
                    cur = {"group": g, "ks": pending, "ds": [], "dk": []}
                    stretches.append(cur)
                    pending = []
                cur["ks"].append(k)
                cur["ds"].append(dg[k])
                cur["dk"].append(k)
            if pending:
                stretches.append({"group": g, "ks": pending, "ds": [], "dk": []})
    for s in stretches:
        s["d"] = float(np.median(s["ds"])) if s["ds"] else None
        s["t0"], s["t1"] = float(t[s["ks"][0]]), float(t[s["ks"][-1]])
    stretches.sort(key=lambda s: s["t0"])

    def in_phase(s, i):
        lo, hi = (events[i] if i >= 0 else -1), (events[i + 1] if i + 1 < len(events) else np.inf)
        return [k for k in s["ks"] if lo <= t[k] < hi]

    # heard after each event: the phase's main stretch, and the one before
    out_events, mains = [], []
    for i, e in enumerate(events):
        want = phases[i][1] if phases else None
        cands = [s for s in stretches if (want is None and not phases or s["group"] == want) and in_phase(s, i)]
        main = max(cands, key=lambda s: len(in_phase(s, i))) if cands else None
        prev = next((m for m in reversed(mains) if m is not None), None)
        ev = {"t": e, "heard": None, "group": want, "pos": None, "d": None, "prev": None}

        def same(s):  # the main stretch's sound: its group at its position
            return main is not None and (s is main or s["group"] == main["group"] and None not in (s["d"], main["d"])
                                         and abs(s["d"] - main["d"]) <= SAME)

        if main is not None:  # from the main stretch, or the same sound begun earlier in the phase
            first = min(in_phase(s, i)[0] for s in stretches
                        if (s is main or same(s) and s["t0"] >= e) and in_phase(s, i))
            ev.update(heard=round(float(t[first]), 2), group=main["group"])
            if main["d"] is not None:
                ev.update(pos=round(float(t[first]) + main["d"], 3), d=round(main["d"], 3))
        if prev is not None:
            back = None
            if prev is not main and prev["d"] is not None:
                for s in stretches:
                    if s is not prev and s["group"] == prev["group"] and s["d"] is not None and not same(s) and \
                            abs(s["d"] - prev["d"]) <= SAME and s["t0"] > prev["t1"] and in_phase(s, i):
                        back = round(s["t0"] - e, 2)
                        break
            ev["prev"] = {"group": prev["group"], "d": None if prev["d"] is None else round(prev["d"], 3),
                          "until": round(prev["t1"] - e, 2), "back": back}
        mains.append(main)
        out_events.append(ev)

    # extra sound: groups where the phase does not expect them
    extra = []
    for g in names:
        allowed = np.ones(K, bool) if not phases and g in tracks else np.zeros(K, bool)
        if phases:
            for i, e in enumerate(events):
                inside = phase == i + 1
                allowed |= inside & (phases[i][1] == g)
                if i and phases[i - 1][1] == g:
                    until = e + GRACE
                    new = phases[i][1]
                    if phases[i][0] == "track":
                        first = np.flatnonzero(inside & heard[new]) if new in heard else []
                        until = max(until, min(t[first[0]] if len(first) else np.inf, e + TRACK_TAIL))
                    allowed |= inside & (t < until)
        for a, b in runs(heard[g] & ~allowed):
            if (b - a + 1) * HOP >= MIN_HEARD - 1e-9:
                extra.append({"t": round(float(t[a]), 2), "len": round((b - a + 1) * HOP, 2), "kind": "group",
                              "group": g, "db": round(float(np.median(lv[a:b + 1, col[g]] - floor[col[g]])), 1)})

    # residual noise, away from the groups' starts and ends
    edge = np.zeros(K, bool)
    e_n = int(round(EDGE / HOP))
    for g in names:
        for a, b in runs(heard[g]):
            for k in (a, b):
                edge[max(0, k - e_n):k + e_n + 1] = True
    notes = []
    for a, b in runs(noisy & ~edge, 2):
        if (b - a + 1) * HOP < NOISE_LEN - 1e-9:
            continue
        loud = [r for r in runs(over[a:b + 1] >= NOISE, 2) if (r[1] - r[0] + 1) * HOP >= NOISE_LEN - 1e-9]
        item = {"t": round(float(t[a]), 2), "len": round((b - a + 1) * HOP, 2),
                "db": round(float(np.max(over[a:b + 1])), 1)}
        if loud:
            extra.append({**item, "kind": "noise"})
        else:
            notes.append(item)
    extra.sort(key=lambda z: z["t"])

    # dropouts
    drops = []
    for s in stretches:
        ks = np.arange(s["ks"][0], s["ks"][-1] + 1)
        ks = ks[t[ks] >= s["t0"] + AFTER_START - 1e-9]
        c = col[s["group"]]
        with np.errstate(invalid="ignore"):  # as for heard: fewer than DROP_MIN if fewer are usable
            low = (lv[np.ix_(ks, c)] < st[np.ix_(ks, c)] - DROP).sum(axis=1) >= \
                np.clip(usable[s["group"]][ks], 2, DROP_MIN)
        for a, b in runs(low, 2):
            if (b - a + 1) * HOP >= DROP_LEN - 1e-9:
                drops.append({"t": round(float(t[ks[a]]), 2), "len": round((b - a + 1) * HOP, 2), "group": s["group"]})
    drops.sort(key=lambda z: z["t"])

    # jumps
    def explained(t_end, t_new):  # an event from EVENT_LAG before the old d's end to just after the new d's start
        return any(min(t_end, t_new) - EVENT_LAG <= e <= t_new + EVENT_EARLY for e in events)

    jumps = []
    for g in names:  # a group's readings in order: the median d of JUMP_N before and after each
        ks, ds = zip(*sorted((k, v) for s in stretches if s["group"] == g for k, v in zip(s["dk"], s["ds"]))) \
            if any(s["dk"] for s in stretches if s["group"] == g) else ((), ())
        cand = [(j, np.median(ds[j - JUMP_N:j]), np.median(ds[j:j + JUMP_N]))
                for j in range(JUMP_N, len(ks) - JUMP_N + 1)]
        diff = np.array([abs(b - a) for _, a, b in cand])
        for r0, r1 in runs(diff > JUMP):
            j, a, b = cand[r0 + int(np.argmax(diff[r0:r1 + 1]))]
            if not explained(t[ks[j - 1]], t[ks[j]]):
                jumps.append({"t": round(float(t[ks[j]]), 2), "from": round(float(a), 3), "to": round(float(b), 3),
                              "group": g})
    jumps.sort(key=lambda z: z["t"])

    # levels: per stretch and phase, against the group's previous one
    levels, last = [], {}
    for s in stretches:
        for i in range(-1, len(events)):
            ks = [k for k in in_phase(s, i) if t[k] >= s["t0"] + AFTER_START]
            if len(ks) < LEVEL_N:
                continue
            c = col[s["group"]] + [len(freqs) - 1]
            med = np.median(lv[np.ix_(ks, c)], axis=0)
            lfe_on = float(np.mean(present[ks, len(freqs) - 1]))
            item = {"t": round(float(t[ks[0]]), 2), "group": s["group"], "db": [round(float(v), 1) for v in med],
                    "lfe": round(lfe_on, 2)}
            p = last.get(s["group"])
            if p is not None:
                ok = (med[:5] > floor[c[:5]] + PRESENT) & (p["med"][:5] > floor[c[:5]] + PRESENT)
                if ok.any():
                    diff = float(np.median(med[:5][ok] - p["med"][:5][ok]))
                    item.update(vs=p["t"], diff=round(diff, 1), ok=abs(diff) <= LEVEL_TOL)
            last[s["group"]] = {"t": item["t"], "med": med}
            levels.append(item)
    levels.sort(key=lambda z: z["t"])

    # 0.5 s windows as tests/mic.py gives them (tests/suite.py counts them per phase)
    windows = []
    for w0 in np.arange(0, K * HOP - 0.5 + 1e-9, 0.5):
        sel = (t >= w0) & (t < w0 + 0.5)
        n = {i: int(np.sum(heard[g][sel])) for i, g in enumerate(tracks) if g in heard}
        i = max(n, key=n.get) if n else None
        ok = i is not None and n[i] >= 0.5 * sel.sum()
        pos = nanmedian(t[sel & heard[tracks[i]]] + d[sel & heard[tracks[i]]]) if ok else np.nan
        a, b = int(w0 * FS), int((w0 + 0.5) * FS)
        windows.append({"t": round(float(w0), 2), "db": round(10 * np.log10(np.mean(x[a:b] ** 2) + 1e-20), 1),
                        "track": i if ok else None, "heard": bool(ok),
                        "corr": round(n[i] / sel.sum(), 2) if ok else 0.0,
                        "pos": None if np.isnan(pos) else round(float(pos), 2)})

    track_of = {g: i for i, g in reversed(list(enumerate(tracks)))}
    return {
        "tone": {"groups": names, "tracks": tracks, "freqs": {g: list(groups[g]) for g in names}, "lfe": lfe,
                 "pilot": use_pilot, "floor": [round(float(v), 1) for v in floor]},
        "noise_db": round(10 * np.log10(np.mean(x[:FS] ** 2) + 1e-20), 1), "window": 0.5, "hop": 0.5,
        "windows": windows,
        "stretches": [[round(s["t0"], 2), round(s["t1"] + HOP, 2), track_of.get(s["group"]),
                       None if s["d"] is None else round(s["d"], 3), round(s["t0"], 2), round(s["t1"], 2), s["group"]]
                      for s in stretches],
        "extra": extra, "notes": notes, "dropouts": drops, "jumps": jumps, "levels": levels, "events": out_events}


def summary(res):
    """the one line: noise floor, stretches heard, then the findings"""
    def times_of(items, more=lambda z: ""):
        return "".join(f"{', ' if i else ' at '}{z['t']:.2f} s{more(z)}" for i, z in enumerate(items[:10]))

    parts = []
    for b, e, _, dd, _, _, g in res["stretches"]:
        if e - b >= 0.2:
            parts.append(f"{g} {b:.2f}-{e:.2f} s" + (f" (pos {b + dd:.2f} s, d {dd:+.3f})" if dd is not None else ""))
    line = f"noise {res['noise_db']:.1f} dBFS; heard {', '.join(parts) or 'nothing'}"
    line += f"; extra sound {len(res['extra'])}" + times_of(
        res["extra"], lambda z: f" ({z['len']:.2f} s, " +
        (f"group {z['group']})" if z["kind"] == "group" else f"noise +{z['db']:.0f} dB)"))
    if res["notes"]:
        line += f"; residual noted {len(res['notes'])}" + times_of(res["notes"], lambda z: f" (+{z['db']:.0f} dB)")
    line += f"; dropouts {len(res['dropouts'])}" + times_of(res["dropouts"], lambda z: f" ({z['len']:.2f} s)")
    line += f"; jumps {len(res['jumps'])}" + \
        times_of(res["jumps"], lambda z: f" ({(z['to'] - z['from']) * 1000:+.0f} ms)")
    lv = [z for z in res["levels"] if "diff" in z and not z["ok"]]
    if lv:
        line += f"; level vs before over {LEVEL_TOL:.0f} dB: " + \
            ", ".join(f"{z['group']} {z['t']:.1f} s {z['diff']:+.1f} dB" for z in lv)
    if res["events"]:
        line += "; heard after the events: " + ", ".join(
            "never" if z["heard"] is None else
            f"{z['heard'] - z['t']:.2f} s" + (f" at {z['pos']:.2f}" if z["pos"] is not None else "")
            for z in res["events"])
    return line


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rec", nargs="?")
    ap.add_argument("--make", metavar="OUTDIR", help="write the clips")
    ap.add_argument("--sample", help="the clip played (a name in CLIPS)")
    ap.add_argument("--freqs", help="FL,FR,FC,LFE,SL,SR: other steady tones as one group, without a pilot")
    ap.add_argument("--events", default="", help="seconds from the start of the recording, comma-separated")
    ap.add_argument("--phases", default="", help="per event KIND[:TRACK] (TRACK: the track expected from it on)")
    args = ap.parse_args()
    if args.make:
        make(args.make)
        return
    if not args.rec or bool(args.sample) == bool(args.freqs):
        ap.error("REC.wav and one of --sample, --freqs (or --make OUTDIR)")
    if args.freqs:
        fl, fr, fc, lfe, sl, sr = (float(v) for v in args.freqs.split(","))
        groups, tracks, lfe, use_pilot = {"X": (fl, fr, fc, sl, sr)}, ["X"], lfe, False
    else:
        groups, tracks, lfe, use_pilot = GROUPS, [g for g, _ in CLIPS[os.path.basename(args.sample)]], LFE, True
    events = [float(e) for e in args.events.split(",") if e]
    phases = None
    if args.phases:
        phases = []
        for p in args.phases.split(","):
            kind, _, tr = p.partition(":")
            phases.append((kind, tracks[int(tr)] if tr else None))
        if len(phases) != len(events) or events != sorted(events):
            ap.error("--phases needs one entry per event, events in order")
    res = analyse(args.rec, groups, tracks, lfe, use_pilot, events, phases)
    res["tone"]["phases"] = args.phases or None  # as given: tests/suite.py compares it
    res["summary"] = summary(res)
    with open(args.rec.rsplit(".", 1)[0] + ".json", "w") as f:
        json.dump(res, f)
    print(res["summary"])


if __name__ == "__main__":
    sys.exit(main())
