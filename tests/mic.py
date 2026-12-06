#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""When was which audio track heard? Compares a room recording with a sample's audio tracks.

  tests/mic.py REC.wav TRACK0.raw [TRACK1.raw ...]   (tracks: 48 kHz s16le, 6 channels; empty
                                                       files are skipped)

The recording (48 kHz, first channel) and each track's mix are band-passed (150 Hz - 3.5 kHz)
and brought to 8 kHz. Every 0.5 s, a 3 s window of the recording is matched against every
track at every position (normalised cross-correlation); the best match gives the track, the
position in it and the correlation. A window counts as heard at a correlation of MATCH, or of
FOLLOW when a neighbouring window matches the same track at the position that follows on (a quiet
or diffuse passage: in silence the best positions jump at random). The noise floor is the first second of the recording, which
tv-play.sh starts before the player. Writes REC.json and prints one line: noise floor, windows
heard (correlation >= MATCH), the tracks heard and their level over the noise floor.
"""
import json
import sys

import numpy as np
from scipy import signal
from scipy.io import wavfile

FS, RATE, WIN, HOP = 48000, 8000, 3.0, 0.5
MATCH = 0.3  # heard from this correlation on (silence stays below 0.1)
FOLLOW = 0.12  # or from this one, when the next or previous window matches the same track 0.5 s on


def db(x):
    return float(10 * np.log10(max(x, 1e-20)))


def prepare(x):
    sos = signal.butter(4, [150, 3500], "bandpass", fs=FS, output="sos")
    return signal.resample_poly(signal.sosfilt(sos, x), 1, FS // RATE)


def main():
    rec_path, track_paths = sys.argv[1], sys.argv[2:]
    rate, rec = wavfile.read(rec_path)
    assert rate == FS, rec_path
    rec = rec[:, 0] if rec.ndim > 1 else rec
    rec = rec.astype(np.float64) / (2 ** 31 if rec.dtype == np.int32 else 2 ** 15)
    noise = db(np.mean(rec[:FS] ** 2))
    r = prepare(rec)

    tracks = {}
    for i, p in enumerate(track_paths):
        raw = np.fromfile(p, dtype="<i2")
        if raw.size >= 6 * FS * WIN:
            t = prepare(raw[: raw.size // 6 * 6].reshape(-1, 6).astype(np.float64).sum(axis=1))
            tracks[i] = (t, np.concatenate([[0.0], np.cumsum(t ** 2)]))

    n, windows = int(WIN * RATE), []
    for k in range(int((len(r) - n) / (HOP * RATE)) + 1):
        start = int(k * HOP * RATE)
        w = r[start:start + n]
        lvl = db(np.mean(rec[int(start * FS / RATE):int((start + n) * FS / RATE)] ** 2))
        best = (None, 0.0, 0.0)
        wn = np.linalg.norm(w)
        for i, (t, cum) in tracks.items():
            c = signal.fftconvolve(t, w[::-1], mode="valid")
            seg = np.sqrt(np.maximum(cum[n:] - cum[:-n], 1e-20))[: len(c)]
            corr = np.abs(c) / (seg * wn + 1e-20)
            j = int(np.argmax(corr))
            if corr[j] > best[2]:
                best = (i, j / RATE, float(corr[j]))
        windows.append({"t": k * HOP, "db": round(lvl, 1), "track": best[0], "pos": round(best[1], 2),
                        "corr": round(best[2], 3)})

    for k, w in enumerate(windows):
        follows = any(0 <= k + d < len(windows) and windows[k + d]["track"] == w["track"] and
                      windows[k + d]["corr"] >= FOLLOW and
                      abs(windows[k + d]["pos"] - w["pos"] - d * HOP) <= 0.25 for d in (-1, 1))
        w["heard"] = w["corr"] >= MATCH or (w["corr"] >= FOLLOW and follows)
    with open(rec_path.rsplit(".", 1)[0] + ".json", "w") as f:
        json.dump({"noise_db": round(noise, 1), "match": MATCH, "window": WIN, "hop": HOP,
                   "windows": windows}, f)
    heard = [w for w in windows if w["heard"]]
    per = {}
    for w in heard:
        per.setdefault(w["track"], []).append(w["db"])
    parts = [f"track {i} {len(v)} windows at {np.mean(v) - noise:+.0f} dB" for i, v in sorted(per.items())]
    print(f"noise {noise:.1f} dBFS; heard {len(heard)} of {len(windows)} windows"
          f"{' (' + ', '.join(parts) + ')' if parts else ''}")


if __name__ == "__main__":
    main()
