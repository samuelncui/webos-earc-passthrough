# Development

How the plugin works, how to build it and how to test it on a TV. What LG's platform does, and the
approaches that did not work, are in [FINDINGS.md](FINDINGS.md).

## How it works

LG's app playback runs in `starfish-media-pipeline` (`playbin3`): LG's demuxer, an audio decoder,
then LG's audio sink (GstLgAudioRender), which the resource manager binds to an audio decoder port
(ADEC0/1) of the DSP. There is no decoder for TrueHD or DTS. The element `earcpass`
(`src/gstearcpass.c`) is registered with rank PRIMARY + 20 for `audio/x-true-hd`, `audio/x-dts`,
`audio/x-dtsh`, `audio/x-dtsl`, `audio/x-private1-dts` (VOB), Matroska's `A_TRUEHD`/`A_DTS` and
MP4's `audio/x-gst-fourcc-mlpa` (TrueHD), so decodebin3 plugs it in as that decoder. It is installed
through a GStreamer registry overlay (`tv/gst-overlay.sh`, shared with webos-dovi-l5fix): LG's
pipelines read only their registry file, so the overlay builds a copy that also lists the extra
plugin directories, checks that no stock element was lost and bind-mounts it over LG's file; a boot
hook applies it again at every boot.

### LG's demuxers

Outside MKV, LG's demuxers drop TrueHD and DTS tracks: LG builds them without DTS ("Disable DTS
audio codec ... since 25Y model" in LG's source history) and has the Blu-ray TrueHD case compiled
out. `scripts/build-demuxers.sh` builds patched copies of the four plugins from LG's published
webOS 26 source (LG Open Source Center, OLED65G6PSA, "webOS26 WO 2.0", GStreamer 1.24.10, the
version on the TV): `libgstisomp4.so` (MP4/MOV), `libgstmpegtsdemux.so` (TS, M2TS),
`libgstavi.so` and `libgstmpegpsdemux.so` (VOB/MPG). They are built with the switches the TV's own
binaries show (their switch-only messages are all in them): Dolby Vision, IAMF, zlib, push-mode
trick play and the DASH secure path in qtdemux, push-mode trick play in avidemux, the "commercial"
properties (`streaming-mode`, `set-duration`, which LG's player sets) in tsdemux; and with DTS:

- DTS on by default and no longer asked of LG's player (`dts-support` smart property, which it
  answers no since the 2025 models);
- tsdemux: the Blu-ray TrueHD substream (0x72) exposed, both substreams of Blu-ray DTS kept (core
  0x71, DTS-HD extension 0x72), and stream types 0x83/0x82 outside Blu-ray taken as TrueHD/DTS when
  the stream has no registration and the program is not ATSC (0x83 stays LPCM where LG takes it as
  such: Miracast, an LPCM descriptor).
- avidemux: the DTS WAVE format (0x2001, also as the subformat of WAVE_FORMAT_EXTENSIBLE, which
  multichannel AVI uses) mapped in the demuxer, because LG's shared riff library (not replaced)
  maps no DTS either. LG's `avibin` (gst-plugins-cool), which claims AVI files, wraps avidemux.

`earcpass` drops the 2-byte first access unit pointer that psdemux leaves at the start of each
DVD audio buffer (`audio/x-private1-dts`).

Plugin and element names stay LG's, so LG's player, which treats `qtdemux`, `tsdemux` and
`mpegpsdemux` by name, handles them as its own. `tv/lg-demuxers.sh` bind-mounts the copies over
LG's files (boot hook `20-earcpass`, before the overlay's `30-gst-overlay`, whose rebuild picks up
the changed files); `install.sh` first checks that each copy loads, and puts LG's back if the
overlay build fails. All files of these containers, streams included, go through the copies.

This rests on two conditions of the TV it is made for: its firmware is not updated (the copies are
of LG's code for 43.21.98; after an update they would replace newer versions), and
dts_restore_plus is not installed (it bind-mounts its own copies over the same files). There is no
check of LG's files against the firmware, by decision: the user keeps the firmware.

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
wait for the playback to start does not count).

A change of audio track follows the same rule. Between TrueHD and DTS decodebin3 keeps the element
and sends new caps: a bitstream goes on with the new track. A track LG decodes (AC-3, E-AC3, ...)
replaces the element, which then puts the sink's `pcm-multi-ch` back as it found it, because LG's
own passthrough needs it off. An element that comes in after another decoder has fed the sink is
in the middle of a playback and decodes.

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
   after it (Kodi's sequence; without it the bitstream never reaches the receiver). The sink feeds
   the link to the renderer's bypass input; in the DSP that runs through a sample rate converter
   and lip sync to the bypass module, which feeds eARC while eARC is in its TrueHD mode.
4. **eARC mode.** LG's pipeline reports the codec as `true-hd` when the playback starts and resumes;
   the audio service takes that for PCM. The streaming thread reads `Sndout EARC Outputtype` as each
   link buffer goes out; while it is not `2,6,0,0,0` (TrueHD, unmixed) it asks a reporter thread to
   report `truehd` under the pipeline's id and ADEC resource (`setQualityAttribute`; at least 1 s
   apart, at most 20 times per resume or seek, 3 while eARC never got there). LG offers no event
   for the eARC mode.
5. **Converter.** The sample rate converter on the bypass path has to pass the link through
   untouched: 192 kHz, 8 channels, 16 bit in and out (`PCMCVT_SET_ALLFMT` over
   `/dev/lg/audio_uimc`). The sink creates its renderer's inputs, each with a converter, with the
   first buffer after its caps; the probe then sets the newest converter created since the caps
   (Kodi's choice). It must be set before data runs through it: set only once eARC has switched,
   the receiver gets the link with its extension layers broken (Dolby Audio instead of Atmos, DTS
   instead of DTS:X). Each switch into TrueHD mode reroutes the output and resets the converter, so
   once eARC is in TrueHD mode the element sets it again, found in the DSP's module graph
   (`/proc/aaudio/dot_module_connection`: the `srcbin` from which the graph leads to the `bypass`
   module), or the one from the first buffer if the graph does not show it within 2 s.
6. **No noise.** Until eARC is in TrueHD mode and the converter is set, the link buffers are
   replaced by silence.

### Decoding mode

Derived from webos-lghd: FFmpeg decodes TrueHD (its lossless 5.1 presentation) and DTS to 8 x S32LE
in the slot order LG's DSP takes (FL FR FC LFE RL RR, then zeros; 7.1 side channels fold into the
rears at -3 dB). The sink gets `pcm-multi-ch` before it opens. Every 0.25 s of output the streaming
thread checks that eARC carries multichannel PCM and otherwise asks the reporter to report 6-channel
`pcm`, because the audio service picks stereo for `true-hd`.

## Layout

| Path | |
|---|---|
| `src/gstearcpass.c` | the element |
| `scripts/build-demuxers.sh` | the copies of LG's demuxer plugins: fetches LG's source, patches, builds and checks them |
| `tv/` | installer, uninstaller, default settings, `lg-demuxers.sh` and its boot hook, the registry overlay and its boot hook |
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
run scripts/build-demuxers.sh         # build/armv7/lg/*.so (downloads LG's source the first time)
run scripts/package.sh                # build/dist/webos-earc-passthrough-VERSION-armv7.tar.gz
```

The cross builds link against the TV's own libraries with `--no-undefined`, so a symbol the TV
lacks fails at build time. Target: 32-bit ARM, soft-float ABI, glibc ≥ 2.38 as built here (from the
container's headers). `earcpass` needs GLib ≥ 2.56 and GStreamer ≥ 1.18; the demuxer copies need
LG's GStreamer 1.24.10 libraries (they call LG's additions such as
`gst_element_get_smart_properties`). Each build prints the newest glibc symbol it uses.

`scripts/tv-dev.sh install|remove TV` puts fresh builds on a TV that already has the overlay
(earcpass into it, the demuxer copies bound over LG's) and stops idle pre-started pipelines, so the
next playback loads them.

## Testing on a TV

`TV_HOST=tv tests/tv-play.sh SAMPLE [SECONDS]` plays a file (MKV, MP4, TS or M2TS) the way media
apps do and reports what reached the receiver:

- `tests/player` is a minimal web app with an HTML5 video element, driven by launch parameters
  (`url`, `cmd` play/pause/stop, `seek`, `audioTrack`) and posting its state back. `tests/tv-app.py`,
  run on the TV, installs it when it changed, serves the file over HTTP from the TV (with byte
  ranges), launches it and follows `TVPLAY_STEPS` (e.g. `wait:8,pause:3,play:5,seek:20000,wait:6`,
  or `track:N` to change the audio track). With `TVPLAY_PAUSED=1` it only loads the file until a
  `play` step, as a player does while it buffers.
- The script sets the sound output (`OUT`, default `external_arc`) and digital output
  (`OUT_DIGITAL`, default `passThrough`), keeps the screen off during and after the playback (the
  TV is an OLED; launching the player wakes it), and restores the settings afterwards.
- It prints the eARC output type during and after playback, the audio service's codec reports
  (`NL_SOUND` lines from the system log) and the plugin log.
- `SOUNDBAR=host` reads the input format an LG network soundbar reports (`tests/soundbar.py`, LG's
  local control protocol on TCP 9741): the check that the bitstream arrived, which the eARC output
  type alone does not give (it says what the TV sent). `SOUNDBAR_VOL=n` sets its volume first.
- `MIC_REC=out.wav` records the room with a microphone next to the speakers (`MIC`, default
  `plughw:0,0`); `tests/mic.py` then matches every 3 s of it against each audio track of the
  sample (cross-correlation), which tells when which track was heard.
- It also lists the demuxer and decoder libraries the playing pipeline has loaded; `GAINS=1` also
  records the DSP's gain modules (`/proc/aaudio/instances/*/prop`) every 0.5 s.

Test in an app: playback through the media service without an app window has no focus, and the
TV then routes and reports audio differently.

`tests/suite.py --tv HOST --soundbar HOST [--mic DEVICE] [--only ID,...]` runs the whole matrix:
each TV setting (digital output Pass Through, Auto, PCM, and passthrough turned off in
`earcpass.conf`) with each codec (TrueHD Atmos, DTS core, DTS-HD MA, DTS:X), each container (MKV,
MP4, Blu-ray M2TS, 188-byte TS, AVI, VOB), and each operation (pause, resume, seek, start after a long load,
change of audio track, change of the digital output during playback) on at least one of them,
with E-AC3 as LG's own reference. It works out what each phase should give from the plugin's
rules, sets the soundbar's volume once (`--volume`, default 3) and writes
`build/suite/report-earcpass.md` and `report-demuxers.md`: per phase the plugin's mode, the
format the soundbar showed and how long it took to lock, whether the microphone heard the expected
track, and pass or fail. `--report-only` writes the reports again from the logs. Its samples (in
`build/samples`, names in `CASES`) are 30 s clips with a video track: `av-truehd-atmos.mkv`/`.mp4`/
`.ts`, `av-dts-core.mkv`, `av-dtshd-ma2.mkv`/`.ts`, `av-dtsx.mkv`, `av-eac3.mkv`,
`av-eac3-atmos.mkv`, two cuts from Blu-ray discs (`real-truehd.m2ts`, `real-dtshd.m2ts`), and two
made with `ffmpeg -c copy` from those: `av-multi.mkv` (the TrueHD, E-AC3 and DTS-HD MA tracks) and
`av-lgmulti.mkv` (E-AC3 plus the same audio encoded as AC-3).

`tests/watch.py --tv HOST --soundbar HOST [--jellyfin URL --jellyfin-token-file FILE
--jellyfin-user NAME]` follows real playbacks in any app (for example Litefin) until stopped and
puts on one timeline the soundbar's input format, the plugin log, the audio service's codec reports
and, with Jellyfin, what is playing and the pause, resume and seek events; at the end it prints a
summary per playback (formats seen, how long the soundbar took to settle after each event).

Samples need a video track for the app to play them like a film; a black one will do:

```sh
ffmpeg -f lavfi -i color=c=black:s=1280x720:r=24 -i audio.mkv -map 0:v -map 1:a \
	-c:v libx264 -preset ultrafast -tune stillimage -pix_fmt yuv420p -c:a copy -shortest out.mkv
```

M2TS samples have to be cut from a disc rip without re-muxing (`dd`, or `ffmpeg -c copy -f mpegts`
with `-mpegts_m2ts_mode 1`), because the Blu-ray stream types the demuxer needs come with the HDMV
registration of BDAV streams.

## Diagnostics on the TV

- `/tmp/earcpass.log`: mode, caps, converter, reports and eARC changes of each playback.
- `/var/log/messages`: `NL_SOUND` lines with the audio service's input codec and eARC output codec.
- `/tmp/var/log/legacy-log`: the kernel's audio logs (`lgao`, `alsasndout`, `aud_kaimc`).
- `/proc/aaudio/dot_module_connection` and `/proc/aaudio/instances/`: the DSP's module graph and
  sample rate converters.
- Read ALSA controls one at a time (`amixer -c 0 cget name=...`) and write none: see FINDINGS.md.
