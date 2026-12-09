# TODO

Open work, most important first. Findings behind each item are in FINDINGS.md.

- **Decoded starts that stay silent.** With a test build that started the settings and receiver
  queries together (about 60 ms off the start), 2 of 28 decoded starts of `sig-truehd.mkv` (digital
  output Auto) stayed silent: the eARC output never switched to the 5.1 layout. Compare 40 starts
  each with and without it; the kernel's `_cb_output_status ... ARC pcm 8 ch 7 acmod` message
  (`/dev/kmsg`) marked every audible start and no silent one, so this needs no microphone
  (`build/probe/cap2.sh`). Keep the change only if it is not the cause.
- **Suite case S13: silent after changing back to TrueHD while decoding** (every run, the old
  element's included). LG's pipeline first reports the `truehd` it noted for that track at the
  start. Try making LG's note harmless when the element leaves a track, then check S13 and T09.
- **Rerun the full suite with the microphone** with the test-signal clips that have a key frame
  every second: cases S06–S11 failed on positions only because the old clips' key frames were 10 s
  apart. Check whether T35's 0.2 s broadband burst (DTS over DASH, about 12 s in, maybe at a segment
  boundary) comes back.
- **Whether a pause and resume or a seek brings back a silent decoded playback**; if so, say so in
  README.md's known issues.
- **Decoded PCM 6–17 dB quieter in some runs** (louder in others), with the soundbar fixed at
  Standard: cause unknown.
- **Trick play** (playback speed other than 1): the kernel forces PCM then; the element should
  decode.
