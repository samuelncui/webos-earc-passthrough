# webos-earc-passthrough

Dolby TrueHD (including Atmos) and DTS (DTS core, DTS-HD MA, DTS:X) for apps on **rooted LG webOS
TVs**, such as Jellyfin through Litefin. The TV cannot play these audio formats itself: without
this plugin such tracks stay silent or the server has to transcode them.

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
  Update). The release replaces four of LG's own plugins with copies built from LG's source for this
  firmware; after a firmware update they would replace newer versions of themselves.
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
`earcpass` for the audio itself, and copies of LG's own demuxer plugins for MP4, TS/M2TS, AVI and
VOB/MPG, built from LG's source with the TrueHD and DTS tracks handed over (LG's own versions drop
them). The copies are mounted over LG's files; nothing on the system partitions is changed, and
uninstalling brings LG's back. If you use webos-lghd, remove it first: this plugin takes its place.
New playbacks use it right away.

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
  Dolby Audio does the same, Dolby Atmos and DTS bitstreams do not. On an LG soundbar this is most
  likely its AI Sound Pro mode, which adapts to the content; a fixed sound mode may avoid it (not
  verified).
- Supported files: TrueHD and DTS in MKV, MP4/MOV, TS and Blu-ray M2TS; DTS in AVI and VOB/MPG.
- Not supported: DTS-UHD (DTS:X Profile 2, used by some streaming releases), DTS Express, and
  streams the server converts to HLS with these codecs.

## Settings

`/media/developer/earcpass/earcpass.conf` (kept when you upgrade):

- `EARCPASS_PASSTHROUGH=0`: always decode to PCM, whatever the sound settings.
- `EARCPASS_SWAP_CLFE=1`: swap centre and LFE in decoded PCM, for models that mix them up (not
  needed on the G6).

## Troubleshooting

- The plugin logs each playback to `/tmp/earcpass.log`: the mode it chose and the eARC state.
- `sh /var/lib/webosbrew/gst-overlay.sh status` shows whether the plugin is loaded and
  `sh /media/developer/earcpass/lg-demuxers.sh status` whether LG's demuxers are replaced. If not and
  the app plays TrueHD or DTS directly, there is no sound: let the app transcode these tracks again
  (in Litefin, set TrueHD and DTS back to off).

## Uninstall

```sh
ssh root@TV sh /tmp/webos-earc-passthrough-0.1.0-armv7/uninstall.sh
```

## License

`earcpass` is GPL-2.0-or-later; it contains FFmpeg (LGPL-2.1-or-later) and parts derived from
webos-lghd and webos-dovi-l5fix (both LGPL-2.1-or-later). The demuxer plugins in `lg/` are LG's
GStreamer plugins from LG's published webOS 26 source, patched: LGPL-2.1-or-later. See
THIRD_PARTY_NOTICES.txt in the release.
