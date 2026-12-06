# webos-earc-passthrough

A GStreamer plugin for **rooted LG webOS TVs** that handles **Dolby TrueHD and DTS** (core, DTS-HD
HRA/MA, DTS:X) in the TV's own media pipeline, which has no decoder for them. Apps that play
through that pipeline (Jellyfin clients such as Litefin, LG's media player) get sound for these
tracks instead of silence or a server-side transcode.

The element `earcpass` is plugged in as the audio decoder for TrueHD and DTS. Like the TV does
for its own formats, it picks the mode from the TV's sound settings when a playback starts:

- **Passthrough** when the TV would pass a bitstream through: sound to the external device only,
  digital output **Pass Through**, eARC on. The untouched bitstream reaches the eARC receiver as
  IEC 61937, sent the way Kodi's webOS passthrough
  ([xbmc/xbmc#30556](https://github.com/xbmc/xbmc/pull/30556)) does, but through the playback's
  own audio sink: the TV keeps its clock, A/V sync and controls. DTS rides on the TrueHD link,
  because the TV will not mark eARC as DTS; the receiver recognises it by its burst headers.
- **Decoding to multichannel PCM** otherwise (WOW Orchestra, TV speakers, digital output Auto or
  PCM; with Auto the TV re-encodes Dolby input to Dolby MAT itself and offers no unmixed bitstream
  mode): FFmpeg decodes TrueHD (its lossless 5.1 presentation) and DTS (incl. DTS-HD MA) to
  8-channel PCM for LG's sink, and eARC carries multichannel LPCM. This replaces
  [webos-lghd](https://github.com/File48/webos-lghd), which it is derived from.

How it works and what did not: [FINDINGS.md](FINDINGS.md).

## Status

| | |
|---|---|
| Tested | LG OLED65G6PSA, webOS 26 (11.2.0), firmware 43.21.98, Homebrew Channel root; soundbar LG S80TR on eARC |
| Passthrough | In an app (HTML5 video, as Jellyfin web clients play MKV): the S80TR reports receiving Dolby Atmos for TrueHD Atmos, DTS:X for DTS:X, DTS Audio for DTS-HD MA and DTS core, within one to three seconds; pause, resume and seek keep it |
| Decoding | In an app with digital output Auto: eARC carries 6-channel LPCM, the S80TR reports PCM, TrueHD and DTS-HD MA heard; earlier also with WOW Orchestra |
| How | `tests/tv-play.sh`: the format the soundbar receives as it reports it over LG's network protocol (`tests/soundbar.py`), the eARC output type, and a microphone recording matched against the clip |
| Not covered | DTS-UHD (DTS:X Profile 2); TrueHD in MP4 (LG's qtdemux gives `audio/x-gst-fourcc-mlpa`); streams the server remuxes to HLS |
| Requires | root; 32-bit ARM userland (soft-float ABI); glibc ≥ 2.34, GLib ≥ 2.56, GStreamer ≥ 1.18 |

Other models and firmware are untested. The cross build links against the TV's own libraries, so
build against yours.

## Install

You need a rooted TV with Homebrew Channel and root SSH. Copy the release directory to the TV and
run the installer as root:

```sh
tar xzf webos-earc-passthrough-0.1.0-armv7.tar.gz
scp -r webos-earc-passthrough-0.1.0-armv7 root@TV:/tmp/
ssh root@TV sh /tmp/webos-earc-passthrough-0.1.0-armv7/install.sh
```

It puts the plugin in `/media/developer/earcpass/plugins` and adds that directory to a GStreamer
registry overlay shared with [webos-dovi-l5fix](https://github.com/samuelncui/webos-dovi-l5fix):
LG's pipelines read only their registry file, so the overlay builds a copy that also lists the
extra plugins, checks that no stock element was lost and bind-mounts it over LG's file. A boot hook
(`/var/lib/webosbrew/init.d/30-gst-overlay`) does this again at every boot. Nothing on the system
partitions is changed. Remove webos-lghd from the overlay first if you use it: `earcpass` has the
higher rank and replaces it.

Settings are in `/media/developer/earcpass/earcpass.conf` (see the comments there; an existing file
is kept on upgrade), the log is `/tmp/earcpass.log`. `sh uninstall.sh` from the release directory
removes everything.

For passthrough set the TV's sound output to the eARC device and the digital sound output to Pass
Through, and keep it there: LG resets it to Pass Through at every boot anyway, and the TV's own
Dolby formats (AC3, E-AC3) also pass through with it. With Auto the plugin decodes, because the TV
then re-encodes to Dolby MAT itself. In the app, let TrueHD and DTS play directly: in Litefin set TrueHD and DTS to enabled.

## Build

```sh
podman build -t webos-earc-passthrough-build .
alias run='podman run --rm --network host -v "$PWD":/src:Z -w /src webos-earc-passthrough-build'
scripts/fetch-sysroot.sh root@TV      # the TV's libraries, for linking only
run scripts/ffmpeg.sh                 # minimal static FFmpeg: build/armv7/ffmpeg
run scripts/cross-build.sh            # build/armv7/libgstearcpass.so
run scripts/package.sh                # build/dist/webos-earc-passthrough-VERSION-armv7.tar.gz
```

## Development

- `scripts/tv-dev.sh install|remove TV` puts a fresh build on a TV that already has the overlay.
- `tests/tv-play.sh SAMPLE.mkv [SECONDS]` plays a file in a test player app (`tests/player`, an
  HTML5 video element driven by launch parameters; installed and controlled by `tests/tv-app.py`,
  which serves the file from the TV over HTTP) with given sound settings and the screen off, and
  prints the eARC state, the audio service's codec reports and the plugin log. With
  `SOUNDBAR=host` it reports the format an LG network soundbar receives (`tests/soundbar.py`, LG's
  local control protocol on TCP 9741), with `MIC_LEVEL=...` it checks with a microphone that the
  clip was heard, with `TVPLAY_STEPS` it pauses and seeks.

## License

GPL-2.0-or-later. The binary links FFmpeg (LGPL-2.1-or-later) statically; the decoding part is
derived from webos-lghd and the overlay scripts from webos-dovi-l5fix (both LGPL-2.1-or-later).
See THIRD_PARTY_NOTICES.txt in the release.
