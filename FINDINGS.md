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
  of the DVD private stream header still in front of each buffer.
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
- LG's pipeline reports its codec when the playback starts and resumes (`true-hd` for TrueHD,
  `unknown` for DTS in Matroska); outside the unmixed mode the bursts play as noise.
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
  level. Most likely the soundbar's sound mode AI Sound Pro (S80TR mode 19), which adapts to the
  content it detects; not verified with a fixed sound mode.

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
- Making LG's pipeline report `truehd` itself did not work: an application message `media-info`
  with the stream's id and `codec-name=truehd` (libpf handles these, and drops them from elements
  named `decproxy...`), and a `codec-name` field or the name `audio/x-truehd` in the stream's caps
  (`gst_stream_set_caps`; libpf follows the collection's `stream-notify`) all left the report at
  `true-hd`. The report is taken from the track info built when the stream collection arrives.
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

