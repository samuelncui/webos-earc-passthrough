# Development

How the plugin works and why, the code layout, the development loop and making a release. Building:
[INSTALL.md](INSTALL.md#4-build-for-your-tv). Testing: [TESTING.md](TESTING.md). The platform facts
behind the design, with their measurements: [FINDINGS.md](FINDINGS.md). Open problems:
[KNOWN_ISSUES.md](KNOWN_ISSUES.md).

## How it works

LG's app playback (`playbin3` in `starfish-media-pipeline`: LG's demuxer, an audio decoder, LG's
audio sink) has no decoder for TrueHD or DTS (FINDINGS.md, "LG's media pipeline and its
demuxers"). The element `earcpass`
(`src/gstearcpass.c`) is registered with rank PRIMARY + 20 for `audio/x-true-hd`, `audio/x-dts`,
`audio/x-dtsh`, `audio/x-dtsl`, `audio/x-dtse` (MP4's DTS Express), Matroska's `A_TRUEHD`/`A_DTS`
and MP4's `audio/x-gst-fourcc-mlpa` (TrueHD), so decodebin3 plugs it in as that decoder (DVD DTS
reaches it through `dcaparse` as `audio/x-dts`). It is installed through a GStreamer registry
overlay (`tv/gst-overlay.sh`, shared with webos-dovi-l5fix): LG's
pipelines read only their registry file, so the overlay builds a copy that also lists the extra
plugin directories, checks that no stock element was lost and bind-mounts it over LG's file; a boot
hook applies it again at every boot.

### LG's GStreamer components

LG builds its GStreamer without DTS, and its demuxers drop TrueHD and DTS outside MKV (FINDINGS.md,
"LG's media pipeline and its demuxers"). The DTS code is still in LG's published source, mostly as
upstream GStreamer has it, behind LG's `DTS_SUPPORT` switch. `scripts/build-lg-plugins.sh` builds
copies of the components concerned from LG's source for the TV (the release it uses is set at the
top of the script) with the switch on, so the DTS support is LG's and upstream's code rather than
new code:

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
TrueHD in HLS with fMP4 segments (FINDINGS.md, "Crashes and hangs").

Each is built with the switches the TV's own binary shows (its switch-only messages are all in it):
IAMF and zlib in qtdemux (Dolby Vision, push-mode trick play and the DASH secure path are set in
LG's headers, as push-mode trick play in avidemux), the "commercial" properties (`streaming-mode`,
`set-duration`, which LG's player sets) in tsdemux, GIO in the typefinders, OpenSSL (HLS
decryption) and libxml2 in adaptive-ng; WMV and WMA stay off in the RIFF library, and
adaptive-ng's "commercial" switch off, as on the TV. The library's exports are checked against
LG's. Patches remain only where the switch is not enough, and for the crash:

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
  never ran (an upstream bug, FINDINGS.md, "Upstream GStreamer bugs"); only an `audio/x-dts`
  result is taken.
- adaptive-ng, HLS with fMP4 segments: a box at the segment's start that is not complete in the
  data downloaded so far waits for more data (`NEED_MORE_DATA`, which the caller already handles)
  instead of being parsed through an unset byte reader (`moov`, `moof`) or misread from its
  middle (a box it skips): an upstream bug, FINDINGS.md, "Upstream GStreamer bugs".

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

The copies are built for one firmware. `lg/stock.sha256` holds the SHA-256 of each of LG's files
they replace, as the TV they are built for has them (`scripts/fetch-stock.sh`); `lg-plugins.sh
verify` compares the TV's files with it, reading them under any bind mount in a private mount
namespace, so it works with the copies bound. `install.sh` installs nothing and `bind`, at every
boot, binds nothing unless every file matches: the copies come from one source tree, and a part of
them next to LG's files of another firmware is a combination nobody has built or tested. What it
leaves open: KNOWN_ISSUES.md, "Compatibility".

### Mode

The mode follows the TV's sound settings, as the TV does for its own formats: sound to the external
device only, digital output Pass Through and eARC on select the bitstream mode; anything else
decodes (with Auto the TV re-encodes to Dolby MAT, with WOW Orchestra it mixes). The element reads
the settings when it goes to READY and then follows them through a settings service subscription;
a change takes effect at the next buffer, both ways. With the input caps it also asks the TV which
formats the receiver takes (arccontroller `getARCState`, as Kodi does; FINDINGS.md, "Codec reports
and the eARC output"): TrueHD needs "TrueHD" in the TV's list, DTS also needs DTS-HD or DTS:X in the
receiver's own list. DTS the link cannot carry (what FFmpeg's packer refuses: FINDINGS.md, "LG's
media pipeline and its demuxers") is decoded for the rest of the playback: the element decodes once
the packer has refused the first 4 frames (a DTS stream it takes begins with at most one stray
extension frame).

A change of audio track follows the same rule. Between TrueHD and DTS decodebin3 keeps the element
and sends new caps; a track LG decodes (AC-3, E-AC3, ...) replaces it, and an element that comes
in after another decoder starts in the mode the settings ask for, as at the start (FINDINGS.md,
"LG's media pipeline and its demuxers"). For a new input while decoding, the element gives LG's
sink the stream start the sink already has, so the sink does not restart its renderer for it (a
restart left the sound silent, S13); an element that comes in after another decoder passes the new
stream id on, since there the sink needs that restart (S12).

### Keeping LG's pipeline alive

A crash of LG's pipeline can leave the TV playing nothing until a reboot (FINDINGS.md, "Crashes and
hangs"), so two rules hold throughout:

- LG's sink gets caps only with a buffer after them: the decoder's caps with its first PCM, FFmpeg's
  with its first decoded frame (at its real rate). Two caps events before any data crashed the
  sink.
- The `luna-send` processes the element starts (settings subscription, settings and receiver
  queries) die with the pipeline process (`PR_SET_PDEATHSIG`, set in the child by
  `die_with_parent`; the thread that starts each one lives as long as it does) and inherit none of
  its descriptors (GLib's spawn closes them).

### Through the TV's decoder

LG's own Dolby formats reach the DSP through a decoder of the kernel's (`/dev/lg/adec0`), which LG's
`ac3_audiodec` fronts; the kernel routes eARC by the codec that decoder reports, and gives it a
real pass-through route. The DSP has a MAT decoder, and `src/lgkdec.c` fronts it the way
`ac3_audiodec` fronts the E-AC3 one (LG's module IPC library: an `appsrc` and two `appsink`s
connected to the decoder in the DSP graph; FINDINGS.md, "The sink, the DSP and the TV's
decoder"). The decoder is the one of the sink's slot (the sink's `index`; the other slot if it is
taken).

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
6. **eARC mode.** The audio service sets the eARC output by the codec LG's pipeline reports, which
   would be PCM for TrueHD and DTS (FINDINGS.md, "Codec reports and the eARC output"). When it sets
   its mode the element posts an application message `media-info` with its input's stream id,
   `type=0` and `mime-type=audio/x-truehd`; the pipeline then reports `truehd`, also when it
   reconnects its audio at a resume, and eARC follows the settings as for LG's own Dolby formats:
   `2,6,0,0,0` (TrueHD, unmixed) under Pass Through, `2,7,0,0,1` (MAT re-encoded from the mixed
   PCM) under Auto, stereo PCM under PCM. Decoding while the TV passes through (the receiver does
   not take the format, `EARCPASS_PASSTHROUGH=0`, DTS the link cannot carry) reports 6-channel
   `audio/x-pcm` instead, which eARC takes as 6-channel PCM (`2,1,6,0,0`); a `truehd` report
   without a pass-through stream would be silent. The message must carry no `codec-name`,
   `immersive`, `dual-mono` or `out-channels` field (those send it down another path, where only
   DTS names count).
7. **The sink.** The element leaves the sink's `pcm-multi-ch` off, as LG's decoders have it:
   turned on while the sink rendered another decoder's stream, the sink hung (FINDINGS.md). The
   element has no other part in the sink's settings.

### Without the TV's decoder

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
| `src/lgkdec.c`, `src/lgkdec.h` | a front end to the TV's own audio decoder (`/dev/lg/adec0`, LG's module IPC library) |
| `src/matsilence.h` | a MAT frame of TrueHD silence for the decoder while DTS plays (made by `scripts/mat-silence.sh`) |
| `scripts/` | the build steps run in the container (`ffmpeg.sh`, `cross-build.sh`, `build-lg-plugins.sh`: fetches LG's source, patches, builds and checks the copies of LG's components), `fetch-sysroot.sh`, `fetch-stock.sh`, `package.sh`, `tv-dev.sh` |
| `tv/` | what goes on the TV: installer, uninstaller, default settings, `lg-plugins.sh` and its boot hook, the registry overlay and its boot hook |
| `tests/` | the test player app and the test scripts ([TESTING.md](TESTING.md)) |
| `cross/` | `glibconfig.h` for the 32-bit ARM target |
| `Containerfile` | the build container |

The cross builds link against the TV's own libraries with `--no-undefined`, so a symbol the TV
lacks fails at build time. Target: 32-bit ARM, soft-float ABI, glibc ≥ 2.38 as built here (from the
container's headers). `earcpass` needs GLib ≥ 2.56 and GStreamer ≥ 1.18; the copies of LG's
components need LG's GStreamer 1.24.10 libraries (they call LG's additions such as
`gst_element_get_smart_properties`). Each build prints the newest glibc symbol it uses.

## Development loop

Build (INSTALL.md, step 4), then `scripts/tv-dev.sh install TV_HOST` puts the fresh builds on a TV
that already has the registry overlay (earcpass into it, the copies of LG's components bound over
LG's) and stops idle pre-started pipelines, so the next playback loads them; `scripts/tv-dev.sh
remove TV_HOST` takes them off again. Test as in TESTING.md.

## Making a release

1. Set `VERSION`.
2. Build all steps (INSTALL.md, step 4) against the TV the release is for, `fetch-stock.sh`
   included: the release then installs only on that firmware. The copies of LG's components come
   out byte for byte the same from the same source (FINDINGS.md, "LG's media pipeline and its
   demuxers"), so a rebuild gives the files that were tested.
3. Install the package on that TV and run the suite (TESTING.md); record new problems in
   KNOWN_ISSUES.md.
4. Tag `vVERSION` and publish a GitHub release with `build/dist/webos-earc-passthrough-VERSION-armv7.tar.gz`
   and its `.sha256`. The release notes name the model, firmware and SDK version it was built and
   tested on (`env.json` of the suite run) and link KNOWN_ISSUES.md. Update the version in
   INSTALL.md's download commands (step 3) and the firmware the release is for (step 2).

`scripts/package.sh` puts the plugin, the copies, the TV scripts, README.md, INSTALL.md,
KNOWN_ISSUES.md, LICENSE and a generated THIRD_PARTY_NOTICES.txt (the licences and sources of
FFmpeg, LG's components and the derived parts) into the tarball.
