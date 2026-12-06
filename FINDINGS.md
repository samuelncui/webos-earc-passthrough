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
  (8 channels) under the pipeline's id and ADEC resource puts eARC in `2,6,0,0,0`: the main output
  goes to the receiver unmixed. With Auto the same report gives `2,7,0,0,1`: the TV re-encodes the
  mixed PCM to Dolby MAT, as it does for its own Dolby formats, so there is no unmixed mode.
- In the unmixed mode, 8-channel 16-bit PCM at 192 kHz through LG's sink reaches the receiver
  bit-exact once the sink's sample rate converter (`/proc/aaudio/instances/<uid>` →
  `.../srcbin/`) is set to 192 kHz, 8 channels, 16 bit in and out (`PCMCVT_SET_ALLFMT` through
  `/dev/lg/audio_uimc`), with Kodi's caps (`audio/x-raw, format=S16LE, acmod=0, es=true,
  codec-str=mat, clock-x4=true, data-rate=192000, data-channels=8, data-bps=16, rate=192000,
  channels=8`) and `pcm-multi-ch` on. The sink creates two converters; only the newest may be
  configured (as Kodi does).
- LG's pipeline reports its codec again when the playback starts; each switch of the eARC mode
  reroutes the output and resets the converter. Outside the unmixed mode the bursts play as noise.
- The S80TR needs one to three seconds to lock on Dolby Atmos or DTS:X after the link switches,
  and about one second after a pause or seek.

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
- An application message `media-info` with the stream's id and `codec-name=truehd` (libpf
  handles these, and drops them from elements named `decproxy...`) did not change the pipeline's
  report.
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
