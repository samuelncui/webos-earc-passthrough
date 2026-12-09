# webos-earc-passthrough

Dolby TrueHD (including Atmos) and DTS (DTS core, DTS-ES, DTS-HD HRA, DTS-HD MA, DTS:X, DTS
Express) for apps on **rooted LG webOS TVs**, such as Jellyfin through Litefin. The TV cannot play
these audio formats itself: without this plugin such tracks stay silent or the server has to
transcode them.

- With an eARC soundbar or receiver and the TV set to pass audio through, the original bitstream
  goes to it: it shows Dolby Atmos, DTS:X or DTS and decodes the sound itself.
- With any other sound setting (TV speakers, WOW Orchestra, digital output Auto or PCM), or a
  receiver that does not take the format, the TV plays these tracks as multichannel PCM (5.1).
  Atmos heights and DTS:X objects are lost then.

Playback controls, A/V sync, pause and seek work as usual. The plugin replaces
[webos-lghd](https://github.com/File48/webos-lghd), which only decodes.

## Requirements

- A rooted LG webOS TV with Homebrew Channel and root SSH.
- Tested on an LG OLED65G6PSA (webOS 26, firmware 43.21.98) with an LG S80TR soundbar on eARC.
  Other models and firmware are untested; the release is built against this TV's system libraries
  and LG's source for it, so on another TV build it against yours ([DEVELOPMENT.md](DEVELOPMENT.md)).
- Keep the TV's firmware where it is (turn off automatic updates: General → System → Software
  Update). The release replaces eight of LG's own GStreamer plugins and one library with copies
  built from LG's source for this firmware; after a firmware update they would replace newer
  versions of themselves.
- Do not combine it with dts_restore_plus or webos-lghd: they replace or add the same parts.
- For passthrough: a soundbar or receiver on eARC that supports TrueHD and DTS (ARC cannot carry
  them).

## Install

Copy the release directory to the TV and run the installer as root:

```sh
tar xzf webos-earc-passthrough-0.1.0-armv7.tar.gz
scp -r webos-earc-passthrough-0.1.0-armv7 root@TV:/tmp/
ssh root@TV sh /tmp/webos-earc-passthrough-0.1.0-armv7/install.sh
```

It installs to `/media/developer/earcpass` and is applied again at every boot: the plugin
`earcpass` for the audio itself, and copies of the LG components that LG builds without DTS (the
demuxers for MP4, TS/M2TS, AVI, VOB/MPG and WAV, the typefinders, the audio parsers and the RIFF
library), built from LG's own source with its DTS code switched back on, plus LG's HLS/DASH
library with a crash fixed (TrueHD in HLS with fMP4 segments). The copies are mounted over LG's
files; nothing on the system partitions is changed, and uninstalling brings LG's back. If you use
webos-lghd, remove it first: this plugin takes its place. New playbacks use it right away.

## Set up

On the TV, in the sound settings:

- **Sound Out**: the eARC soundbar or receiver only (not together with the TV speakers).
- **Digital Sound Output**: **Pass Through**. This is LG's default after every boot, and the TV's
  own Dolby formats (Dolby Digital, Dolby Digital Plus) pass through with it as well. With Auto the
  TV converts Dolby audio to Dolby MAT itself, so the plugin decodes TrueHD and DTS to PCM instead.
- **eARC Support**: on.

In the app, let TrueHD and DTS play directly. In Litefin, set TrueHD and DTS to enabled.

If you change the sound settings during a playback, a change away from passthrough takes effect
at once (the plugin decodes); a change to passthrough takes effect with the next playback. The
same goes for a change of audio track: from one TrueHD or DTS track to another the bitstream goes
on, but a change to TrueHD or DTS from a track the TV plays itself (AC-3, E-AC3, AAC, ...) is
decoded until the next playback.

## What to expect

- The soundbar takes one to three seconds to show Dolby Atmos or DTS at the start, and about a
  second after a pause or seek.
- Decoded (PCM) sound can come out noticeably quieter at times, for example after a second
  change of audio track or a change from passthrough to decoding during a playback; the TV's own
  Dolby Audio does the same, Dolby Atmos and DTS bitstreams do not. The soundbar's sound mode is
  not the cause (seen with it fixed at Standard); what is, is not known.
- One sequence of audio-track changes during a playback leaves the sound silent: TrueHD from the
  start, then E-AC3, then DTS, then TrueHD again; start the playback again. The other sequences
  tested (for example TrueHD, DTS, E-AC3, TrueHD) play.
- Supported: TrueHD and DTS in MKV, MP4/MOV, TS and Blu-ray M2TS (also the disc's secondary audio
  tracks, such as commentaries), and in HLS and DASH streams; DTS also in AVI, VOB/MPG, WAV (DTS
  CDs too), ASF and bare `.dts` files.
- Always decoded to PCM, also with Pass Through: DTS Express (mostly commentaries), DTS CD WAV files
  and other DTS at 44.1 kHz. The link to the receiver carries DTS only with its core, 16-bit, at
  48 kHz or a multiple.
- Not supported: DTS-UHD (DTS:X Profile 2, used by some streaming releases); bare `.thd` files
  (GStreamer has no TrueHD parser).

## Settings

`/media/developer/earcpass/earcpass.conf` (kept when you upgrade):

- `EARCPASS_PASSTHROUGH=0`: always decode to PCM, whatever the sound settings.
- `EARCPASS_SWAP_CLFE=1`: swap centre and LFE in decoded PCM, for models that mix them up (not
  needed on the G6).

## Troubleshooting

- If the TV stops playing anything at all, LG's own formats and apps included (the app reports a
  format error at once), its media service is stuck after a crash: restart the TV.

- The plugin logs each playback to `/tmp/earcpass.log`: the mode it chose and the eARC state.
- `sh /var/lib/webosbrew/gst-overlay.sh status` shows whether the plugin is loaded and
  `sh /media/developer/earcpass/lg-plugins.sh status` whether LG's components are replaced. If
  not and the app plays TrueHD or DTS directly, there is no sound: let the app transcode these
  tracks again (in Litefin, set TrueHD and DTS back to off).

## Uninstall

Run `uninstall.sh` from the release directory (copy it to the TV again if `/tmp` was cleared by a
restart):

```sh
ssh root@TV sh /tmp/webos-earc-passthrough-0.1.0-armv7/uninstall.sh
```

## License

`earcpass` is GPL-2.0-or-later; it contains FFmpeg (LGPL-2.1-or-later) and parts derived from
webos-lghd and webos-dovi-l5fix (both LGPL-2.1-or-later). The copies in `lg/` are LG's GStreamer
plugins and library from LG's published webOS 26 source, patched: LGPL-2.1-or-later. See
THIRD_PARTY_NOTICES.txt in the release.
