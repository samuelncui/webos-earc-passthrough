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
decodes (with Auto the TV re-encodes to Dolby MAT and has no unmixed bitstream mode, with WOW
Orchestra it mixes). The element reads the settings when it goes to READY and then follows them
through a settings service subscription: a change away from passthrough switches to decoding at
the next buffer (new caps, decoder); a change to passthrough waits for the next playback, because
in the middle of one the link does not reach the receiver (FINDINGS.md). With the input caps it
also asks the TV which formats the receiver takes (arccontroller `getARCState`, as Kodi does):
TrueHD needs "TrueHD" in the TV's list (`earcCapability`), DTS also needs DTS-HD or DTS:X in the
receiver's own list (`advancedEarcCapability`). Bitstream mode falls back to decoding for the rest
of the playback if eARC has not taken it within 4 s of playback (counted in link data sent, so the
wait for the playback to start does not count), and at once for DTS the link cannot carry:
DTS-HD type IV bursts take DTS with its core, 16-bit big-endian, at 48 kHz or a multiple, so not
DTS Express (a DTS-HD substream without a core), 14-bit or little-endian DTS (DTS CDs) or DTS at
44.1 kHz. The element decodes once FFmpeg's packer has refused the first 4 frames (a DTS stream it
takes begins with at most one stray extension frame).

A change of audio track follows the same rule. Between TrueHD and DTS decodebin3 keeps the element
and sends new caps: a bitstream goes on with the new track. A track LG decodes (AC-3, E-AC3, ...)
replaces the element, which then puts the sink's `pcm-multi-ch` back as it found it, because LG's
own passthrough needs it off. An element that comes in after another decoder has fed the sink is
in the middle of a playback and decodes.

### Keeping LG's pipeline alive

A crash of LG's pipeline can leave the TV playing nothing until a reboot (FINDINGS.md, "Crashes,
and the TV stuck after them"), so two rules hold throughout:

- LG's sink gets caps only with the first buffer of a mode: the link's caps with the first packed
  frame, the decoding caps with the first decoded frame (at its real rate). The sink reopens its
  renderer for each caps event and crashes on a second one before any data.
- The `luna-send` processes the element starts (settings subscription, settings and receiver
  queries) die with the pipeline process (`PR_SET_PDEATHSIG`, set in the child by
  `die_with_parent`; the thread that starts each one lives as long as it does) and inherit none of
  its descriptors (GLib's spawn closes them).

### Bitstream mode

1. **Framing.** LG's MKV and MP4 demuxers deliver one TrueHD access unit, or one DTS frame with its
   extension, per buffer; such buffers go to the packer as they are. From the first buffer that is
   not one frame until the next flush, FFmpeg's parsers split and join them: Blu-ray M2TS carries a
   DTS core frame and its extension in separate packets, and a packet could hold several TrueHD
   access units.
2. **Packing.** FFmpeg's spdif muxer (big-endian, like Kodi) packs the frames into IEC 61937
   bursts: MAT for TrueHD, DTS-HD type IV at 768 kHz for DTS, both on an 8-channel 192 kHz link.
   DTS uses the same link because the TV will not mark eARC as DTS; the receiver recognises DTS by
   its burst headers. Buffers are timestamped from the first packed frame and the link's byte
   rate.
3. **Into LG's sink.** The link goes downstream as 8-channel 16-bit PCM at 192 kHz with Kodi's caps
   (`es=true, codec-str=mat, clock-x4=true, data-*`). With the first buffer after its caps the sink
   announces its inputs to its renderer; with `pcm-multi-ch` off it also announces the bypass input
   for these caps, so a probe on the sink's pad turns `pcm-multi-ch` off for that buffer and on again
   after it (Kodi's sequence; without it the bitstream never reaches the receiver). The sink can set
   its inputs up again after a flush, with the first buffer it then renders, so the sequence starts
   over after each flush, and the bypass converter is looked for again: a player resuming at its
   last position seeks while the sink holds its first buffer, paused, and the next buffer had
   turned `pcm-multi-ch` on before the sink announced anything (the bitstream played as PCM noise;
   FINDINGS.md). The sink feeds
   the link to the renderer's bypass input; in the DSP that runs through a sample rate converter
   and lip sync to the bypass module, which feeds eARC while eARC is in its TrueHD mode.
4. **eARC mode.** LG's pipeline reports the codec to the audio service, which sets the eARC
   output by it, as the track's mime type without `audio/x-`: `true-hd` for TrueHD and `unknown`
   for DTS in MKV, both taken for PCM. When it sets its mode the element posts an application
   message `media-info` with its input's stream id, `type=0` and `mime-type=audio/x-truehd`; the
   pipeline (libpf) then takes that mime type for the track and reports `truehd`, for which eARC
   goes to `2,6,0,0,0` (TrueHD, unmixed), and reports the same when it reconnects its audio at a
   resume. The DTS link goes as MAT too. The message must carry no `codec-name`, `immersive`,
   `dual-mono` or `out-channels` field (those send it down another path, where only DTS names
   count). The streaming thread reads `Sndout EARC Outputtype` as each link buffer goes out, to
   fall back to decoding if eARC never gets there; LG offers no event for the eARC mode.
5. **Converter.** The sample rate converter on the bypass path has to pass the link through
   untouched: 192 kHz, 8 channels, 16 bit in and out (`PCMCVT_SET_ALLFMT` over
   `/dev/lg/audio_uimc`). The sink creates its renderer's inputs, each with a converter, with the
   first buffer after its caps; the probe then sets the newest converter created since the caps
   (Kodi's choice). It must be set before data runs through it: set only once eARC has switched,
   the receiver gets the link with its extension layers broken (Dolby Audio instead of Atmos, DTS
   instead of DTS:X). Each switch into TrueHD mode reroutes the output and resets the converter, so
   after each such switch it is set again, found in the DSP's module graph
   (`/proc/aaudio/dot_module_connection`: the `srcbin` from which the graph leads to the `bypass`
   module).
6. **No noise.** The probe on the sink's pad lets a buffer through only while eARC is in TrueHD
   mode and the converter is set since its last switch, and silences it otherwise; it sets the
   converter itself. This is judged as each buffer reaches the sink, not in the element's thread:
   a queue of about a second lies between them, and a judgement there came too early for the
   buffers playing at the moment eARC left its mode. After a change of input in bitstream mode it
   also silences the old input's link still queued, until the new input's caps reach the sink:
   otherwise, once eARC was back in its mode after LG's own report, the receiver played a quarter
   second of the old track (heard as a burst on a change from TrueHD to DTS). If eARC is in TrueHD
   mode but no bypass path shows after a second of link at the sink (the sink had not set up its
   bypass input, seen once in about fifty starts), the element sends the caps again, at most twice
   in a row; the sink then sets up its inputs anew (a test build that hid the path until then
   recovered every time, about 2 s later). Nothing
   in the TV shows whether the sink really feeds the bypass input: the kernel's routing
   (`/proc/lgtv-driver/audio/sndout`) and the module graph look the same when it does not
   (FINDINGS.md); only the sound tells.

### Decoding mode

Derived from webos-lghd: FFmpeg decodes TrueHD and DTS to the stream's own 5.1 presentation where
it has one (TrueHD's 6-channel substream, the DTS core without its 6.1/7.1 extension, the first
channel set of DTS-HD MA; a 6.1 back centre is then in the surrounds rather than dropped) and
writes 8 x S32LE in the slot order LG's DSP takes (FL FR FC LFE RL RR, then zeros; 7.1 side
channels of a stream without one fold into the rears at -3 dB). The sink gets `pcm-multi-ch`
before it opens. The `media-info` message gives `mime-type=audio/x-pcm` with 6 channels, for which
LG's pipeline reports 6-channel `pcm` (for `true-hd` the audio service picks stereo). With the
digital output set to PCM the TV sends stereo PCM over eARC (`2,1,0,0,1`) whatever is reported.

## Layout

| Path | |
|---|---|
| `src/gstearcpass.c` | the element |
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
  (`TVPLAY_REAPPLY=1` does). One SSH connection serves a run, the sample stays on the TV for the
  next run, and the soundbar watch and the recording stop with the player: a run takes the
  playback and about 10 s.
- It prints the eARC output type during and after playback, the audio service's codec reports
  (`NL_SOUND` lines from the system log) and the plugin log.
- `SOUNDBAR=host` reads the input format an LG network soundbar reports (`tests/soundbar.py`, LG's
  local control protocol on TCP 9741): the check that the bitstream arrived, which the eARC output
  type alone does not give (it says what the TV sent); it does not tell whether the sound is
  right. `SOUNDBAR_VOL=n` sets its volume first, if it differs, and leaves it.
- `MIC_REC=out.wav` records the room with a microphone next to the speakers (`MIC`, default
  `plughw:0,0`); `tests/mic.py` then matches every 3 s of it against each audio track of the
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

- `/tmp/earcpass.log`: mode, caps, `media-info`, converter and eARC changes of each playback.
- `/var/log/messages`: `NL_SOUND` lines with the audio service's input codec and eARC output codec.
- `/tmp/var/log/legacy-log`: the kernel's audio logs (`lgao`, `alsasndout`, `aud_kaimc`).
- `/proc/aaudio/dot_module_connection` and `/proc/aaudio/instances/`: the DSP's module graph and
  sample rate converters.
- Read ALSA controls one at a time (`amixer -c 0 cget name=...`) and write none: see FINDINGS.md.
