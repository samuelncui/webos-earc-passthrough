# Known issues

Every open problem in one place: what the plugin works only with, what the TV cannot do, defects
seen in tests, what has not been verified and the gaps in the testing. Each entry says what is
seen, where it is known from and what would settle it. The measurements behind them are in
[FINDINGS.md](FINDINGS.md); suite case ids (`S14`, `T16`, ...) are those of `tests/suite.py`
([TESTING.md](TESTING.md)).

Add a problem under the heading it fits, most important first. When one is fixed, remove it here
and record in FINDINGS.md what it taught about the platform, if anything.

## Compatibility

- **Tested on one TV only**: an LG OLED65G6PSA, webOS 26 (SDK 11.2.0), firmware 43.21.98, with an
  LG S80TR soundbar on eARC. Other models, firmware and receivers are untested.
- **The prebuilt release fits that firmware only.** It replaces eight of LG's GStreamer plugins and
  one library with copies built from LG's source for 43.21.98, and the plugin is linked against
  that TV's libraries. On a TV whose LG files differ from that firmware's, the installer
  installs nothing (DEVELOPMENT.md, "LG's GStreamer components"). On another TV, build for it
  ([INSTALL.md](INSTALL.md#4-build-for-your-tv), step 4).
- **After a firmware update the plugin runs without the copies.** The boot hook then binds none of
  them, so LG's new files stay in place (`/tmp/earcpass-boot.log` names the files that differ), but
  the plugin still loads: only what LG's own components pass on reaches it, and it uses the old
  firmware's decoder interface (next entry). Uninstall before updating the firmware, then build for
  the new one.
- **The TV's decoder interface is this firmware's**: the ioctls of `/dev/lg/adec0`, LG's module IPC
  library and the codec numbers of this kernel (FINDINGS.md, "The sink, the DSP and the TV's
  decoder"). Where the decoder cannot be opened the plugin decodes to stereo PCM and says so in
  `/tmp/earcpass.log`; a TV whose interface differs in a way the open does not catch is untested.
- **Not together with dts_restore_plus or webos-lghd**: they replace or add the same components.

## Limits of the TV

The TV behaves so for its own formats as well, or cannot do more; the plugin cannot change it.

- **No sound at a playback speed other than normal** (an app's 2x playback): the kernel routes
  eARC to PCM while the speed is not 1; the sound comes back at normal speed (FINDINGS.md,
  "Timing").
- **After a seek the sound runs about 0.3 s behind** the playback position for a moment, as LG's own
  Dolby formats do on the same route (FINDINGS.md, "Timing").
- **A change of the sound settings during a playback** makes the soundbar lose the signal briefly,
  more than once (S15; FINDINGS.md, "Timing").
- **With the digital output PCM** the soundbar gets stereo, much quieter than passthrough, as for
  LG's own E-AC3 (FINDINGS.md, "Levels").
- **No passthrough with WOW Orchestra**: the TV treats Pass Through as Auto in that mode
  (FINDINGS.md, "WOW Orchestra").
- **Decoded sound is at most 5.1**: when the TV decodes, the extra channels of 6.1/7.1 and DTS:X
  objects are lost (the TV's MAT decoder gives TrueHD as 5.1, FFmpeg decodes DTS's 5.1 core or
  first channel set). TrueHD's Atmos objects reach the soundbar only under Auto, as Dolby MAT
  (README.md, "How it plays").
- **Always decoded, also under Pass Through**: DTS Express (mostly commentaries), DTS CD WAV files
  and other DTS at 44.1 kHz, which the link to the receiver cannot carry (FINDINGS.md, "LG's media
  pipeline and its demuxers").
- **Not supported**: DTS-UHD (DTS:X Profile 2, used by some streaming releases); bare `.thd` files
  (FINDINGS.md, "LG's media pipeline and its demuxers").

## Defects seen in tests

- **A short gap in the sound after a change of track to decoded DTS** (S14, digital output Auto):
  recorded digitally at the TV's mixer (`MIC=tvmix`, 2026-12-14), every change of track has one or
  two gaps of 15–65 ms within about 2 s, also the change to LG's own E-AC3, so most of it is the
  TV's (FINDINGS.md, "The sink, the DSP and the TV's decoder"). The change from TrueHD to decoded
  DTS has one more, 45 ms about 3 s in, where the sound had run about 0.23 s behind and catches up:
  that one is the plugin's. Not looked into.
- **Brief extra sounds the microphone caught** (S10, S05, S13; 2026-12-11) are not in the TV's
  mixer output: S05 recorded there was clean, and S10 showed only the cut at its seek (the old
  position stops abruptly, then the known 0.3–0.4 s of silence). So they arise after the mixer (the
  Dolby MAT the TV sends, the soundbar locking on it) or are the microphone's noise; an external
  microphone would tell which.
- **A 0.2 s broadband burst** about 12 s into DTS over DASH (T35, once before 2026-12-11); not heard
  again in the three runs since. The element logs input discontinuities and timestamp jumps, which
  would show whether the input caused it if it comes back.

## Not verified

- **Whole films in a real app** with the current build: the suite plays 30–60 s clips in a test
  player. Litefin takes Jellyfin's remote `Play` command, so a whole film can be started from here
  and followed with `tests/watch.py` (TESTING.md); not done yet, since it writes the tester's watch
  history (or needs a test user).
- **The level of decoded sound at the soundbar**: on the earlier route decoded sound came 6–17 dB
  quieter in some runs and louder in others (FINDINGS.md, "The earlier route"). On the TV decoder's
  route the TV's mixer has the same level at every start (five starts of TrueHD under Auto,
  2026-12-14); whether the soundbar's output varies needs an external microphone.
- **The TV with no soundbar connected**: decoding to the TV speakers was verified with the soundbar
  connected and the sound output set to the TV speakers, not with it unplugged (which needs someone
  at the TV; switching the soundbar off remotely would not be the same case).
- **Real DTS-HD at 96 kHz**: only the synthetic vector `dts9624.mkv` (E35) was played, which the
  microphone check cannot match (noise); the test library has no such track (none of the 235 DTS
  tracks in its 374 largest films, 2026-12-14).
- **Receivers that take TrueHD but not DTS-HD**, or that play DTS-HD without listing it: the
  element then decodes DTS (it goes by the receiver's list); not tried.

## Gaps in the testing

- **The TV's microphone is the only one usable remotely, and it is weak**: it hears real content
  late or not at all in some containers (M2TS, MP4, AVI and VOB DTS clips heard 8–20 s late while
  the soundbar showed DTS; T16's resume fails this way), never hears stereo PCM from the soundbar
  (S03 and S11, LG's own PCM, always fail), and a short last phase gives it too few windows to
  judge. Recording with it also changes what is tested: on the earlier route a change into
  decoding after LG's decoder went silent more often with it running (S12 3 of 5 against 1 of 4,
  2026-12-10). Rerun the full suite with a microphone next to the soundbar. Decoded sound can be
  checked digitally at the TV's mixer instead (`MIC=tvmix`, TESTING.md); bitstreams, and what the
  soundbar makes of any input, still need a microphone.
- `dts9624.mkv` (E35) is a synthetic noise loop: correlation cannot match it, so it is listed in the
  report and not counted.
