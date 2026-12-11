# TODO

Open work, most important first. Findings behind each item are in FINDINGS.md.

- **Rerun the full suite with an external microphone**: the TV's own microphone hears real content
  late or not at all (M2TS, MP4, AVI and VOB DTS clips heard 8–20 s late while the soundbar showed
  DTS; LG's own PCM tone clip not at all; a short last phase gives too few windows), and
  recording with it makes changes into decoding fail more often. Also to check whether T35's 0.2 s
  broadband burst (DTS over DASH, about 12 s in) comes back: the element now logs input
  discontinuities and timestamp jumps.
- **A 20 ms dropout at a change of track from TrueHD to decoded DTS** (S14, every run, about 1 s
  into the DTS): the sound first runs about 0.23 s behind and then catches up. Small; not looked
  into.
- **Brief extra sounds the microphone caught**, once each in the last runs (2026-12-11): S10 under
  Auto at the start, in the moment the soundbar locked on Dolby Audio (a click?); S13 under Pass
  Through, the other two tracks' tones during LG's own E-AC3 phase for 5 s (not again in 2 reruns).
  Watch whether they come back.
- **Decoded PCM 6–17 dB quieter in some runs** (louder in others), with the soundbar fixed at
  Standard, seen on the multichannel PCM path the element no longer uses: check whether it remains
  on the TV decoder's route.
