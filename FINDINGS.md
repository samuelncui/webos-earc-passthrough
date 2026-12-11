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
- Decoded PCM sometimes stays silent for the whole playback from the start, with the digital output
  Auto: on 2026-12-10, 9 of 40 starts of a 5.1 tone clip with the digital output switched from
  Pass Through to Auto before each start, then batches of 0 of 10 and 3 of 5 with it left on Auto
  (2 of 28 on 2026-12-09): the rate swings with the TV's state. The eARC output takes its layout
  from the DSP: the kernel only relays the `output_status` event of the eARC output module
  (`output.c` `_cb_output_status`), which follows the layout the DSP's mixer chose for its input
  (`lgmix_event_first`); routing (`alsa_sndout.c` `_set_output`) never sets it. The renderer's
  converters send 5.1 (`mod_pcm_cvt ... first event (OUT) ... acmod=7`) in silent starts too; the
  mixer gets a stereo first event about 0.34 s after the sink's (`acmod 2, layout lr(8ch)`) in
  every start, and in audible ones a 5.1 one shortly after, which the silent ones never get, so
  the output stays at `ARC pcm 8 ch 2 acmod`. Where the 5.1 event is lost or why the mixer keeps
  stereo is decided in the DSP firmware, which is not public. A pause and resume brings it back:
  the sink stops and starts its renderer (`AREN_IO_STOP`/`AREN_IO_START`) and a new 5.1 event
  reaches the mixer. What did not help, and why by the code: holding the sink's first buffer until
  eARC showed 6-channel PCM (7 of 40 silent); reporting the codec again (4 of 20): the audio
  service's eARC writes return early when the routing parameters do not change
  (`_set_output`, "params ... are the same"); setting the sink's `play-speed` to its value 1000
  (3 of 20): the kernel acts on a play speed only when it changes (`notifier_set_play_speed`, and
  `aren_set_speed` maps 0 to 1000). A real change (1001, back to 1000 after 0.1 s) could not be
  judged: its batch and the one before it had no silent start. Taking only LG's sink to PAUSED and
  back to PLAYING 2 s after its first buffer (from a thread of the element's; a 0.1 s pause was not
  heard, the playback went on) is not what a player's pause does: the output did not go back to
  the stereo layout, and the mixer got no new first event after it; in 24 starts the one that
  stayed silent (no first event at the mixer at all, no output status) stayed so (2026-12-10).
  Earlier (2026-12-09): new caps, also with `restart=true`, and turning `pcm-multi-ch` off and on
  again left the sink without a new first event.
- Matching LG's own use of the multichannel PCM path does not help. LG's directmedia player (Netflix,
  cloud gaming: an `appsrc` straight into the sink) creates the sink with `app-type=DIRECTMEDIA`,
  `sync=FALSE`, `nodelay=TRUE`, `disable-gstsync=TRUE` (a real-time module at the renderer's head,
  no lip sync) and, for more than 5 channels, `pcm-multi-ch` (`pcm-bypass` for Stadia, which keeps
  the mixer input stereo), with caps of the real channel count (6, mask 0x3f) (libpf
  `DirectMediaPlayer::createAudioPath`). Taking turns run by run on 2026-12-10 (digital output
  Auto, 15 decoded starts each): 8 channels as the element sends them 1 silent, 6 channels with
  mask 0x3f 1 silent, the sink in DIRECTMEDIA mode 8 silent. Under Auto every PCM route goes
  through the DSP's mixer (mixer port 2, `alsa_sndout.c` `_connect_pcm`); the mixer-free route
  (renderer bypass, `update params(0 1 0 0)`) needs the eARC output type unmixed, which the audio
  service writes only under Pass Through.
- The element's first bitstream mode (until 2026-12-11; since then the TV's decoder's route, below)
  rode that same PCM-bypass route ("Cloud Game PCM Multi Channel Bypass" in
  `alsa_sndout.c` `_get_output_format`): the kernel connects an ES bypass only for an LG kernel
  decoder that reports AC-3, E-AC3, MAT, TrueHD, AAC or DTS (`_is_decoder_bypass`), and LG ships no
  TrueHD or DTS decoder. On that route the bypass converter defaults to 2 output channels and
  nothing official sets it (hence `PCMCVT_SET_ALLFMT`), and `pcm-multi-ch` must be on when the sink
  connects (so the kernel builds the PCM bypass pipeline), off at the first buffer (so the sink's
  first event takes its ES branch) and on again (so the sink copies the buffers to the bypass
  input): that sequence followed from the sink's code (`lgao_push_first_event`, `lgao_feed`).
  Copying LG's decoder caps (`es`, `codec-str`, ...) from another element cannot route a real ES
  bypass, for E-AC3 as for MAT: the kernel needs a decoder of its own behind them.
- The kernel's media audio decoder (`/dev/lg/adec0`, ioctls with magic `'D'`: `SET_INDEX`,
  `SET_CODEC`, `GET_UID`, `START`, `STOP`, ...; `aud_kapi_decoder.h`, `aapi_media.c`) is what LG's
  `ac3_audiodec` fronts: it opens a decoder slot (two for media), sets the codec on the DSP's
  `decoderbin`, and feeds frames and reads PCM and IEC 61937 bursts back through LG's module IPC
  library (an `appsrc` and two `appsink` modules connected to the decoder in the DSP graph). The
  kernel routes by the codec such a decoder reports, which is why LG's own formats get a real ES
  bypass. The codec enum built for this TV (y26 board, Dolby MS12 2.8) has MAT and TRUE_HD but no
  DTS (`SUPPORT_DTSX` is off since the 2025 boards). With no playback running, a slot set to E-AC3
  and one set to MAT each got a decoder module in the DSP; TRUE_HD did not ("can't find decoder!!
  : TRUE_HD"; 2026-12-11, slot 0: slot 1 was taken). The kernel's close of the device closes the
  slot it was set to without checking who opened it, so a client whose `SET_INDEX` failed must set
  -1 before closing.
- The DSP's MAT decoder decodes TrueHD fed from user space (2026-12-11, a standalone test program,
  no playback; `build/probe/adec/adecmat.c` in the scratch tree): slot opened, `SET_PROC_ID` with
  libaa's processor id, codec 5 (MAT), an `appsrc` connected to decoder input 0 and `appsink`s to
  outputs 0 and 1, input type 10 (system), an empty first event, `START`, then the MAT frames
  (each IEC 61937 burst's payload, 61424 bytes, in the MAT bitstream's byte order, every 20 ms,
  ES type, 90 kHz timestamps). The kernel logged `Dec Info : codec(5), freq(48000), ch(10)`; the
  PCM appsink got real-time 10-channel 32-bit 48 kHz PCM (`atmos=true`, peak -4.7 dBFS). Whole
  bursts did not decode (little-endian: nothing; big-endian: a fraction). The bypass appsink got
  a first event (`es=true, codec=mat, data-rate=192000, atmos=true`) but no data, with output
  modes 0 to 3; LG's E-AC3 fed the same way gave both PCM and IEC 61937 bursts on the bypass
  appsink at once. Without a renderer the kernel's reroute for the decoder's info found no main
  audio (`invalid main_audio`). Its delay is 32 samples, the same after a flush; it decodes about
  five times faster than real time, and the timestamps it gives back are all 0 (a clip with tone
  bursts at known times, fed through `src/lgkdec.c`; 2026-12-11).
- The element on that route (TrueHD, 2026-12-11; the default since, `EARCPASS_TV_DECODER`): the
  MAT frames go to the decoder of the sink's slot (the sink's `index`), its PCM to the sink with
  the caps LG's decoder
  element gives (`codec=20`, `acmod`, `dolby`, `atmos`; metadata buffers flagged 0x100000 and
  0x800000 as it flags them), `pcm-multi-ch` off; under Pass Through the bursts go along as the ES
  (flag 0x200000; caps `es=true, codec-str=mat, data-rate=192000`, 8 channels of 16 bit). With the
  digital output Auto, 12 of 12 starts of the 5.1 tone clip were heard (the multichannel PCM path:
  9 of 40 silent), eARC `2,7,0,0,1` and the soundbar showing Dolby Atmos for an Atmos track (the
  object metadata passed on). Under Pass Through the soundbar showed Dolby Atmos, the kernel set
  the decoder's pass-through route (`update params(4 1 0 0)`, `Event BYPASSS ... 8ch 16bit`),
  with no converter set-up, `pcm-multi-ch` sequence or gate; starts in the middle of a playback (a
  change of track, a change of the setting to Pass Through) pass through too.
- After a seek, sound through a decoder of the TV's comes 0.32–0.42 s later than the playback
  position: LG's own E-AC3 (a tone clip, 0.32 s under Pass Through, 0.42 s under Auto) as TrueHD
  through the MAT decoder (0.35–0.42 s); the PCM routes (LG's PCM, the multichannel PCM path, the
  bitstream on the PCM-bypass route) about 0.15 s. Not the decoder's delay (above): the timing of
  the route LG's own formats take.
- DTS on the decoder's route: after TrueHD on it (decodebin3 keeps the element for a change to a
  DTS track), the DTS link sent as the ES with silent PCM in the decoder's format reached the
  receiver as DTS and was heard (suite cases E21, S12). From the start, with the decoder opened
  but given nothing, it did not: the kernel set the decoder's route up only once it had decoded
  (no `update params(4 1 ...)`), and the soundbar showed PCM in all 8 DTS cases tried. With one
  frame of TrueHD silence fed first it did: DTS, DTS-HD MA and DTS:X (shown as DTS:X) from the
  start, in M2TS, after a resume and a seek; FFmpeg's decoded DTS in the decoder's format under
  Auto (eARC `2,7,0,0,1`, the soundbar on Dolby Audio), heard also after a change of track from
  TrueHD (S14, all phases; on the multichannel PCM path 4 of 5 silent there) and under PCM
  (stereo). A change of the setting from Pass Through to Auto left the soundbar without signal
  until the flushed decoder got that frame again (S16, then heard in 2 of 2). With that one frame
  only, decoded DTS under Auto lost the signal about 5 s after a resume, for the rest of the
  playback, a seek included (E17); with a frame of silence decoded for each 20 ms of DTS sent, the
  decoder busy as for TrueHD, it was heard in all phases (2 of 2). All 2026-12-11.
- A change of the setting during a playback lets the soundbar lock again more than once while the
  TV switches its output: from Pass Through to Auto on the decoder's route, three short losses of
  signal within 1.2 s (S15).
- LG's sink hung when `pcm-multi-ch` was turned on while it rendered another decoder's stream: on
  a change of track from LG's AC-3 or E-AC3 back to TrueHD, the element found the sink and set the
  flag while the AC-3 still played. The sink's feed copies every PCM buffer into the bypass input
  as soon as the flag is on (`lgao_feed`), while the renderer takes the flag only when it is set
  up (`lgao_config`); the sink then never reached the element's stream start or caps, upstream
  stopped after about 0.9 s of data and the DSP's renderer started over every 0.35 s (T09, E21,
  S12, every time on the decoder's route). The sink reopens its renderer for new caps only when
  rate, channels, sample size, endianness or sign differ (`lgao_compare_audio_info`: not the
  codec or `es`), and for a new stream id (`Restart renderer - audio track changed`). The element
  now leaves the flag to its caps when the sink already has caps (from the sink's disassembly,
  2026-12-11).
- On the decoder's route a change of the setting from Pass Through to Auto in the middle of a
  playback changes only the caps' pass-through fields; the sink kept its renderer, and the soundbar
  got no signal for the rest of the setting in one run of two (E23). With a new stream id the sink
  sets its renderer up again (`Restart renderer`), as it does between LG's own decoders: E23 was
  heard in all phases in 3 runs of 3 (2026-12-11).
- Under Pass Through with the element's passthrough turned off (`EARCPASS_PASSTHROUGH=0`), TrueHD
  decoded by the TV's decoder and reported as `truehd` was silent: the audio service keeps eARC in
  its pass-through mode (`2,6,0,0,0`) for it, and there was no pass-through stream (E11). Reported
  as 6-channel `pcm` instead, eARC took 6-channel PCM (`2,1,6,0,0`) and decoded TrueHD, DTS-HD MA
  and DTS from a DTS CD file (which the link cannot carry) were heard (E11, E12, T30; 2026-12-11).
  In T30 the element had started in bitstream mode and switched to decoding a few milliseconds
  later, before any caps had gone out: the new stream id for the sink's renderer then came right
  after the first and the sound stayed silent; the element now sends it only once the sink has had
  caps from it.
- LG's own 5.1 PCM goes to eARC as stereo PCM under Pass Through as under Auto (above): LG mixes
  multichannel PCM down rather than pass it on, so its PCM path never has a silent start.
- 8-channel PCM given to LG's sink as plain PCM (no `pcm-multi-ch`, no decoder caps) reaches the
  mixer as its front pair only: reported as 6-channel `pcm`, eARC took 6-channel PCM and of the
  5.1 tone clips nothing was heard, of a film the front channels. Folded down to stereo by the
  element and reported as 2-channel `pcm` (eARC `2,1,2,0,0`), the mixer had all five channels'
  tones in its two (`MixerCapture`); the TV's microphone hears no stereo PCM from the soundbar, LG's
  own included (2026-12-11).
- The MAT decoder gives 5.1 in its first six channels in WAV order (FL FR FC LFE SL SR), the other
  four empty (the 5.1 tone clip through `src/lgkdec.c`, 2026-12-11): the slot order of the
  element's own decoded PCM.
- LG's own multichannel PCM does not take this path: a 5.1 PCM track in MKV that the TV plays
  itself went to eARC as stereo PCM (`2,1,0,0,1`; the mixer took it as `acmod 2, layout lr(2ch)`),
  with the digital output Auto as with Pass Through. 5.1 PCM over eARC comes only with the sink's
  `pcm-multi-ch` (LG's Netflix "directmedia" path), which the element uses; that is where decoded
  sound stays silent at times.
- Suite case S13 (TrueHD from the start, E-AC3, DTS decoded, back to TrueHD) was silent from its
  last change on, every time: decodebin3 keeps the element for DTS → TrueHD, it decodes to the
  same PCM and sends no new caps, but the new stream start reaches LG's sink, which restarts its
  renderer about a second later (`Restart renderer - audio track changed(decodebin3)`), after
  the codec report and the eARC routing update of the change (`update params`); the DSP's mixer
  then took the stream as stereo (`lgmix_event_first ... acmod 2, layout lr(8ch)`; `acmod 7,
  layout acmod7(8ch)` in the change before, heard). The element now gives the sink its own stream
  start again for a new input while decoding, which the sink ignores: S13's last change was heard
  in five runs out of five (2026-12-10).
- A change into decoding after LG's decoder (the element comes in, the sink reopens its renderer
  for the PCM caps and restarts it for the stream id a second later) goes silent at times: on
  2026-12-10, with the TV's own microphone recording, S12's last change (TrueHD, DTS, E-AC3, back
  to TrueHD) in 3 of 5 runs, S13's change to DTS in 1 of 6, E21's last change in 2 of 5, T09's in
  none of 5; with the recording started only after the change, S12's in 1 of 4 (an external
  USB microphone on 2026-12-09: these changes heard but for one T09 run in 7). Leaving out the restart
  (the sink given its own stream start) made S12's silent in 2 of 2. In the silent ones the DSP's
  gain modules were unmuted at unity as in heard ones, and the kernel's first-event, routing and
  eARC messages did not tell the two apart.
- At a playback speed other than 1 (HTML5 `playbackRate` 2) the TV is silent, its own formats
  included: LG's E-AC3, a TrueHD bitstream and decoded TrueHD all went silent at 2x (the soundbar
  showing PCM) and came back at 1x, the bitstream as Dolby Atmos about 1.5 s after the return,
  with no noise (2026-12-10; the kernel routes eARC to PCM while the speed is not 1000).
- A pause and resume brings back a decoded start that stayed silent: at the resume the sink sets
  the play speed again, the kernel reconnects the eARC output and it takes the 5.1 layout
  (`ARC pcm 8 ch 7 acmod` 29 ms later) without a new first event from the renderer: 1 silent start
  of 12 with a pause after 6 s, heard after the resume (2026-12-10). Every pause put the output
  back to `8 ch 2` and every resume to `8 ch 7`.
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
- Reading the DSP module graph (`/proc/aaudio/dot_module_connection`) while the audio service had
  the kernel connect modules for an eARC routing change deadlocked LG's audio driver (2026-12-10,
  at a bitstream start): the graph is printed under the processors lock and takes each module's
  lock inside it (`ml_show`), the connection holds a module's lock and then takes the processors
  lock (`aud_modlist_connect_inst` → `search_modimpl`). `audiooutputd`, `avmutemanager`, every
  ALSA control access and the next playbacks then blocked (load average 25 with the CPU idle)
  until a reboot. The element read the graph with every buffer at the sink until it showed the
  bypass path, about a second at each start, right while the routing changes; it now reads it only
  once eARC has stayed in TrueHD mode 150 ms, at most every 100 ms.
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

