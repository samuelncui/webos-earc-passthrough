# Testing

How to test the plugin on a TV and look into what the TV does. What the tests found about LG's
platform is in [FINDINGS.md](FINDINGS.md); open problems and the gaps of these tests are in
[KNOWN_ISSUES.md](KNOWN_ISSUES.md). Rules for running tests on a TV: [AGENTS.md](AGENTS.md).

Test in an app: playback through the media service without an app window has no focus, and the TV
then routes and reports audio differently (FINDINGS.md, "Dead ends").

## One playback: `tests/tv-play.sh`

`TV_HOST=tv tests/tv-play.sh SAMPLE [SECONDS]` plays a file, or an HLS or DASH directory, the way
media apps do and reports what reached the receiver:

- `tests/player` is a minimal web app with an HTML5 video element, driven by launch parameters
  (`url`, `cmd` play/pause/stop, `seek`, `audioTrack`) and posting its state back.
  `tests/tv-app.py`, run on the TV, installs it when it changed, serves the file over HTTP from the
  TV (with byte ranges), launches it and follows `TVPLAY_STEPS` (e.g.
  `wait:8,pause:3,play:5,seek:20000,wait:6`, or `track:N` to change the audio track). With
  `TVPLAY_PAUSED=1` it only loads the file until a `play` step, as a player does while it buffers.
- The script sets the sound output (`OUT`, default `external_arc`) when it differs. The digital
  output is the user's setting: it stays as it is unless `OUT_DIGITAL` or a `digital:` step names a
  mode. Both are put back afterwards. In a series the script does not set them again when they are
  already so, as real use does not between playbacks (`TVPLAY_REAPPLY=1` does). In a series of runs
  `TVPLAY_KEEP=1` leaves each run's settings and the shared SSH connection for the next run, and the
  caller puts the settings back at its end (`tests/suite.py` does): changing a setting between runs
  costs seconds and changes what is tested.
- `tests/tv-digital.sh`, run on the TV, is the one place that writes the digital output, and only
  for the input `media`. It restores the mode in `DIGITAL_RESTORE`; set that to the mode you use.
  Without it the reading from before the test is written back, and after a standby that reading is
  Auto whatever the mode in effect (FINDINGS.md, "Other"): the TV may then no longer
  pass bitstreams through.
- Launching the player lights the screen: the screen guard (below) keeps it off during the
  playback, and the script turns it off at the end. The sample stays on the TV for the next run,
  and the soundbar watch and the recording stop with the player: a run takes the playback and
  about 3 s.
- It prints the eARC output type during and after playback, the audio service's codec reports
  (`NL_SOUND` lines from the system log), the demuxer and decoder libraries the playing pipeline
  has loaded, and the plugin log. `GAINS=1` also records the DSP's gain modules
  (`/proc/aaudio/instances/*/prop`) every 0.5 s.
- `SOUNDBAR=host` reads the input format an LG network soundbar reports (`tests/soundbar.py`, LG's
  local control protocol on TCP 9741): the check that the bitstream arrived, which the eARC output
  type alone does not give (it says what the TV sent); it does not tell whether the sound is right
  (FINDINGS.md, "The soundbar"). `SOUNDBAR_VOL=n` sets its volume first, if it differs, and
  leaves it.
- `MIC_REC=out.wav` records the room with a microphone next to the speakers (`MIC`, an ALSA capture
  device of the test machine, default `plughw:0,0`), with `MIC=tv` the TV's built-in microphone
  (recorded on the TV in a private mount namespace in case a boot hook keeps it from LG's services
  with `/dev/null` over its node), or with `MIC=tvmix` the TV mixer's capture tap (decoded sound as
  the mixer has it, digitally, with no room noise; a bitstream does not pass the mixer). The device
  is the one `/proc/asound/pcm` on the TV names `WoV PDM Mic` or `MixerCapture`; where not exactly
  one has that name, `TV_CAPTURE=CARD,DEVICE` names it. `TVPLAY_MIC_CHECK=0` leaves the check of the
  recording to the caller.

## What was heard: `tests/mic.py`

`tests/mic.py REC.wav TRACK.raw...` matches every 3 s of a recording against each audio track of
the sample (cross-correlation, 150 Hz – 3.5 kHz), which tells when which track was heard: the check
that the sound is right. A bitstream played as PCM shows as nothing heard, often with a raised
noise floor, while the soundbar may still show the right format. It then aligns the recording with
the content it found and compares their levels 10 ms by 10 ms, each band's level fitted: it reports
extra sound (a click or a noise burst: far over the aligned track in each of four bands from 2 to
14 kHz; the room and the speakers change the content's own sound in some bands only), dropouts
(0.3 s or more at the noise floor where the track has sound) and, with `--events T1,T2,...`
(seconds from the start of the recording), how soon after each event the content was heard. It
judges against the recording's own noise floor, so a weak microphone works as long as the content
stands above it. The results are appended to its line and written to `REC.json`.

`tests/tv-play.sh` passes no events, so its check can report a dropout at the start of a bitstream
(the content's first second, while the soundbar locks) and at the end of a playback stopped before
the end of the sample (the silence after the stop, where the sample goes on).

## The matrix: `tests/suite.py`

`tests/suite.py --tv HOST --soundbar HOST [--mic DEVICE] [--volume N] [--only ID,...]` runs the
whole matrix (`--mic ''` without a microphone: then nothing checks what was heard): each TV setting
(digital output Pass Through, Auto, PCM, and passthrough turned off in `earcpass.conf`) with each
codec (TrueHD Atmos, DTS core, DTS-ES, DTS-HD HRA, DTS-HD MA, DTS:X, DTS Express), each container
(MKV, MP4, Blu-ray M2TS with its secondary audio, 188-byte TS, AVI, VOB, DTS CD WAV, HLS with TS and
fMP4 segments, DASH), and each operation (pause, resume, seek, start after a long load, change of
audio track, change of the digital output during playback) on at least one of them, with E-AC3 as
LG's own reference. Case ids: `E` the plugin's cases, `T` containers and streams, `S` test-signal
clips.

- It works out what each phase should give from the plugin's rules, sets the soundbar's volume once
  (`--volume`, default 5) and writes `report-earcpass.md` (the `E` and `S`
  cases) and `report-demuxers.md` (the `T` cases) into `--out` (default `build/suite`): per phase
  the plugin's mode, the format the soundbar showed and how long it took to lock, whether the
  microphone heard the expected track, and pass or fail.
- It compares LG's crash records (`/var/spool/faultmanager/crash/`) before and after each case: a
  case during which something crashed fails, and the suite stops there, because after a crash LG's
  media service may play nothing until a reboot.
- For each recording it runs `tests/mic.py` again with the start of each phase as an event (phase
  times and the recording's start are both on the test machine's clock), unless its `.json` already
  has these events and is newer than `tests/mic.py`. A phase that expects sound fails on extra sound
  from its start on, on a dropout after its settling time, or when the content is not heard within
  `HEARD_WITHIN` (4 s) of its start. `--report-only` writes the reports again from the logs.
- Synthetic test vectors (`SYNTHETIC`: `dts9624.mkv`) are listed separately and not counted.
- It records the TV's model, firmware and SDK version, the soundbar's model and the installed
  plugin's SHA-256 with each run (`env.json`).

### Test-signal clips

The transitions (start, resume, seek, pause, change of track or setting) are also tested with
test-signal clips (cases `S01`–`S18`), which `python3 tests/tone.py --make build/samples` writes:
`tone-truehd.mkv`, `tone-dts.mkv`, `tone-pcm.mkv` (LG's own PCM path: the baseline for the room and
the microphone), `tone-eac3.mkv` (LG's own E-AC3) and `tone-multi.mkv` (TrueHD, E-AC3 and DTS
tracks, in `av-multi.mkv`'s order), 60 s each, with a key frame every second (LG's player seeks to
the key frame before the position asked). Every channel carries one steady tone at −20 dBFS, each
track its own set of frequencies, so the microphone tells the tracks apart; FC also carries a sweep
from 4500 Hz at 100 Hz/s whose frequency is the playback position.

For these samples the suite runs `tests/tone.py` instead of `tests/mic.py`: every 10 ms it finds
which track's tones are heard and at which position, and reports another track's tones or
broadband noise (35 dB over the recording's first second in each band from 2 to 14 kHz) as extra
sound, the tones falling 12 dB from 0.2 s after they began as a dropout, and a change of position by
more than 0.06 s without an event in the 4 s before or 0.3 s after as a jump (LG's own PCM drifts up
to about 0.03 s; the logged time of an event can trail its effect). Per phase the suite then checks:

- nothing is heard before the start, while loading or while paused;
- the tones are heard within 4 s of a start or a change of track, 3 s of a seek or a change of
  setting and 2 s of a resume;
- the first position heard after a start (the time since it, less 0 to 1 s; after a resume-style
  start, from the seek target to that plus the delay and 0.5 s) and after a seek (the target plus
  the time since, ±0.3 s; 0.25 s more through a TV decoder, FINDINGS.md, "Timing");
- the old position stops within 0.5 s of a seek and does not come back, and the old track stops
  once the new one is heard, at most 1.5 s after a change of track (its audio queued in front of
  LG's sink plays out);
- position minus time changes by the pause's length at a resume and stays the same at a change of
  track or setting (±0.2 s).

Where the position cannot be measured (decoded PCM reaches the room weaker, the sweep with it)
those checks are left out; level changes (bitstream against PCM) are only reported. A microphone can
receive FL, FR and SL 33–42 dB below FC, so a track's tones count as heard on those that stand
20 dB over the noise, at least two (FC and SR).

### Samples

The suite's samples are in `build/samples` (names in `CASES`). The repository holds none of them:
apart from the test-signal clips, supply your own in the formats below. They are 30 s clips with a
video track, `av-truehd-atmos.mkv`/`.mp4`/`.ts`, `av-dts-core.mkv`, `av-dtshd-ma2.mkv`/`.ts`,
`av-dtsx.mkv`, `av-eac3.mkv`, `av-eac3-atmos.mkv`, two cuts from Blu-ray discs (`real-truehd.m2ts`
with a TrueHD track, `real-dtshd.m2ts` with a DTS-HD MA track; each with at least two audio tracks
and long enough for a seek to 30 s), and two made with `ffmpeg -c copy` from those: `av-multi.mkv`
(the TrueHD, E-AC3 and DTS-HD MA tracks) and `av-lgmulti.mkv` (E-AC3 plus the same audio encoded as
AC-3).

Further samples: `lbr.mkv`/`.mp4`/`.m2ts`/`.ts` and `hls-lbr-*` (DTS Express, from the sample
attached to FFmpeg ticket 6124), `lbr-sec.m2ts` and `eac3-sec.m2ts` (Blu-ray secondary audio: an
M2TS with its PMT stream type changed to 0xA2 or 0xA1 and the CRC updated), `dtses.mkv` (DTS-ES) and
`dts9624.mkv` (DTS-HD HRA at 96 kHz, a synthetic test vector of six full-scale noise frames in a
loop), both from FFmpeg's test samples, `hra.mkv`/`.m2ts` (DTS-HD HRA at 48 kHz, cut from a disc
with such a track), `dtscd16.wav` (DTS CD, FFmpeg's `dtswavsample16.wav` cut to 30 s), and HLS and
DASH streams made from the other samples with `ffmpeg -c copy -f hls` (`-hls_segment_type mpegts` or
`fmp4`) or `-f dash -use_timeline 1` (without the timeline the manifest gives the wrong segment
durations and the TV refuses it), as directories `hls-<codec>-ts`, `hls-<codec>-fmp4` and
`dash-<codec>`.

Samples need a video track for the app to play them like a film; a black one will do:

```sh
ffmpeg -f lavfi -i color=c=black:s=1280x720:r=24 -i audio.mkv -map 0:v -map 1:a \
	-c:v libx264 -preset ultrafast -tune stillimage -pix_fmt yuv420p -c:a copy -shortest out.mkv
```

M2TS samples have to be cut from a disc rip without re-muxing (`dd`, or `ffmpeg -c copy -f mpegts`
with `-mpegts_m2ts_mode 1`), because the Blu-ray stream types the demuxer needs come with the HDMV
registration of BDAV streams.

## Real playbacks: `tests/watch.py`

`tests/watch.py --tv HOST --soundbar HOST [--jellyfin URL --jellyfin-token-file FILE
--jellyfin-user NAME]` follows real playbacks in any app (for example Litefin) until stopped and
puts on one timeline the soundbar's input format, the plugin log, the audio service's codec reports
and, with Jellyfin, what is playing and the pause, resume and seek events; at the end it prints a
summary per playback (formats seen, how long the soundbar took to settle after each event).

## Around the tests

- `tests/tv-clean.sh HOST` removes what the tests leave on the TV (the test player app, the cached
  sample, the helpers' files and processes); run it when a round of tests is done.
- `tests/tv-screen-guard.sh` is the screen guard: copied to the TV and run there during tests, it
  subscribes to the power service's state and turns the screen off at each change to lit, and does
  nothing in between. `tests/tv-play.sh` and `tests/tv-power.sh` start it, `tests/tv-clean.sh`
  stops it.
- `TV_HOST=tv TV_MAC=mac tests/tv-power.sh wake|standby|reboot`: `wake` brings the TV up with SSH
  and starts the screen guard, from whatever it is doing: off (Wake-on-LAN, with "Turn on via Wi-Fi"
  or LAN on), booting, going into standby, already on, or in Homebrew Channel's failsafe mode, which
  has a root telnet instead of SSH (FINDINGS.md, "Other"): it then copies the screen guard to the TV
  over telnet (`tests/tv-telnet.py`, which runs one command on that telnet), waits until the
  failsafe flag is gone and restarts the TV. A TV that answers for 180 s with neither SSH nor telnet
  is reported, for the owner to turn off. `standby` puts the TV into standby as the remote's power
  key does (`tvpower/power/powerOff`, reason `remoteKey`) and `reboot` restarts it, both once
  Homebrew Channel's startup has finished (switched off or restarted before, the TV boots next time
  in the failsafe mode); `reboot` then brings it up as `wake` does.

## Diagnostics on the TV

- `/tmp/earcpass.log`: the sound settings, the receiver's formats, the mode, caps, `media-info`,
  the TV decoder's events and eARC changes of each playback.
- `/var/log/messages`: `NL_SOUND` lines with the audio service's input codec and eARC output codec.
- `/tmp/var/log/legacy-log`: the kernel's audio logs (`lgao`, `alsasndout`, `aud_kaimc`);
  `/dev/kmsg` has them with microsecond timestamps.
- `/proc/lgtv-driver/audio/sndout`: the kernel's eARC routing.
- `/proc/aaudio/dot_module_connection` and `/proc/aaudio/instances/`: the DSP's module graph and
  modules. Do not read the graph during a start or a change of track or setting: it can deadlock the
  audio driver (FINDINGS.md, "Crashes and hangs").
- ALSA controls: read one at a time (`amixer -c 0 cget name=...`), write none (AGENTS.md).
- Crash records: `/tmp/crash_component`, `/var/spool/faultmanager/crash/` (FINDINGS.md, "Crashes and
  hangs").
