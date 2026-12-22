# webos-earc-passthrough

Dolby TrueHD (including Atmos) and DTS (DTS core, DTS-ES, DTS-HD HRA, DTS-HD MA, DTS:X, DTS
Express) for apps on **rooted LG webOS TVs**, such as Jellyfin through Litefin. The TV cannot play
these audio formats itself: without this plugin such tracks stay silent or the server has to
transcode them. It replaces [webos-lghd](https://github.com/File48/webos-lghd), which only decodes.

**Status**: Tested on an LG OLED65G6PSA (webOS 26, firmware 43.21.98) with an LG S80TR soundbar on
eARC. The prebuilt release is for that firmware; on another TV, build it for yours.
Limits and open problems: [KNOWN_ISSUES.md](KNOWN_ISSUES.md).

## How it plays

- With an eARC soundbar or receiver that takes the format, and the TV set to pass audio through
  (see "Set up"), the original bitstream goes to it: it shows Dolby Atmos, DTS:X or DTS and decodes
  the sound itself.
- With any other sound setting the TV decodes them as it decodes its own Dolby formats: the TV
  speakers and WOW Orchestra play them; with the digital output Auto the soundbar gets Dolby MAT
  (shown as Dolby Atmos for a TrueHD Atmos track, else Dolby Audio, also for DTS); with PCM, stereo.
  A receiver that does not take the format gets 5.1 PCM.
- Playback controls, A/V sync, pause, seek and changes of audio track work as usual. A change of
  the sound settings during a playback takes effect at once, both ways.
- The soundbar takes a moment to lock on the format: on the tested one, one to three seconds at
  the start and about a second after a pause or seek.
- Formats: TrueHD and DTS in MKV, MP4/MOV, TS and Blu-ray M2TS (also the disc's secondary audio
  tracks, such as commentaries), and in HLS and DASH streams; DTS also in AVI, VOB/MPG, WAV (DTS CDs
  too), ASF and bare `.dts` files. Which DTS is always decoded and what is not supported:
  KNOWN_ISSUES.md, "Limits of the TV".

## Install

[INSTALL.md](INSTALL.md) covers what the TV needs, the prebuilt release, building for your TV,
updating and uninstalling. A coding agent can follow it for you.

## Set up

On the TV, in the sound settings:

- **Sound Out**: the eARC soundbar or receiver only (not together with the TV speakers).
- **Digital Sound Output**: **Pass Through**. This is LG's default after every boot, and the TV's
  own Dolby formats (Dolby Digital, Dolby Digital Plus) pass through with it as well. With Auto the
  TV decodes and converts to Dolby MAT itself, TrueHD and DTS included.
- **eARC Support**: on.

In the app, let TrueHD and DTS play directly. In Litefin, set TrueHD and DTS to enabled.

## Settings

`/media/developer/earcpass/earcpass.conf`, read at the start of each playback and kept when you
upgrade:

- `EARCPASS_PASSTHROUGH=0`: always decode, whatever the sound settings.
- `EARCPASS_TV_DECODER=0`: do not use the TV's own decoder: no passthrough, the plugin decodes to
  stereo PCM itself. For a TV whose decoder the plugin cannot use (the log says so).
- `EARCPASS_SWAP_CLFE=1`: swap centre and LFE in decoded PCM, for models that mix them up (not
  needed on the tested TV).

## Troubleshooting

- The plugin logs each playback to `/tmp/earcpass.log`: the sound settings, what the receiver
  takes, the mode it chose and the TV decoder's state.
- `sh /var/lib/webosbrew/gst-overlay.sh status` shows whether the plugin is loaded and
  `sh /media/developer/earcpass/lg-plugins.sh status` whether LG's components are replaced. If
  not and the app plays TrueHD or DTS directly, there is no sound: let the app transcode these
  tracks again (in Litefin, set TrueHD and DTS back to off).
- If the TV stops playing anything at all, LG's own formats and apps included (the app reports a
  format error at once), its media service is stuck after a crash: restart the TV.
- What to include when you report a problem: INSTALL.md, step 8.

## Documentation

| File | What is in it |
|---|---|
| [README.md](README.md) | what the plugin does, setting the TV up, settings, troubleshooting |
| [INSTALL.md](INSTALL.md) | checking the TV, installing, building for your TV, updating, uninstalling |
| [KNOWN_ISSUES.md](KNOWN_ISSUES.md) | every known limit, defect, unverified case and testing gap |
| [DEVELOPMENT.md](DEVELOPMENT.md) | how the plugin works, the code layout, making a release |
| [TESTING.md](TESTING.md) | testing on a TV, the test suite and samples, diagnostics on the TV |
| [FINDINGS.md](FINDINGS.md) | what LG's platform does, as measured, and what did not work |
| [AGENTS.md](AGENTS.md) | rules for coding agents, and where new content goes |

## License

`earcpass` is GPL-2.0-or-later; it contains FFmpeg (LGPL-2.1-or-later) and parts derived from
webos-lghd and webos-dovi-l5fix (both LGPL-2.1-or-later). The copies of LG's components are LG's
GStreamer plugins and library from LG's published webOS 26 source, patched: LGPL-2.1-or-later. See
THIRD_PARTY_NOTICES.txt in the release.
