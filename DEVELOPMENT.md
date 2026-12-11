# Development

How the plugin works, how to build it and how to test it on a TV. What LG's platform does, and the
approaches that did not work, are in [FINDINGS.md](FINDINGS.md).

## How it works

LG's app playback runs in `starfish-media-pipeline` (`playbin3`): LG's demuxer, an audio decoder,
then LG's audio sink (GstLgAudioRender), which the resource manager binds to an audio decoder port
(ADEC0/1) of the DSP. There is no decoder for TrueHD or DTS. The element `earcpass`
(`src/gstearcpass.c`) is registered with rank PRIMARY + 20 for `audio/x-true-hd`, `audio/x-dts`,
`audio/x-dtsh`, `audio/x-dtsl`, `audio/x-dtse` (MP4's DTS Express), Matroska's `A_TRUEHD`/`A_DTS`
and MP4's `audio/x-gst-fourcc-mlpa` (TrueHD), so decodebin3 plugs it in as that decoder (DVD DTS
reaches it through `dcaparse` as `audio/x-dts`). It is installed
through a GStreamer registry overlay (`tv/gst-overlay.sh`, shared with webos-dovi-l5fix): LG's
pipelines read only their registry file, so the overlay builds a copy that also lists the extra
plugin directories, checks that no stock element was lost and bind-mounts it over LG's file; a boot
hook applies it again at every boot.

### LG's GStreamer components

LG builds its GStreamer without DTS ("Disable DTS audio codec ... since 25Y model" in LG's source
history): outside MKV its demuxers drop DTS tracks, and there is no DTS typefinder, parser or RIFF
mapping either. Its TS demuxer also has the Blu-ray TrueHD case compiled out. The DTS code is still
in LG's published source, mostly as upstream GStreamer has it, behind LG's `DTS_SUPPORT` switch.
`scripts/build-lg-plugins.sh` builds copies of the components concerned from that source (LG Open
Source Center, OLED65G6PSA, "webOS26 WO 2.0", GStreamer 1.24.10, the version on the TV) with the
switch on, so the DTS support is LG's and upstream's code rather than new code:

| Copy | Replaces | DTS it brings |
|---|---|---|
| `libgstisomp4.so` | qtdemux (MP4, MOV) | DTS tracks (`dtsc`, `dtsh`, `dtsl`, `dtse`) |
| `libgstmpegtsdemux.so` | tsdemux (TS, M2TS) | DTS tracks |
| `libgstavi.so` | avidemux | DTS tracks |
| `libgstmpegpsdemux.so` | mpegpsdemux (VOB, MPG) | DVD DTS (`audio/x-private1-dts`) |
| `libgsttypefindfunctions.so` | the typefinders | DTS in bare `.dts` files, and in WAV files marked as PCM (DTS CDs), which LG's WAV parser looks for with it |
| `libgstaudioparsers.so` | the audio parsers | `dcaparse`, LG's DTS parser (core, DTS-HD, DTS Express): frames and times DTS, drops the DVD header |
| `libgstwavparse.so` | the WAV demuxer | DTS stored as PCM (DTS CDs), with one patch (below) |
| `lib/libgstriff-1.0.so.0.2410.0` | the RIFF library (AVI, WAV, ASF formats) | the DTS format 0x2001, also inside WAVE_FORMAT_EXTENSIBLE (multichannel AVI) |

One more copy fixes a crash rather than adding DTS: `res/libgstadaptiveng.so`, LG's HLS and DASH
demuxers (`hlsdemux2`, `dashdemux2`, in the media framework's resource directory), which crashed on
TrueHD in HLS with fMP4 segments (FINDINGS.md).

Each is built with the switches the TV's own binary shows (its switch-only messages are all in it):
IAMF and zlib in qtdemux (Dolby Vision, push-mode trick play and the DASH secure path are set in
LG's headers, as push-mode trick play in avidemux), the "commercial" properties (`streaming-mode`,
`set-duration`, which LG's player sets) in tsdemux, GIO in the typefinders, OpenSSL (HLS
decryption) and libxml2 in adaptive-ng; WMV and WMA stay off in the RIFF library, and
adaptive-ng's "commercial" switch off, as on the TV. The library's exports are checked against
LG's. Patches remain only where the switch is not enough,
and for the crash:

- the demuxers: DTS on by default and no longer asked of LG's player (`dts-support` smart
  property, which it answers no since the 2025 models);
- tsdemux: the Blu-ray TrueHD substream (0x72) exposed (LG's `#if 0`); both substreams of Blu-ray
  DTS kept (core 0x71 and the DTS-HD extension 0x72; upstream keeps the core only, which is all its
  decoders use); stream types 0x83/0x82 outside Blu-ray taken as TrueHD/DTS when the stream has no
  registration and the program is not ATSC (0x83 stays LPCM where LG takes it as such: Miracast, an
  LPCM descriptor), as ffmpeg writes them; Blu-ray secondary audio (commentaries,
  picture-in-picture) mapped: DD+ (0xA1, which LG plays itself) and DTS-HD LBR, that is DTS
  Express (0xA2);
- qtdemux: TrueHD (`mlpa`) named `audio/x-true-hd` as tsdemux names it; upstream GStreamer has no
  mapping for it either and leaves an unknown fourcc.
- wavparse: DTS stored as PCM looked for with all typefinders (`gst_type_find_helper_for_buffer`):
  the `_with_caps` helper it uses skips the typefinders of loaded plugins, so in a player the check
  never ran (an upstream bug, FINDINGS.md); only an `audio/x-dts` result is taken.
- adaptive-ng, HLS with fMP4 segments: a box at the segment's start that is not complete in the
  data downloaded so far waits for more data (`NEED_MORE_DATA`, which the caller already handles)
  instead of being parsed through an unset byte reader (`moov`, `moof`) or misread from its
  middle (a box it skips): an upstream bug, FINDINGS.md.

LG's `dcaparse` takes DTS from every demuxer except Matroska (whose DTS LG's demuxer, not replaced,
hands over as `audio/x-unknown`): `earcpass` gets whole frames, DVD DTS without its header, and
bare `.dts` files with timestamps, a duration and seeking.

Names stay LG's, so LG's player, which treats `qtdemux`, `tsdemux` and `mpegpsdemux` by name,
handles the copies as its own. `tv/lg-plugins.sh` bind-mounts them over LG's files (plugins over
`/usr/lib/gstreamer-1.0`, the library over `/usr/lib`, adaptive-ng over
`/usr/palm/resources/com.webos.resource.media-framework.resource/lib/gstreamer-1.0`; boot hook
`20-earcpass`, before the overlay's `30-gst-overlay`, whose rebuild picks up the changed files);
`install.sh` first checks that each copy loads (the plugins with the copied library), and puts LG's
back if the overlay build fails. Not built with the switch: LG's Matroska demuxer (its DTS track
already reaches the element) and LG's hardware decoder proxy (`decproxy`, `fakedec`), whose DTS
would claim the tracks for a DSP that has no DTS decoder.

This rests on two conditions of the TV it is made for: its firmware is not updated (the copies are
of LG's code for 43.21.98; after an update they would replace newer versions), and
dts_restore_plus is not installed (it bind-mounts its own copies over some of the same files).
There is no check of LG's files against the firmware, by decision: the user keeps the firmware.

### Mode

The mode follows the TV's sound settings, as the TV does for its own formats: sound to the external
device only, digital output Pass Through and eARC on select the bitstream mode; anything else
decodes (with Auto the TV re-encodes to Dolby MAT, with WOW Orchestra it mixes). The element reads
the settings when it goes to READY and then follows them through a settings service subscription;
a change takes effect at the next buffer, both ways. With the input caps it also asks the TV which
formats the receiver takes (arccontroller `getARCState`, as Kodi does): TrueHD needs "TrueHD" in
the TV's list (`earcCapability`), DTS also needs DTS-HD or DTS:X in the receiver's own list
(`advancedEarcCapability`). DTS the link cannot carry is decoded for the rest of the playback:
DTS-HD type IV bursts take DTS with its core, 16-bit big-endian, at 48 kHz or a multiple, so not
DTS Express (a DTS-HD substream without a core), 14-bit or little-endian DTS (DTS CDs) or DTS at
44.1 kHz. The element decodes once FFmpeg's packer has refused the first 4 frames (a DTS stream it
takes begins with at most one stray extension frame).

A change of audio track follows the same rule. Between TrueHD and DTS decodebin3 keeps the element
and sends new caps; a track LG decodes (AC-3, E-AC3, ...) replaces it, and an element that comes
in after another decoder starts in the mode the settings ask for, as at the start.

### Keeping LG's pipeline alive

A crash of LG's pipeline can leave the TV playing nothing until a reboot (FINDINGS.md, "Crashes,
and the TV stuck after them"), so two rules hold throughout:

- LG's sink gets caps only with a buffer after them: the decoder's caps with its first PCM, FFmpeg's
  with its first decoded frame (at its real rate). The sink reopens its renderer for each caps
  event whose format differs and crashed on a second one before any data.
- The `luna-send` processes the element starts (settings subscription, settings and receiver
  queries) die with the pipeline process (`PR_SET_PDEATHSIG`, set in the child by
  `die_with_parent`; the thread that starts each one lives as long as it does) and inherit none of
  its descriptors (GLib's spawn closes them).

### Through the TV's decoder

LG's own Dolby formats reach the DSP through a decoder of the kernel's (`/dev/lg/adec0`), which LG's
`ac3_audiodec` fronts; the kernel routes eARC by the codec that decoder reports, and gives it a
real pass-through route. The DSP has a MAT decoder, and `src/lgkdec.c` fronts it the way
`ac3_audiodec` fronts the E-AC3 one (LG's module IPC library: an `appsrc` and two `appsink`s
connected to the decoder in the DSP graph, FINDINGS.md). The decoder is the one of the sink's slot
(the sink's `index`; the other slot if it is taken).

1. **Framing.** LG's MKV and MP4 demuxers deliver one TrueHD access unit, or one DTS frame with its
   extension, per buffer; such buffers go to the packer as they are. From the first buffer that is
   not one frame until the next flush, FFmpeg's parsers split and join them: Blu-ray M2TS carries a
   DTS core frame and its extension in separate packets, and a packet could hold several TrueHD
   access units.
2. **Packing.** FFmpeg's spdif muxer (big-endian, like Kodi) packs the frames into IEC 61937
   bursts: MAT for TrueHD, DTS-HD type IV at 768 kHz for DTS, both for an 8-channel 192 kHz link.
   DTS uses the same link because the TV will not mark eARC as DTS; the receiver recognises DTS by
   its burst headers. Timestamps run from the first packed frame.
3. **TrueHD.** Each MAT burst's payload is one frame for the decoder, 20 ms apart. The decoder gives
   10-channel 32-bit PCM and Dolby's object metadata; both go to the sink with the caps and buffer
   flags `ac3_audiodec` gives its decoder's output (`codec=20`, `acmod`, `dolby`, `atmos`). Its
   timestamps are all 0, so the PCM is timed from the first frame fed since the start or the last
   flush, and what it gives between a flush and its flush event is dropped. After a flush it needs
   its first event again (`lgkdec_feed` sends it).
4. **DTS.** The decoder is given none of it: under Pass Through the DTS link goes as the
   pass-through stream (below) with silent PCM in the decoder's format; otherwise FFmpeg decodes it
   and its 5.1 goes in the decoder's format (its first six channels are FL FR FC LFE SL SR, the
   order of FFmpeg's slots), at the stream's rate. The kernel sets the decoder's route up only once
   it has decoded a frame, and routes eARC anew (a resume, a change of the setting) only for a
   decoder that decodes, so for DTS the decoder decodes frames of TrueHD silence
   (`src/matsilence.h`, made by `scripts/mat-silence.sh`): one when it is opened or flushed, then
   one for each 20 ms of DTS sent. Their output is dropped; the first event gives the format.
5. **Pass-through stream.** Under Pass Through each burst also goes to the sink as the ES (flag
   0x200000; caps `es=true, codec-str=mat, data-rate=192000`, 8 channels of 16 bit), and the
   kernel passes it to eARC on the decoder's route. A change of the setting adds or drops those
   caps fields; the sink keeps its renderer for caps that differ only there, so a new stream id
   makes it set the renderer up again (once it has had caps from the element).
6. **eARC mode.** LG's pipeline reports the codec to the audio service, which sets the eARC
   output by it, as the track's mime type without `audio/x-`: `true-hd` for TrueHD and `unknown`
   for DTS in MKV, both taken for PCM. When it sets its mode the element posts an application
   message `media-info` with its input's stream id, `type=0` and `mime-type=audio/x-truehd`; the
   pipeline (libpf) then takes that mime type for the track and reports `truehd`, and reports the
   same when it reconnects its audio at a resume. eARC then follows the settings as for LG's own
   Dolby formats: `2,6,0,0,0` (TrueHD, unmixed) under Pass Through, `2,7,0,0,1` (MAT re-encoded
   from the mixed PCM) under Auto, stereo PCM under PCM. Decoding while the TV passes through (the
   receiver does not take the format, `EARCPASS_PASSTHROUGH=0`, DTS the link cannot carry) reports
   6-channel `audio/x-pcm` instead: for `truehd` eARC stays in its pass-through mode, silent with no
   pass-through stream; for `pcm` it takes 6-channel PCM (`2,1,6,0,0`). The message must carry no
   `codec-name`, `immersive`, `dual-mono` or `out-channels` field (those send it down another path,
   where only DTS names count).
7. **The sink.** The element leaves the sink's `pcm-multi-ch` off, as LG's decoders have it:
   turned on while the sink rendered another decoder's stream, the sink hung (FINDINGS.md).

Without the TV's decoder (`EARCPASS_TV_DECODER=0`, or no decoder slot free) FFmpeg decodes, also
under Pass Through, derived from webos-lghd: TrueHD and DTS to the stream's own 5.1 presentation
where it has one (TrueHD's 6-channel substream, the DTS core without its 6.1/7.1 extension, the
first channel set of DTS-HD MA; a 6.1 back centre is then in the surrounds rather than dropped), as
8 x S32LE in the slot order LG's DSP takes (FL FR FC LFE RL RR, then zeros; 7.1 side channels of
a stream without one fold into the rears at -3 dB), then folded down to stereo (L = FL + 0.707 FC
+ 0.707 RL, R alike, scaled against clipping) and reported as 2-channel `pcm`: of multichannel PCM
it gets as plain PCM the TV plays only the front pair.

## Layout

| Path | |
|---|---|
| `src/gstearcpass.c` | the element |
| `src/lgkdec.c` | a front end to the TV's own audio decoder (`/dev/lg/adec0`, LG's module IPC library) |
| `scripts/build-lg-plugins.sh` | the copies of LG's GStreamer components: fetches LG's source, patches, builds and checks them |
| `tv/` | installer, uninstaller, default settings, `lg-plugins.sh` and its boot hook, the registry overlay and its boot hook |
| `scripts/` | build container steps, packaging, `tv-dev.sh` |
| `tests/` | the test player app and scripts (below) |
| `cross/` | `glibconfig.h` for the 32-bit ARM target |

## Build

```sh
podman build -t webos-earc-passthrough-build .
alias run='podman run --rm --network host -v "$PWD":/src:Z -w /src webos-earc-passthrough-build'
scripts/fetch-sysroot.sh root@TV      # the TV's libraries, for linking only
run scripts/ffmpeg.sh                 # minimal static FFmpeg: build/armv7/ffmpeg
run scripts/cross-build.sh            # build/armv7/libgstearcpass.so
run scripts/build-lg-plugins.sh      # build/armv7/lg/ (downloads LG's source the first time)
run scripts/package.sh                # build/dist/webos-earc-passthrough-VERSION-armv7.tar.gz
```

The cross builds link against the TV's own libraries with `--no-undefined`, so a symbol the TV
lacks fails at build time. Target: 32-bit ARM, soft-float ABI, glibc ≥ 2.38 as built here (from the
container's headers). `earcpass` needs GLib ≥ 2.56 and GStreamer ≥ 1.18; the demuxer copies need
LG's GStreamer 1.24.10 libraries (they call LG's additions such as
`gst_element_get_smart_properties`). Each build prints the newest glibc symbol it uses.

`scripts/tv-dev.sh install|remove TV` puts fresh builds on a TV that already has the overlay
(earcpass into it, the copies of LG's components bound over LG's) and stops idle pre-started
pipelines, so the next playback loads them.

## Testing on a TV

`TV_HOST=tv tests/tv-play.sh SAMPLE [SECONDS]` plays a file, or an HLS or DASH directory, the way
media apps do and reports what reached the receiver:

- `tests/player` is a minimal web app with an HTML5 video element, driven by launch parameters
  (`url`, `cmd` play/pause/stop, `seek`, `audioTrack`) and posting its state back. `tests/tv-app.py`,
  run on the TV, installs it when it changed, serves the file over HTTP from the TV (with byte
  ranges), launches it and follows `TVPLAY_STEPS` (e.g. `wait:8,pause:3,play:5,seek:20000,wait:6`,
  or `track:N` to change the audio track). With `TVPLAY_PAUSED=1` it only loads the file until a
  `play` step, as a player does while it buffers.
- The script sets the sound output (`OUT`, default `external_arc`) and digital output
  (`OUT_DIGITAL`, default `passThrough`) when they differ, and puts them back afterwards; it keeps
  the screen off during and after the playback (the TV is an OLED; launching the player wakes it).
  It does not set them again when they are already so, as real use does not between playbacks
  (`TVPLAY_REAPPLY=1` does). In a series of runs `TVPLAY_KEEP=1` leaves each run's settings and the
  shared SSH connection for the next run, and the caller puts the settings back at its end
  (`tests/suite.py` does): changing a setting between runs costs seconds and changes what is tested
  (decoded starts went silent less often with the digital output switched before each start).
  The sample stays on the TV for the next run, and the soundbar watch and the recording stop with
  the player: a run takes the playback and about 3 s (an 8 s playback about 10.5 s).
  `TVPLAY_MIC_CHECK=0` leaves the recording's check to the caller (`tests/suite.py` checks all
  cases' recordings at its end, side by side).
- It prints the eARC output type during and after playback, the audio service's codec reports
  (`NL_SOUND` lines from the system log) and the plugin log.
- `SOUNDBAR=host` reads the input format an LG network soundbar reports (`tests/soundbar.py`, LG's
  local control protocol on TCP 9741): the check that the bitstream arrived, which the eARC output
  type alone does not give (it says what the TV sent); it does not tell whether the sound is
  right. `SOUNDBAR_VOL=n` sets its volume first, if it differs, and leaves it.
- `MIC_REC=out.wav` records the room with a microphone next to the speakers (`MIC`, default
  `plughw:0,0`), or with `MIC=tv` the TV's built-in far-field microphone (card 1 device 0 on the
  G6, raw two-channel PDM, recorded on the TV in a private mount namespace in case a boot hook
  keeps it from LG's services with `/dev/null` over its node; a fixed position, a low level that
  `tests/mic.py` judges against its own noise floor). Recording on the TV is not neutral: with it
  running, a change of track into decoding after LG's decoder went silent more often (suite case
  S12's last change 4 of 5 runs, 1 of 4 with the recording started after the change); `tests/mic.py` then matches every 3 s of it against each audio track of the
  sample (cross-correlation), which tells when which track was heard: the check that the sound is
  right. A bitstream played as PCM shows as nothing heard, often with a raised noise floor, while
  the soundbar may still show the right format. It then aligns the recording with the content it
  found and compares their levels 10 ms by 10 ms, each band's level fitted: it reports extra sound
  (a click or a noise burst: far over the aligned track in each of four bands from 2 to 14 kHz;
  the room and the speakers change the content's own sound in some bands only), dropouts (0.3 s
  or more at the noise floor where the track has sound) and, with `--events T1,T2,...` (seconds
  from the start of the recording), how soon after each event the content was heard. These are
  appended to its line and are in `out.json`.
- It also lists the demuxer and decoder libraries the playing pipeline has loaded; `GAINS=1` also
  records the DSP's gain modules (`/proc/aaudio/instances/*/prop`) every 0.5 s.

Test in an app: playback through the media service without an app window has no focus, and the
TV then routes and reports audio differently.

`tests/suite.py --tv HOST --soundbar HOST [--mic DEVICE] [--volume N] [--only ID,...]` runs the
whole matrix (`--mic ''` without a microphone: then nothing checks what was heard): each TV setting
(digital output Pass Through, Auto, PCM, and passthrough turned off in `earcpass.conf`) with each
codec (TrueHD Atmos, DTS core, DTS-ES, DTS-HD HRA, DTS-HD MA, DTS:X, DTS Express), each container
(MKV, MP4, Blu-ray M2TS with its secondary audio, 188-byte TS, AVI, VOB, DTS CD WAV, HLS with TS and
fMP4 segments, DASH), and each operation (pause, resume, seek, start after a long load, change of
audio track, change of the digital output during playback) on at least one of them, with E-AC3 as
LG's own reference. It works out what each phase should give from the plugin's rules, sets the
soundbar's volume once (`--volume`, default 5; 1 without a microphone) and writes
`build/suite/report-earcpass.md` and `report-demuxers.md`: per phase the plugin's mode, the format
the soundbar showed and how long it took to lock, whether the microphone heard the expected track,
and pass or fail. It also compares LG's crash records (`/var/spool/faultmanager/crash/`) before each
case and after it, from one case to the next: a case during which something crashed fails, and the
suite stops there, because after a crash LG's media service may play nothing until a reboot.
`--report-only` writes the reports again from the logs. For each recording it runs `tests/mic.py`
again with the start of each phase as an event (phase times and the recording's start are both on
the test machine's clock), unless its `.json` already has these events and is newer than `tests/mic.py`; a
phase that expects sound fails on extra sound from its start on, on a dropout after its settling
time, or when the content is not heard within `HEARD_WITHIN` (4 s) of its start. Synthetic test
vectors (`SYNTHETIC`: `dts9624.mkv`, six full-scale noise frames in a loop) are listed separately
and not counted in the pass count. Its samples (in `build/samples`, names in
`CASES`) are 30 s clips with a video track: `av-truehd-atmos.mkv`/`.mp4`/ `.ts`, `av-dts-core.mkv`,
`av-dtshd-ma2.mkv`/`.ts`, `av-dtsx.mkv`, `av-eac3.mkv`, `av-eac3-atmos.mkv`, two cuts from Blu-ray
discs (`real-truehd.m2ts`, `real-dtshd.m2ts`), and two made with `ffmpeg -c copy` from those:
`av-multi.mkv` (the TrueHD, E-AC3 and DTS-HD MA tracks) and `av-lgmulti.mkv` (E-AC3 plus the same
audio encoded as AC-3).

The transitions (start, resume, seek, pause, change of track or setting) are also tested with
test-signal clips (cases `S01`–`S16`), which `python3 tests/tone.py --make build/samples` writes:
`tone-truehd.mkv`, `tone-dts.mkv`, `tone-pcm.mkv` (LG's own PCM path: the baseline for the room and
the microphone) and `tone-multi.mkv` (TrueHD, E-AC3 and DTS tracks, in `av-multi.mkv`'s order), 60 s
each, with a key frame every second (LG's player seeks to the key frame before the position
asked). Every channel carries one steady tone at −20 dBFS, each track its own set of frequencies, so
the microphone tells the tracks apart; FC also carries a sweep from 4500 Hz at 100 Hz/s whose
frequency is the playback position. For these samples the suite runs `tests/tone.py` instead of
`tests/mic.py`: every 10 ms it finds which track's tones are heard and at which position, and reports
another track's tones or broadband noise (35 dB over the recording's first second in each band from
2 to 14 kHz) as extra sound, the tones falling 12 dB from 0.2 s after they began as a dropout, and a
change of position by more than 0.06 s without an event in the 4 s before or 0.3 s after as a jump
(LG's own PCM drifts up to about 0.03 s; the logged time of an event can trail its effect). Per phase the suite then checks that nothing is heard
before the start, while loading or while paused; that the tones are heard within 4 s of a start or a
change of track, 3 s of a seek or a change of setting and 2 s of a resume; the first position heard
after a start (the time since it, less 0 to 1 s; after a resume-style start, from the seek target to
that plus the delay and 0.5 s) and after a seek (the target plus the time since, ±0.3 s); that the old
position stops within 0.5 s of a seek and does not come back, and the old track stops once the new
one is heard, at most 1.5 s after a change of track (its audio queued in front of LG's sink plays
out); and that position minus time changes by the pause's length at a resume and stays
the same at a change of track or setting (±0.2 s); where the position cannot be measured (decoded
PCM reaches the room weaker, the sweep with it) these checks are left out. Level changes (bitstream against PCM) are only
reported. In the room FL, FR and SL arrive 33–42 dB below FC (`build/probe/sig`), so a track's tones
count as heard on those that stand 20 dB over the noise, at least two (FC and SR).

`tests/tv-clean.sh HOST` removes what the tests leave on the TV (the test player app, the cached
sample, the helpers' files and processes); run it when a round of tests is done.

`TV_HOST=tv TV_MAC=mac tests/tv-power.sh wake|standby` turns the TV on from standby with
Wake-on-LAN (with "Turn on via Wi-Fi" or LAN on) and its screen off as soon as SSH answers, or puts
it back into standby as the remote's power key does (`tvpower/power/powerOff`, reason
`remoteKey`).

`tests/watch.py --tv HOST --soundbar HOST [--jellyfin URL --jellyfin-token-file FILE
--jellyfin-user NAME]` follows real playbacks in any app (for example Litefin) until stopped and
puts on one timeline the soundbar's input format, the plugin log, the audio service's codec reports
and, with Jellyfin, what is playing and the pause, resume and seek events; at the end it prints a
summary per playback (formats seen, how long the soundbar took to settle after each event).

Further samples, also in `CASES`: `lbr.mkv`/`.mp4`/`.m2ts`/`.ts` and `hls-lbr-*` (DTS Express, from
the sample attached to FFmpeg ticket 6124), `lbr-sec.m2ts` and `eac3-sec.m2ts` (Blu-ray secondary
audio: an M2TS with its PMT stream type changed to 0xA2 or 0xA1 and the CRC updated), `dtses.mkv`,
`dts9624.mkv` and `hra.mkv`/`.m2ts` (DTS-ES, DTS-HD HRA at 96 kHz and at 48 kHz from FFmpeg's test
samples and `hitman_cut.m2ts`; `dts9624.mkv` is a synthetic test vector, six full-scale noise frames
in a loop, which the S80TR plays as clicks in passthrough: it is not counted, and real 96 kHz DTS
has not been tried), `dtscd16.wav` (DTS CD, FFmpeg's `dtswavsample16.wav` cut to 30 s), and HLS and
DASH streams made from the other samples with `ffmpeg -c copy -f hls` (`-hls_segment_type mpegts` or
`fmp4`) or `-f dash -use_timeline 1` (without the timeline the manifest gives the wrong segment
durations and the TV refuses it), as directories `hls-<codec>-ts`, `hls-<codec>-fmp4` and
`dash-<codec>`. `tests/tv-play.sh` takes such a directory and serves it as a stream.

Samples need a video track for the app to play them like a film; a black one will do:

```sh
ffmpeg -f lavfi -i color=c=black:s=1280x720:r=24 -i audio.mkv -map 0:v -map 1:a \
	-c:v libx264 -preset ultrafast -tune stillimage -pix_fmt yuv420p -c:a copy -shortest out.mkv
```

M2TS samples have to be cut from a disc rip without re-muxing (`dd`, or `ffmpeg -c copy -f mpegts`
with `-mpegts_m2ts_mode 1`), because the Blu-ray stream types the demuxer needs come with the HDMV
registration of BDAV streams.

## Diagnostics on the TV

- `/tmp/earcpass.log`: mode, caps, `media-info`, the TV decoder's events and eARC changes of each
  playback.
- `/var/log/messages`: `NL_SOUND` lines with the audio service's input codec and eARC output codec.
- `/tmp/var/log/legacy-log`: the kernel's audio logs (`lgao`, `alsasndout`, `aud_kaimc`).
- `/proc/aaudio/dot_module_connection` and `/proc/aaudio/instances/`: the DSP's module graph and
  sample rate converters. Do not read the graph in a loop during a start or a change of track or
  setting: it can deadlock the audio driver (FINDINGS.md).
- Read ALSA controls one at a time (`amixer -c 0 cget name=...`) and write none: see FINDINGS.md.
