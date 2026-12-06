# Development

How the plugin works, how to build it and how to test it on a TV. What LG's platform does, and the
approaches that did not work, are in [FINDINGS.md](FINDINGS.md).

## How it works

LG's app playback runs in `starfish-media-pipeline` (`playbin3`): LG's demuxer, an audio decoder,
then LG's audio sink (GstLgAudioRender), which the resource manager binds to an audio decoder port
(ADEC0/1) of the DSP. There is no decoder for TrueHD or DTS. The element `earcpass`
(`src/gstearcpass.c`) is registered with rank PRIMARY + 20 for `audio/x-true-hd`, `audio/x-dts`
and Matroska's `A_TRUEHD`/`A_DTS`, so decodebin3 plugs it in as that decoder. It is installed
through a GStreamer registry overlay (`tv/gst-overlay.sh`, shared with webos-dovi-l5fix): LG's
pipelines read only their registry file, so the overlay builds a copy that also lists the extra
plugin directories, checks that no stock element was lost and bind-mounts it over LG's file; a boot
hook applies it again at every boot.

### Mode

When the element goes to READY it reads the sound settings (settings service: `soundOutput`,
`soundOutputDigital`) and the eARC switch (ALSA `Sndout EARC OnOff`). Sound to the external device
only, digital output Pass Through and eARC on select the bitstream mode; anything else decodes.
This mirrors when the TV passes its own formats through: with Auto it re-encodes to Dolby MAT and
has no unmixed bitstream mode, with WOW Orchestra it mixes.

### Bitstream mode

1. **Framing.** LG's demuxers deliver one TrueHD access unit or DTS frame per buffer; other
   sources go through FFmpeg's parsers.
2. **Packing.** FFmpeg's spdif muxer (big-endian, like Kodi) packs the frames into IEC 61937
   bursts: MAT for TrueHD, DTS-HD type IV at 768 kHz for DTS, both on an 8-channel 192 kHz link.
   DTS uses the same link because the TV will not mark eARC as DTS; the receiver recognises DTS by
   its burst headers. Buffers are timestamped from the first packed frame and the link's byte
   rate.
3. **Into LG's sink as PCM.** The link goes downstream as 8-channel 16-bit PCM at 192 kHz with
   Kodi's caps (`es=true, codec-str=mat, clock-x4=true, data-*`), `pcm-multi-ch` on. A probe on the
   sink's pad configures, at the first buffer, the newest sample rate converter that appeared since
   a snapshot taken before the caps: 192 kHz, 8 channels, 16 bit in and out, so the DSP passes the
   link through untouched (`PCMCVT_SET_ALLFMT` over `/dev/lg/audio_uimc`).
4. **eARC mode.** LG's pipeline reports the codec as `true-hd`, which the audio service treats as
   PCM. A report thread watches `Sndout EARC Outputtype` every 0.5 s and reports `truehd` under the
   pipeline's id and ADEC resource (`setQualityAttribute`) until eARC is in its TrueHD mode
   (`2,6,0,0,0`), where the main output goes out unmixed. LG's pipeline reports again when the
   playback starts, so the thread keeps following (at least 3 s between reports). Each switch into
   TrueHD mode reroutes the output and resets the converter, so the thread configures it again.
5. **No noise.** While eARC is not in TrueHD mode the link buffers are replaced by silence.

### Decoding mode

Derived from webos-lghd: FFmpeg decodes TrueHD (its lossless 5.1 presentation) and DTS to 8 x S32LE
in the slot order LG's DSP takes (FL FR FC LFE RL RR, then zeros; 7.1 side channels fold into the
rears at -3 dB). The sink gets `pcm-multi-ch` before it opens, and the report thread reports 6-channel
`pcm`, because the audio service picks stereo for `true-hd`.

## Layout

| Path | |
|---|---|
| `src/gstearcpass.c` | the element |
| `tv/` | installer, uninstaller, default settings, the registry overlay and its boot hook |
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
run scripts/package.sh                # build/dist/webos-earc-passthrough-VERSION-armv7.tar.gz
```

The cross build links against the TV's own libraries with `--no-undefined`, so a symbol the TV
lacks fails at build time. Target: 32-bit ARM, soft-float ABI, glibc ≥ 2.34, GLib ≥ 2.56,
GStreamer ≥ 1.18.

`scripts/tv-dev.sh install|remove TV` puts a fresh build on a TV that already has the overlay and
stops idle pre-started pipelines, so the next playback loads it.

## Testing on a TV

`TV_HOST=tv tests/tv-play.sh SAMPLE.mkv [SECONDS]` plays a file the way media apps do and reports
what reached the receiver:

- `tests/player` is a minimal web app with an HTML5 video element, driven by launch parameters
  (`url`, `cmd` play/pause/stop, `seek`, `audioTrack`) and posting its state back. `tests/tv-app.py`,
  run on the TV, installs it when it changed, serves the file over HTTP from the TV (with byte
  ranges), launches it and follows `TVPLAY_STEPS` (e.g. `wait:8,pause:3,play:5,seek:20000,wait:6`).
- The script sets the sound output (`OUT`, default `external_arc`) and digital output
  (`OUT_DIGITAL`, default `passThrough`), turns the screen off, and restores the settings afterwards.
- It prints the eARC output type during and after playback, the audio service's codec reports
  (`NL_SOUND` lines from the system log) and the plugin log.
- `SOUNDBAR=host` reads the input format an LG network soundbar reports (`tests/soundbar.py`, LG's
  local control protocol on TCP 9741): the direct check that the bitstream arrived.
- `MIC_LEVEL=path/to/mic-level.py` records the room with a microphone (`MIC`, default
  `plughw:0,0`) and matches it against the clip.

Test in an app: playback through the media service without an app window has no focus, and the
TV then routes and reports audio differently.

Samples need a video track for the app to play them like a film; a black one will do:

```sh
ffmpeg -f lavfi -i color=c=black:s=1280x720:r=24 -i audio.mkv -map 0:v -map 1:a \
	-c:v libx264 -preset ultrafast -tune stillimage -pix_fmt yuv420p -c:a copy -shortest out.mkv
```

## Diagnostics on the TV

- `/tmp/earcpass.log`: mode, caps, converter, reports and eARC changes of each playback.
- `/var/log/messages`: `NL_SOUND` lines with the audio service's input codec and eARC output codec.
- `/tmp/var/log/legacy-log`: the kernel's audio logs (`lgao`, `alsasndout`, `aud_kaimc`).
- `/proc/aaudio/dot_module_connection` and `/proc/aaudio/instances/`: the DSP's module graph and
  sample rate converters.
- Read ALSA controls one at a time (`amixer -c 0 cget name=...`) and write none: see FINDINGS.md.
