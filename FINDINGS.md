# Findings (LG OLED65G6PSA, webOS 26, firmware 43.21.98)

What LG's platform does, as seen while building this plugin on one TV, and the approaches that did
not work. How the plugin uses this: [DEVELOPMENT.md](DEVELOPMENT.md).

## LG's audio path for app playback

- `starfish-media-pipeline` (one process per playback, `playbin3`): LG `matroskademux` → audio
  decoder → `abin` (`aqueue` → `audiosink`, type GstLgAudioRender). LG's `audiosink` accepts only
  `audio/x-raw`; compressed formats it supports go through LG's `lgaudiodec` elements
  (`ac3_audiodec` for AC3/E-AC3, `ac4_audiodec`, ...). There is no element for TrueHD or DTS.
- `matroskademux` gives TrueHD as `audio/x-true-hd, channels=8, rate=48000`, one access unit per
  buffer, and DTS as `audio/x-unknown, codec-id=A_DTS`, one frame per buffer. FFmpeg's spdif
  muxer needs one access unit per packet and a major sync before the first one.
- Outside MKV, LG's demuxers drop TrueHD and DTS: with DTS in MP4, AVI or VOB, or TrueHD/DTS in a
  188-byte TS, LG reports no audio track (`adec` empty) and the video plays silently; from Blu-ray
  M2TS the player picks an AC-3 track or plays no sound. The TV's `libgstisomp4`, `libgstavi`,
  `libgstmpegpsdemux` and `libgstmpegtsdemux` are built without `DTS_SUPPORT` (none of the DTS
  messages is in them), as LG's source history says: "Disable DTS audio codec ... since 25Y model".
  With it built in, a demuxer still asks LG's player for the `dts-support` smart property, which
  overrides its default. LG's tsdemux also has the Blu-ray TrueHD case compiled out ("until we have
  ability to decode this codec"), keeps only the core substream (0x71) of Blu-ray DTS, and takes
  stream types 0x82/0x83 as DTS/TrueHD only under the HDMV registration (ffmpeg writes them without
  it); 0x83 is LPCM for Miracast. MP4 TrueHD (`mlpa`) is handed over, as an unknown fourcc. AVI:
  LG's `avibin` (rank PRIMARY + 1) claims AVI and wraps avidemux, and LG's shared riff library has
  no DTS mapping either, so even a DTS-enabled avidemux gets unknown caps for the DTS format 0x2001,
  which multichannel files (ffmpeg's among them) carry as the subformat of WAVE_FORMAT_EXTENSIBLE.
  VOB: psdemux hands DTS over as `audio/x-private1-dts` with the 2-byte first access unit pointer
  of the DVD private stream header still in front of each buffer. Blu-ray secondary audio (stream
  types 0xA1 DD+ and 0xA2 DTS-HD LBR) is not mapped at all, so those tracks stay silent too.
- The rest of DTS is left out as well: the typefinder for `audio/x-dts` and `dcaparse` are not
  built. Bare `.dts` files are not recognised (the player reports a format error), and LG's WAV
  parser, which looks for DTS in files marked as PCM (DTS CDs) through that typefinder, plays them
  as PCM, i.e. noise. WAV and ASF files that mark DTS as such (format 0x2001) get no caps from LG's
  shared riff library: WAV gives a format error, ASF plays the video silently. There is no TrueHD
  typefinder or parser in GStreamer, so bare `.thd` files are not recognised either.
- HLS and DASH streams (LG's `hlsdemux2`/`dashdemux2`) hand each segment to the same demuxers as
  files: `tsdemux` for TS segments, `qtdemux` for fMP4. TrueHD and DTS in them work as in files
  once those demuxers are the copies. LG's own E-AC3 in HLS with TS segments reaches the soundbar as
  stereo PCM, with LG's stock demuxers too; with fMP4 segments, and in DASH, as Dolby Audio. The
  test player's video element plays DASH natively, but only a manifest whose segment durations are
  right (ffmpeg's `-use_timeline 1`); otherwise the pipeline stops with error 202.
- FFmpeg's IEC 61937 packer takes DTS for DTS-HD type IV bursts only with a 16-bit big-endian core
  (it reads the core's size and sample rate from it) and a repetition period that fits the burst
  sizes, i.e. 48 kHz or a multiple. DTS Express is a DTS-HD substream without a core ("stray DTS-HD
  frame"), DTS CDs are 14-bit little-endian and 44.1 kHz: all refused, so they can only be decoded.
  FFmpeg decodes all three. MP4 tags DTS Express `dtse`, which LG's qtdemux hands over as
  `audio/x-dtse`.
- LG's player (libpf) treats demuxers by name: it sets `streaming-mode` and `set-duration` on
  elements named `tsdemux*` (properties of LG's "commercial" build switch) and also knows
  `qtdemux`, `mpegpsdemux`, `matroskademux` and `dvrqtdemux`.
- LG publishes the source of each firmware release on its Open Source Center (opensource.lge.com,
  per model; the download link comes from `/download/releaseFileDownloadUrl`). For the OLED65G6PSA,
  "webOS26 WO 2.0" (2026-06-10) part 2 holds `packaging/gstreamer12410.tar.gz`, LG's GStreamer
  1.24.10: its demuxers match the TV's binaries (all switch-only messages present, including IAMF in
  qtdemux and the "commercial" TS properties), unlike the webOS 25 source
  (lgstreamer/gstreamer-webos-25), which lacks both.
- The resource manager binds the pipeline's `audiosink` to an audio decoder port (ADEC0/1,
  property `index`); the audio service connects that port to the main output when the playback
  starts.
- The audio service (audiooutputd, libumi) chooses the eARC output format from the codec name the
  pipeline reports (`setAudioInputInfo`). Compressed names include `truehd`, `mat`, `ac3`, `eac3`,
  `dts`, `dts_hd_ma`; anything else counts as PCM. LG's pipeline names the codec after the
  demuxer's caps and reports TrueHD as `true-hd`, i.e. as PCM.
- Every report is logged to `/var/log/messages` as `NL_SOUND {"input_codec":...,
  "earc_output_codec":...}`.

## eARC output and the DSP

- `Sndout EARC Outputtype` is `[?, codec, channels, 0, mixed]`; codec 1 PCM, 2 AC3, 5 E-AC3,
  6 TrueHD (MAT), 7 Dolby MAT from PCM. With digital output Pass Through, a `truehd` report
  (8 channels) under the pipeline's id and ADEC resource puts eARC in `2,6,0,0,0`; with Auto the
  same report gives `2,7,0,0,1`: the TV re-encodes the mixed PCM to Dolby MAT, as it does for its
  own Dolby formats. The kernel shows the same in `/proc/lgtv-driver/audio/sndout` (`[EARC]`
  `Codec_type`, `Mix_option`). The ALSA driver sends no control events when it changes.
- LG's sink (GstLgAudioRender) has two renderer inputs: PCM (`appsrc`) and bypass
  (`bypass_appsrc`). The DSP's module graph (`/proc/aaudio/dot_module_connection`) shows where
  they go: the PCM input through a sample rate converter, SOLA, lip sync and the mixer to the TV's
  outputs; the bypass input through a rate module, a sample rate converter, lip sync, a delay and
  the `bypass` module to eARC, when eARC is in a bitstream mode.
- 8-channel 16-bit PCM at 192 kHz with Kodi's caps (`audio/x-raw, format=S16LE, acmod=0, es=true,
  codec-str=mat, clock-x4=true, data-rate=192000, data-channels=8, data-bps=16, rate=192000,
  channels=8`) goes to the bypass input and reaches the receiver bit-exact once the converter on
  that path is set to 192 kHz, 8 channels, 16 bit in and out (`PCMCVT_SET_ALLFMT` through
  `/dev/lg/audio_uimc`). The sink announces its inputs to the renderer with the first buffer after
  its caps; with `pcm-multi-ch` on it announces only the PCM input, so it must be off for that
  buffer (and is on again after it, as in Kodi). The sink creates the inputs' converters with that
  buffer. The bypass path's converter must be set before the link runs through it: set only after
  eARC has switched, the receiver shows Dolby Audio instead of Dolby Atmos and DTS instead of
  DTS:X. Each switch of the eARC mode reroutes the output and resets the converter; the bypass
  path appears in the module graph once eARC is in TrueHD mode.
- After a flush the sink can set its inputs up again, apparently with the first buffer it renders
  after it. A player that resumes at its last position (Litefin with Jellyfin) loads the file,
  seeks while the sink holds its first buffer, paused, and then plays: the buffer after the seek
  turned `pcm-multi-ch` on again before the sink announced its inputs, and the bitstream went out
  as PCM. The soundbar showed PCM and played noise (a clatter), or the soundbar showed the right
  format and stayed silent; eARC was in TrueHD mode throughout. Reproduced with the test player
  (`TVPLAY_PAUSED=1`, `seek:15000,play:0`) for TrueHD, DTS-HD MA and DTS: every run failed, with
  the 0.1.0 code too; a load without the seek, and a seek during the playback, mostly worked. In
  one run a seek a second after the start removed the converters of the sink's inputs
  altogether. Starting the `pcm-multi-ch` sequence over after each flush fixed every case
  (2026-12-08: the microphone heard the expected track, at the level of a normal start).
- What the soundbar reports is not a check of the sound: a bitstream that reached it as PCM was
  sometimes still shown as DTS. Only the microphone check tells.
- Nor does anything in the TV tell: in a failing and a working resume, the kernel's routing
  (`/proc/lgtv-driver/audio/sndout`: eARC `Codec_type=6`, `Mix_option=0`, ARC
  `OutputCodec=Pass-Through`) and the module graph (a converter leading to `bypass`) were the same
  (2026-12-09).
- A change of track in bitstream mode (TrueHD to DTS) gave a 0.2–0.27 s burst about 0.8 s
  after it. It was the old track: the recording matched the TrueHD track at the position it had
  reached, not noise. LG's own report took eARC out of TrueHD mode for about 40 ms, and when it
  was back, the old track's link still queued in front of the sink reached the receiver, which
  locked on it again until the new input's caps arrived. Silencing the queued link until then
  removed it (2026-12-09).
- At one start in about fifty the sink set up no bypass input: no converter was created after
  the caps, and no bypass path showed while eARC was in TrueHD mode, so nothing played. Sending
  the caps again made the sink set its inputs up anew.
- About a second of queue lies between the element and the sink (`aqueue` in LG's pipeline): caps
  the element sent reached the sink 0.9–1 s later (suite cases E21, T10).
- LG's pipeline reports its codec to the audio service (`com.webos.service.audio`), which passes
  it on to `com.webos.service.audiooutput` (`setAudioInputInfo`): `"codec":"true-hd","channel":8`
  for TrueHD, i.e. the caps name without `audio/x-` and the caps' channels (`unknown` for
  Matroska's DTS, `audio/x-unknown`). The audio output service knows `truehd`, `eac3`, ... and takes
  the rest for PCM. libpf (`Pipeline::handleGstMediaInfoAudio`, from LG's webOS 26 source
  release: binaries and LG's decproxy example) takes the codec name as the track's mime type
  minus its first 8 characters, and an application message `media-info` with the stream's id,
  `type=0` and a `mime-type` field sets that mime type and makes it report again; a `codec-name`
  field counts only if it names DTS. With `mime-type=audio/x-truehd` LG's own reports became
  `truehd` about 40 ms after its first `true-hd` (DTS: `unknown`, then `truehd`), with
  `audio/x-pcm` and `channels=6` 6-channel `pcm` (2026-12-09). The element's own reports, which
  alternated with LG's and each reconfigured the output, were dropped.
- Each report reconfigures the eARC output twice within about 10 ms: a mixed state first
  (`2,7,0,0,1` for `truehd`), then the final one (`2,6,0,0,0`). A check of the output type can
  land between them; the element's old reporter took that for a wrong mode and reported again.
- LG's pipeline reports its codec when the playback starts and resumes (libav-connector sends
  its stored decode info again at each connect); outside the unmixed mode the bursts play as
  noise.
- Start latency, from starting the test player to the first 0.3 s of a 5.1 tone clip at the
  microphone (`build/probe/lat.py`): TrueHD through earcpass 2.1–2.4 s (mean 2.2 s over 16
  starts, the same with and without the element's own reports), LG's own E-AC3 passthrough of the
  same clip 1.6–2.1 s (mean 2.0 s). About 0.9 s of it passes before the element gets its caps,
  0.1–0.2 s until eARC is in TrueHD mode and the bursts reach the sink (of it 60–80 ms for the
  settings and receiver queries, `luna-send`s, one after the other), and 1.1–1.2 s until the
  soundbar plays (2026-12-09). A test build that started the queries together when the element
  was set up started in 2.14–2.16 s against LG's E-AC3 at 2.08–2.16 s in the same runs; not kept,
  as decoded starts stayed silent in some of its runs (TODO.md).
- In those 1.1–1.2 s the soundbar locks twice, in LG's E-AC3 passthrough as in ours: the kernel's
  routing switches the link (it drops), it carries PCM until the first data of the new format
  reaches the eARC output, about 0.3 s later (the DSP's first-AU event; only then does the HAL
  set the link's compressed mode, `output.c` `_cb_output_status`), the soundbar locks on that
  PCM, and the link drops again. The kernel driver is built into the kernel
  (`modules.builtin`: `lg_kdriver/core/lg1k`) with module signatures enforced, so it cannot be
  changed on the TV; routing to bitstream any earlier plays bursts as noise.
- What the receiver takes: arccontroller `getARCState` gives the TV's list (`earcCapability`, e.g.
  `AAC, PCM, DD, DD+, MAT2PCM, TrueHD`: the TV leaves DTS out) and the receiver's own SADs
  (`advancedEarcCapability`, with DTS, DTS-HD MA and DTS:X for the S80TR).
- The S80TR needs one to three seconds to lock on Dolby Atmos or DTS:X after the link switches,
  and about one second after a pause or seek.
- A change of audio track during a playback: between TrueHD and DTS, decodebin3 keeps the decoder
  and sends it new caps, and the bitstream goes on (the soundbar went from Dolby Atmos to DTS).
  A track LG decodes replaces the decoder; if `pcm-multi-ch` stays on, LG's E-AC3 passthrough
  that follows reaches the soundbar as PCM instead of Dolby Audio. A decoder that comes in after
  that is in the middle of the playback: eARC switches to TrueHD mode but the soundbar stays on
  PCM, as with a switch of the sound settings to passthrough.
- Level, measured with a microphone at a fixed soundbar volume: PCM and Dolby Audio reached the
  room 7–12 dB quieter at times, Dolby Atmos, DTS and DTS:X bitstreams never. Seen after the
  second change of audio track in a playback (also between the TV's own E-AC3 and AC-3 tracks),
  after a switch from the bitstream to PCM during a playback (5 of 7 runs) and in 2 of 10 runs of
  a DTS core clip decoded from the start. Nothing on the TV's side differed between quiet and
  normal runs: the plugin's log, the audio service's input volume (100), the sink's
  `fade-volume` (100 after its fade-in), the DSP's gain modules (unity), the decoder's output
  level. Not the soundbar's sound mode: with it fixed at Standard, decoded PCM still came 6–17
  dB quieter in some runs and louder in others (full suite runs of 2026-12-09), and a 5.1 tone
  clip decoded from the start came 6 dB quieter in one start of 18 and in all three variants of
  one round.
- Decoded PCM sometimes stays silent for the whole playback: in 2 of 28 starts of a 5.1 tone clip
  with the digital output Auto (with the test build above that starts the settings and receiver
  queries together; not yet compared without it), and in suite case S13 every time, the old
  element's included: TrueHD (bitstream at the start), E-AC3, DTS (decoded), back to TrueHD
  (decoded) is silent from that last change on. At it LG's pipeline first reports the codec it
  noted for that track at the start (`truehd`; eARC `2,7,0,0,1`), then the element's `pcm`. The DSP gets the data (its rate-sync module passes every unit), the module
  graph, every DSP module's properties and the kernel's routing are as in a normal start, but the
  eARC output never switches to the 5.1 layout: in every audible start the kernel logs
  `_cb_output_status ... ARC pcm 8 ch 7 acmod` 0.34–0.57 s after the sink's first event, in the
  silent ones it stays at `8 ch 2 acmod`. The order and spacing of the routing updates and the
  sink's first event do not tell the two apart. Reporting the codec again once the sink had its renderer did
  not help, and nothing the element can do in the sink's thread restarts the renderer while
  decoding: new caps (also with `restart=true`) and turning `pcm-multi-ch` off and on again left
  the sink without a new first event and the output in the stereo layout (2026-12-09). The sink
  restarts it at a change of track (`Restart renderer - audio track changed`).
- With the digital output PCM, the TV's stereo downmix of the 5.1 tone clip reaches the room
  about 33 dB below passthrough at the centre tone, for LG's own E-AC3 decoding as for earcpass.
- Reading the properties of a module outside the DSPs during a playback
  (`/proc/aaudio/processors/processor_40/appsink/*/prop`) blocked in the kernel
  (`aproc_lc_read`); the reader could be killed. The DSPs' modules (`processors/dsp*`) read at once.

## Dead ends

- LG's own decoders pass AC3/E-AC3 through by sending, next to the decoded PCM, IEC 61937 bursts
  flagged with buffer flag bit 21 (`0x200000`) and caps describing them (`es=true`,
  `codec-str=eac3`, `data-rate`, `data-channels`, ...); the sink feeds those to its renderer's
  bypass input (with `pcm-multi-ch` off). For E-AC3 the audio service wires that input to eARC
  (`2,5,0,0,0`, the receiver shows Dolby Audio). The same with `codec-str=mat` and a `truehd`
  report leaves the bypass input unconnected in the DSP's module graph
  (`/proc/aaudio/dot_module_connection`): the receiver gets the decoded PCM. Restarting the
  renderer (caps `restart=true`) or reconnecting the port does not connect it, and a renderer
  restart makes LG's pipeline report `true-hd` again.
- Making LG's pipeline report `truehd` with a `codec-name=truehd` field in a `media-info` message,
  or a `codec-name` field or the name `audio/x-truehd` in the stream's caps
  (`gst_stream_set_caps`), left the report at `true-hd`: libpf uses `codec-name` only for DTS and
  keeps a track's mime type once it has one. The `mime-type` field works (above).
- Switching to the bitstream in the middle of a playback: eARC switches and the bypass path's
  converter is set, but the receiver gets PCM. Tried: new caps after PCM, caps marked
  `restart=true` (the renderer does restart and reports its codec again), and setting the
  converter as early as the sink creates it. Switching from the bitstream to PCM works.
- Playback through the TV's media service without an app window (`com.webos.media/load`) has no
  focus: the pipeline reports no codec and its port has to be connected by hand. Results there
  differ from apps (E-AC3 Pass Through showed PCM at the receiver); test in an app.
- Kodi writes `Sndout EARC Outputtype` back to mixed PCM directly; once, right after such a write,
  the TV hung and was reset by its watchdog (DSP1 crash in the TV speaker path), so the plugin
  writes no ALSA controls. Reading all controls of card 0 at once (`amixer contents`) returns
  uninitialised-looking values; read single controls only.

## WOW Orchestra (TV speakers + LG soundbar)

- Internally `tv_speaker_external_arc_harmony`. The TV decodes and mixes with Dolby MS12; eARC
  gets the full mix (Dolby input re-encoded as Dolby MAT 2.0, codec `7`; PCM input as PCM),
  the TV speakers get the mix through LG's sound engine with a 3 kHz second-order high-pass: they
  add treble, not a separate centre or height channel. In this mode libumi treats Pass Through
  as Auto: no bitstream passthrough. The soundbar is told through LG CEC vendor commands
  (vendor id 00E091) and switches its own sound mode.
- Microphone measurements at equal level: WOW adds 3–5 dB below 160 Hz and 2–3 dB at 3–5 kHz,
  the centre channel's share is unchanged.

## Crashes, and the TV stuck after them

- A crash of a media pipeline process (`starfish-media-pipeline`) is recorded by LG's fault manager:
  `/tmp/crash_component`, and `/var/spool/faultmanager/crash/crash_fault_logs*.tar.gz` with the
  system log at the time (`tmp/var/log/legacy-log`) and a report with backtraces, registers and
  memory maps (`tmp/var/log/reports/librdx/*.gz`). Core dumps are not kept (`core_pattern` is
  `|/bin/false`).
- After such crashes the TV can end up playing nothing at all, LG's own formats included, until a
  reboot: every playback fails within a second with error code 601 and a "format error" in the
  app, after `PBNJSON ... Attempt to get array size of non-array` in the pipeline, while the media
  server (`umediaserver`) logs `PBNJSON ... Trying to access 0 as a number` every 200 ms. Seen twice
  on 2026-12-07: once after a series of pipeline crashes, once after a crash followed by a segfault
  of the resource manager (`tvrm.service`, restarted by systemd) as the next playback acquired its
  resources. Both times a `luna-send` child of a crashed pipeline (a codec report,
  `setQualityAttribute`) was still running; whether it is the cause is not established.
- Crashes seen and their causes (backtraces):
  - Two caps events on LG's sink before any buffer (bitstream caps, then 1–3 ms later PCM caps):
    the sink reopens its renderer for the second, `aren_open: can not open audio renderer. already
    opened`, and crashes in `lgao_push_first_event` → `aud_module_new_output` (a null module). It is
    a race: the same sequence played in other runs.
  - TrueHD in HLS with fMP4 segments that hold audio and video: LG's adaptive streaming library
    (`libgstadaptiveng.so`) crashes in `gst_isoff_parse_box_header` ← `gst_isoff_moof_box_parse` ←
    `gst_hlsdemux_handle_content_isobmff`, reading about 12 MB past the start of an 8 MB segment
    while walking a `trun`. About half the runs crash, with LG's stock demuxers too; DASH (separate
    audio and video segments, another code path) and DTS or E-AC3 in the same HLS layout did not.
    Jellyfin did not produce this layout for this TV: its transcodes of TrueHD files used TS
    segments and converted the audio to AC-3 or AAC. The cause is below (GStreamer: HLS with fMP4
    segments).
- At two boots out of four on 2026-12-08 the registry overlay's new registry vanished from /tmp
  between its build and the bind mount (`mount: special device ... does not exist`), so the
  plugin was not loaded for that boot. Nothing in LG's boot scripts, tmpfiles rules or the other
  boot hooks removes it, and GStreamer does not delete registries; what does is not known. The
  boot hook now builds and mounts again, up to three times. At the boot of 2026-12-09 it was mounted at the first try and gone
  from /tmp about half a minute later; the mount kept it (the registry LG reads held the plugin)
  and TrueHD played through as a bitstream.
- The copies of LG's components are also visible to other apps: the sandboxes of Netflix, YouTube
  and LG's voice services bind-mount `/usr/lib` into their own roots, and the bind mounts propagate
  there (31 entries for one plugin).

## GStreamer: HLS with fMP4 segments

- `hlsdemux2` (LG's `gst-adaptive-ng`, and upstream's in `gst-plugins-good/ext/adaptivedemux2`)
  looks for the first timestamp of a fMP4 segment in `gst_hlsdemux_handle_content_isobmff()`. It
  takes the `moov` and `moof` boxes from the data downloaded so far with
  `gst_byte_reader_get_sub_reader()` and does not check the result. When a box is larger than that
  data the call fails and leaves the sub-reader unset (stack contents), and
  `gst_isoff_moof_box_parse()` reads through it: a crash or garbage, depending on the stack.
- The function first gets the segment's first download chunk, 32 KB. A `moof` is larger than that
  when its `trun` tables are: TrueHD has about 1200 frames a second, so the `moof` of a 10 s segment
  with audio and video is 90–150 KB; with E-AC3 it is 3.5 KB, with DTS 10 KB.
- The same unchecked calls are in upstream GStreamer 1.24.10 to 1.28.0 and `main` (checked
  2026-12-07); no issue or fix was found. The copy built here leaves an incomplete box for the next
  chunk instead (DEVELOPMENT.md), which the caller already supports for data it cannot parse yet.
  With it the stream that crashed about every other playback played 17 times without a crash
  (2026-12-07, Pass Through and Auto, one with a seek), as did HLS and DASH with DTS, E-AC3 and AAC.

## GStreamer: DTS stored as PCM in WAV

- `wavparse` looks for DTS in files marked as PCM (DTS CDs) with
  `gst_type_find_helper_for_buffer_with_caps()`. That helper only considers typefind factories
  without a function (`gst_type_find_list_factories_for_caps`: "We only want to check those
  factories without a function"), which in practice means those of plugins not loaded yet. In a
  player the typefinders are loaded by the time `wavparse` looks (they found the WAV file), so the
  check never runs and DTS CDs play as PCM noise; with `gst-launch-1.0 filesrc ! wavparse` it does.
  The same code is in upstream GStreamer 1.24.10 and main.

## Other

- The S80TR reports the format it receives over LG's local control protocol (TCP 9741, AES with
  the fixed key and IV of the temescal library): `SPK_LIST_VIEW_INFO` → `s_audio_source`.
- LG resets the digital sound output to Pass Through at every boot.

## Related work

- Kodi's webOS eARC passthrough ([xbmc/xbmc#30556](https://github.com/xbmc/xbmc/pull/30556)): Kodi
  plays the audio through its own `appsrc ! audiosink` on a mixer port, registers and reports under
  the Starfish media id (Starfish plays the video only, so nothing reports over it), sets the
  converter, reads the receiver's formats from `getARCState`, decodes when passthrough goes away.
  The link format and the converter setup here come from it.
- [dts_restore_plus](https://github.com/josippapez/dts_restore_plus) (webOS 25): decoders inside
  LG's pipeline; for DTS-HD/TrueHD to a receiver it labels its carrier as 8-channel PCM and on most
  models needs a kernel module (`earc_route`) to force the bypass. It bind-mounts patched builds of
  LG's demuxer plugins (from the webOS 25 source) over LG's, gated by a table of verified stock
  hashes; the copies of LG's demuxers here follow that approach, from the webOS 26 source.
- [native-jelly](https://github.com/sostk/native-jelly/pull/46) (webOS 6, native app): carries DTS
  inside LG's Dolby Digital Plus passthrough by replacing the ES renderer writes; TrueHD and full
  DTS-HD need a kernel module for an 8-channel link.

