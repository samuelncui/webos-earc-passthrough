# Findings

What LG's platform does, measured on one TV (LG OLED65G6PSA, webOS 26, firmware 43.21.98, with an
LG S80TR soundbar on eARC), and the approaches that did not work. How the plugin uses this:
[DEVELOPMENT.md](DEVELOPMENT.md). Open problems: [KNOWN_ISSUES.md](KNOWN_ISSUES.md).

Each finding says what was measured and when (YYYY-MM-DD). Suite case ids (`S14`, `E21`, ...) are
those of `tests/suite.py` ([TESTING.md](TESTING.md)). Add a finding to the section about the part
of the platform it concerns. When a change of the plugin makes a finding no longer describe it,
move the finding to "The earlier route" or "Dead ends" in the same change.

## LG's media pipeline and its demuxers

- `starfish-media-pipeline` (one process per playback, `playbin3`): LG `matroskademux` → audio
  decoder → `abin` (`aqueue` → `audiosink`, type GstLgAudioRender). LG's `audiosink` accepts only
  `audio/x-raw`; compressed formats it supports go through LG's `lgaudiodec` elements
  (`ac3_audiodec` for AC3/E-AC3, `ac4_audiodec`, ...). There is no element for TrueHD or DTS.
- The resource manager binds the pipeline's `audiosink` to an audio decoder port (ADEC0/1,
  property `index`); the audio service connects that port to the main output when the playback
  starts.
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
- A change of audio track during a playback: between TrueHD and DTS, decodebin3 keeps the decoder
  element and sends it new caps (the soundbar went from Dolby Atmos to DTS); a track LG decodes
  replaces the element with LG's decoder, and an element that comes in after LG's decoder starts in
  the middle of the playback.
- LG's player (libpf) treats demuxers by name: it sets `streaming-mode` and `set-duration` on
  elements named `tsdemux*` (properties of LG's "commercial" build switch) and also knows
  `qtdemux`, `mpegpsdemux`, `matroskademux` and `dvrqtdemux`.
- LG publishes the source of each firmware release on its Open Source Center (opensource.lge.com,
  per model; the download link comes from `/download/releaseFileDownloadUrl`). For the OLED65G6PSA,
  "webOS26 WO 2.0" (2026-06-10) part 2 holds `packaging/gstreamer12410.tar.gz`, LG's GStreamer
  1.24.10: its demuxers match the TV's binaries (all switch-only messages present, including IAMF in
  qtdemux and the "commercial" TS properties), unlike the webOS 25 source
  (lgstreamer/gstreamer-webos-25), which lacks both. Built from it with the same switches,
  `scripts/build-lg-plugins.sh` gives the same files on every run (2026-12-13).
- Bind mounts over `/usr/lib` reach other apps too: the sandboxes of Netflix, YouTube and LG's
  voice services bind-mount `/usr/lib` into their own roots, and the mounts propagate there
  (31 entries for one plugin).

## Codec reports and the eARC output

- LG's pipeline reports the codec of each playback to the audio service
  (`com.webos.service.audio`), which passes it on to `com.webos.service.audiooutput`
  (audiooutputd, libumi; `setAudioInputInfo`), which chooses the eARC output format by it.
  Compressed names include `truehd`, `mat`, `ac3`, `eac3`, `dts`, `dts_hd_ma`; anything else counts
  as PCM. The name is the caps name without `audio/x-` and the caps' channels: TrueHD is reported as
  `"codec":"true-hd","channel":8`, i.e. as PCM, and Matroska's DTS as `unknown`. Every report is
  logged to `/var/log/messages` as `NL_SOUND {"input_codec":..., "earc_output_codec":...}`.
- libpf (`Pipeline::handleGstMediaInfoAudio`, from LG's webOS 26 source release: binaries and LG's
  decproxy example) takes the codec name as the track's mime type minus its first 8 characters. An
  application message `media-info` with the stream's id, `type=0` and a `mime-type` field sets that
  mime type and makes it report again; a `codec-name` field counts only if it names DTS. With
  `mime-type=audio/x-truehd` LG's reports became `truehd` about 40 ms after its first `true-hd`
  (DTS: `unknown`, then `truehd`), with `audio/x-pcm` and `channels=6` 6-channel `pcm`
  (2026-12-09).
- LG's pipeline reports its codec when the playback starts and when it resumes (libav-connector
  sends its stored decode info again at each connect). Each report reconfigures the eARC output
  twice within about 10 ms: a mixed state first (`2,7,0,0,1` for `truehd`), then the final one
  (`2,6,0,0,0`); a check of the output type can land between them.
- `Sndout EARC Outputtype` is `[?, codec, channels, 0, mixed]`; codec 1 PCM, 2 AC3, 5 E-AC3,
  6 TrueHD (MAT), 7 Dolby MAT from PCM. With digital output Pass Through, a `truehd` report
  (8 channels) under the pipeline's id and ADEC resource puts eARC in `2,6,0,0,0`; with Auto the
  same report gives `2,7,0,0,1`: the TV re-encodes the mixed PCM to Dolby MAT, as it does for its
  own Dolby formats. The kernel shows the same in `/proc/lgtv-driver/audio/sndout` (`[EARC]`
  `Codec_type`, `Mix_option`). The ALSA driver sends no control events when it changes.
- Under Pass Through, TrueHD decoded by the TV's decoder and reported as `truehd` was silent when
  there was no pass-through stream (the element's passthrough turned off): the audio service keeps
  eARC in its pass-through mode (`2,6,0,0,0`) for it (E11). Reported as 6-channel `pcm` instead,
  eARC took 6-channel PCM (`2,1,6,0,0`), and decoded TrueHD, DTS-HD MA and DTS from a DTS CD file
  (which the link cannot carry) were heard (E11, E12, T30; 2026-12-11).
- What the receiver takes: arccontroller `getARCState` gives the TV's list (`earcCapability`, e.g.
  `AAC, PCM, DD, DD+, MAT2PCM, TrueHD`: the TV leaves DTS out) and the receiver's own SADs
  (`advancedEarcCapability`, with DTS, DTS-HD MA and DTS:X for the S80TR).

## The sink, the DSP and the TV's decoder

- LG's sink (GstLgAudioRender) has two renderer inputs: PCM (`appsrc`) and bypass
  (`bypass_appsrc`). The DSP's module graph (`/proc/aaudio/dot_module_connection`) shows where
  they go: the PCM input through a sample rate converter, SOLA, lip sync and the mixer to the TV's
  outputs; the bypass input through a rate module, a sample rate converter, lip sync, a delay and
  the `bypass` module to eARC, when eARC is in a bitstream mode.
- About a second of queue lies between the decoder element and the sink (`aqueue` in LG's
  pipeline): caps the element sent reached the sink 0.9–1 s later (E21, T10).
- The sink reopens its renderer for new caps only when rate, channels, sample size, endianness or
  sign differ (`lgao_compare_audio_info`: not the codec or `es`), and for a new stream id (`Restart
  renderer - audio track changed`), about a second after the stream start reaches it.
- The sink's `pcm-multi-ch`: with it on, the sink's feed copies every PCM buffer into the bypass
  input (`lgao_feed`), while the renderer takes the flag only when it is set up (`lgao_config`).
  Turned on while the sink rendered another decoder's stream (a change of track from LG's AC-3 or
  E-AC3 back to TrueHD), the sink hung: it never reached the element's stream start or caps,
  upstream stopped after about 0.9 s of data and the DSP's renderer started over every 0.35 s (T09,
  E21, S12, every time; from the sink's disassembly, 2026-12-11).
- The kernel's media audio decoder (`/dev/lg/adec0`, ioctls with magic `'D'`: `SET_INDEX`,
  `SET_CODEC`, `GET_UID`, `START`, `STOP`, ...; `aud_kapi_decoder.h`, `aapi_media.c`) is what LG's
  `ac3_audiodec` fronts: it opens a decoder slot (two for media), sets the codec on the DSP's
  `decoderbin`, and feeds frames and reads PCM and IEC 61937 bursts back through LG's module IPC
  library (libaa: an `appsrc` and two `appsink` modules connected to the decoder in the DSP graph).
  The kernel routes eARC by the codec such a decoder reports, and gives it a real ES bypass
  (`_is_decoder_bypass`: AC-3, E-AC3, MAT, TrueHD, AAC or DTS). The codec enum built for this TV
  (y26 board, Dolby MS12 2.8) has MAT and TRUE_HD but no DTS (`SUPPORT_DTSX` is off since the 2025
  boards). With no playback running, a slot set to E-AC3 and one set to MAT each got a decoder
  module in the DSP; TRUE_HD did not ("can't find decoder!! : TRUE_HD"; 2026-12-11). The kernel's
  close of the device closes the slot it was set to without checking who opened it, so a client
  whose `SET_INDEX` failed must set -1 before closing.
- The DSP's MAT decoder decodes TrueHD fed from user space (2026-12-11, a standalone test program,
  no playback): slot opened, `SET_PROC_ID` with libaa's processor id, codec 5 (MAT), an `appsrc`
  connected to decoder input 0 and `appsink`s to outputs 0 and 1, input type 10 (system), an empty
  first event, `START`, then the MAT frames (each IEC 61937 burst's payload, 61424 bytes, in the
  MAT bitstream's byte order, every 20 ms, ES type, 90 kHz timestamps). The kernel logged `Dec Info
  : codec(5), freq(48000), ch(10)`; the PCM appsink got real-time 10-channel 32-bit 48 kHz PCM
  (`atmos=true`, peak -4.7 dBFS). Whole bursts did not decode (little-endian: nothing; big-endian: a
  fraction). The bypass appsink got a first event (`es=true, codec=mat, data-rate=192000,
  atmos=true`) but no data, with output modes 0 to 3; LG's E-AC3 fed the same way gave both PCM and
  IEC 61937 bursts on the bypass appsink at once. Without a renderer the kernel's reroute for the
  decoder's info found no main audio (`invalid main_audio`).
- The MAT decoder's delay is 32 samples, the same after a flush; it decodes about five times faster
  than real time, the timestamps it gives back are all 0, and it gives 5.1 in its first six
  channels in WAV order (FL FR FC LFE SL SR), the other four empty (a clip with tone bursts at
  known times and the 5.1 tone clip, fed through `src/lgkdec.c`; 2026-12-11).
- TrueHD on the decoder's route (2026-12-11): the MAT frames go to the decoder of the sink's slot,
  its PCM to the sink with the caps LG's decoder element gives (`codec=20`, `acmod`, `dolby`,
  `atmos`; metadata buffers flagged 0x100000 and 0x800000 as it flags them), `pcm-multi-ch` off;
  under Pass Through the bursts go along as the ES (flag 0x200000; caps `es=true, codec-str=mat,
  data-rate=192000`, 8 channels of 16 bit). With the digital output Auto, 12 of 12 starts of the
  5.1 tone clip were heard, eARC `2,7,0,0,1` and the soundbar showing Dolby Atmos for an Atmos
  track (the object metadata passed on). Under Pass Through the soundbar showed Dolby Atmos and the
  kernel set the decoder's pass-through route (`update params(4 1 0 0)`, `Event BYPASSS ... 8ch
  16bit`); starts in the middle of a playback (a change of track, a change of the setting to Pass
  Through) pass through too.
- DTS on the decoder's route (2026-12-11): after TrueHD on it (decodebin3 keeps the element for a
  change to a DTS track), the DTS link sent as the ES with silent PCM in the decoder's format
  reached the receiver as DTS and was heard (E21, S12). From the start, with the decoder opened but
  given nothing, it did not: the kernel set the decoder's route up only once it had decoded (no
  `update params(4 1 ...)`), and the soundbar showed PCM in all 8 DTS cases tried. With one frame of
  TrueHD silence fed first it did: DTS, DTS-HD MA and DTS:X (shown as DTS:X) from the start, in
  M2TS, after a resume and a seek; FFmpeg's decoded DTS in the decoder's format under Auto (eARC
  `2,7,0,0,1`, the soundbar on Dolby Audio), also after a change of track from TrueHD (S14) and
  under PCM (stereo). A change of the setting from Pass Through to Auto left the soundbar without
  signal until the flushed decoder got that frame again (S16, then heard in 2 of 2). With that one
  frame only, decoded DTS under Auto lost the signal about 5 s after a resume, for the rest of the
  playback (E17); with a frame of silence decoded for each 20 ms of DTS sent, it was heard in all
  phases (2 of 2).
- A change of the setting from Pass Through to Auto in the middle of a playback on the decoder's
  route changes only the caps' pass-through fields, so the sink kept its renderer, and the soundbar
  got no signal for the rest of the setting in one run of two (E23). With a new stream id the sink
  set its renderer up again, as it does between LG's own decoders: heard in all phases in 3 runs of
  3 (2026-12-11). A new stream id sent right after the first, before the sink had caps, left the
  sound silent (T30, 2026-12-11).
- With the sound output on the TV speakers (`tv_speaker`; the soundbar still connected, eARC off),
  decoded on the decoder's route: DTS core, DTS-HD MA (with a pause and a seek), DTS:X and TrueHD
  Atmos were heard through the TV speakers by the TV's microphone for the whole playback, no
  dropout or extra sound (2026-12-13).
- At the TV's mixer (`MixerCapture`, recorded digitally, 2026-12-14): every change of audio track
  leaves one or two gaps of 15–65 ms within about 2 s, the change to LG's own E-AC3 decoder too
  (S14: 35 and 55 ms after it); a seek cuts the old position off abruptly and leaves the 0.3–0.4 s of
  silence of "Timing" before the new one (S10: 420 ms); five decoded starts of the TrueHD tone clip
  under Auto had the same level (-22 dBFS).
- LG's own multichannel PCM goes to eARC as stereo PCM: a 5.1 PCM track in MKV that the TV plays
  itself went out as `2,1,0,0,1` (the mixer took it as `acmod 2, layout lr(2ch)`), with the digital
  output Auto as with Pass Through. 5.1 PCM over eARC comes only with the sink's `pcm-multi-ch`
  (LG's Netflix "directmedia" path).
- 8-channel PCM given to LG's sink as plain PCM (no `pcm-multi-ch`, no decoder caps) reaches the
  mixer as its front pair only: reported as 6-channel `pcm`, eARC took 6-channel PCM and of the
  5.1 tone clips nothing was heard, of a film the front channels. Folded down to stereo and
  reported as 2-channel `pcm` (eARC `2,1,2,0,0`), the mixer had all five channels' tones in its two
  (`MixerCapture`, 2026-12-11).

- An app's own `appsrc ! audiosink` on a mixer port (Kodi's approach, xbmc/xbmc#30556; a standalone
  test program, no Starfish): 8-channel 192 kHz DTS-HD MA and DTS:X bursts with caps
  `codec-str=mat` reached the soundbar as DTS and DTS:X both when reported as `pcm` (eARC
  `2,1,8,0,0`) and as `truehd` (`2,6,0,0,0`); the TV's microphone heard a DTS:X clip in both.
  With `codec-str=dts` the soundbar did not lock, reported as `pcm` (`2,1,8,0,0`) or as `dts` (eARC
  stayed mixed). DTS core at 48 kHz in 2 channels with `codec-str=dts`, reported as `pcm`, played
  (`2,1,2,0,0`). TrueHD Atmos (`mat`, `truehd`) showed as Dolby Atmos (2026-12-06, the DTS-HD rows
  again 2026-12-14).
- What such an app gets without root: the developer-mode and native app jails mount the whole of
  `/dev/lg` read-write (and `/dev/snd`), and `/dev/lg/adec0`, `aren0` and `audio_uimc` are mode 0777.
  A native app playing through StarfishMediaAPIs' buffer feed runs LG's GStreamer pipeline in its own
  process: native-jelly's debug build, installed as a developer app (uid 6570), had
  `libgstreamer-1.0`, `libpf`, `libplayerAPIs` and LG's GStreamer plugins mapped, with no
  `starfish-media-pipeline` process, and played H.264 with E-AC3 (passed through as Dolby Audio,
  heard) (2026-12-14).

## Timing

- At a start the soundbar locks twice, in LG's E-AC3 passthrough as with the plugin: the kernel's
  routing switches the link (it drops), it carries PCM until the first data of the new format
  reaches the eARC output, about 0.3 s later (the DSP's first-AU event; only then does the HAL set
  the link's compressed mode, `output.c` `_cb_output_status`), the soundbar locks on that PCM, and
  the link drops again; the soundbar played 1.1–1.2 s after the bursts reached the sink (2026-12-09,
  measured on the earlier route and with LG's E-AC3). The kernel driver is built into the kernel (`modules.builtin`:
  `lg_kdriver/core/lg1k`) with module signatures enforced, so it cannot be changed on the TV;
  routing to bitstream any earlier plays bursts as noise.
- After a seek, sound through a decoder of the TV's comes 0.32–0.42 s later than the playback
  position: LG's own E-AC3 (a tone clip, 0.32 s under Pass Through, 0.42 s under Auto) as TrueHD
  through the MAT decoder (0.35–0.42 s); the PCM routes (LG's PCM, the routes of "The earlier
  route") about 0.15 s. Not the decoder's delay (32 samples): the timing of the route LG's own
  formats take (2026-12-11).
- A change of the setting during a playback lets the soundbar lock again more than once while the
  TV switches its output: from Pass Through to Auto on the decoder's route, three short losses of
  signal within 1.2 s (S15, 2026-12-11).
- At a playback speed other than 1 (HTML5 `playbackRate` 2) the TV is silent, its own formats
  included: LG's E-AC3, a TrueHD bitstream and decoded TrueHD all went silent at 2x (the soundbar
  showing PCM) and came back at 1x, the bitstream as Dolby Atmos about 1.5 s after the return,
  with no noise (2026-12-10; the kernel routes eARC to PCM while the speed is not 1000).

## Levels

- With the digital output PCM, the TV's stereo downmix of the 5.1 tone clip reaches the room
  about 33 dB below passthrough at the centre tone, for LG's own E-AC3 decoding as for earcpass.

## WOW Orchestra (TV speakers + LG soundbar)

- Internally `tv_speaker_external_arc_harmony`. The TV decodes and mixes with Dolby MS12; eARC
  gets the full mix (Dolby input re-encoded as Dolby MAT 2.0, codec `7`; PCM input as PCM),
  the TV speakers get the mix through LG's sound engine with a 3 kHz second-order high-pass: they
  add treble, not a separate centre or height channel. In this mode libumi treats Pass Through
  as Auto: no bitstream passthrough. The soundbar is told through LG CEC vendor commands
  (vendor id 00E091) and switches its own sound mode.
- Microphone measurements at equal level: WOW adds 3–5 dB below 160 Hz and 2–3 dB at 3–5 kHz,
  the centre channel's share is unchanged.
- Under WOW Orchestra the element decodes (the TV reports `tv_speaker_external_arc`): DTS core and
  TrueHD Atmos were heard by the TV's microphone, eARC `2,7,0,0,1`, the soundbar showing Dolby Audio
  and Dolby Atmos (2026-12-14). The first `changeSoundOutput` to it after a boot did not take effect
  (the setting stayed `external_arc` for 25 s); a second one did.

## Crashes and hangs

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
- Two caps events on LG's sink before any buffer (bitstream caps, then 1–3 ms later PCM caps)
  crashed the pipeline: the sink reopens its renderer for the second, `aren_open: can not open
  audio renderer. already opened`, and crashes in `lgao_push_first_event` →
  `aud_module_new_output` (a null module). A race: the same sequence played in other runs
  (2026-12-07).
- TrueHD in HLS with fMP4 segments that hold audio and video crashed LG's adaptive streaming
  library (`libgstadaptiveng.so`) in `gst_isoff_parse_box_header` ← `gst_isoff_moof_box_parse` ←
  `gst_hlsdemux_handle_content_isobmff`, reading about 12 MB past the start of an 8 MB segment
  while walking a `trun`: about half the runs, with LG's stock demuxers too; DASH (separate audio
  and video segments, another code path) and DTS or E-AC3 in the same HLS layout did not. Jellyfin
  did not produce this layout for this TV: its transcodes of TrueHD files used TS segments and
  converted the audio to AC-3 or AAC (2026-12-07). The cause: "Upstream GStreamer bugs".
- Kodi writes `Sndout EARC Outputtype` back to mixed PCM directly; once, right after such a write,
  the TV hung and was reset by its watchdog (DSP1 crash in the TV speaker path); the plugin writes
  no ALSA controls. Reading all
  controls of card 0 at once (`amixer contents`) returns uninitialised-looking values; single
  controls (`amixer -c 0 cget name=...`) read fine.
- Reading the DSP module graph (`/proc/aaudio/dot_module_connection`) while the audio service had
  the kernel connect modules for an eARC routing change deadlocked LG's audio driver (2026-12-10,
  at a bitstream start): the graph is printed under the processors lock and takes each module's
  lock inside it (`ml_show`), the connection holds a module's lock and then takes the processors
  lock (`aud_modlist_connect_inst` → `search_modimpl`). `audiooutputd`, `avmutemanager`, every
  ALSA control access and the next playbacks then blocked (load average 25 with the CPU idle)
  until a reboot. The element of that time read the graph at each start, right while the routing
  changed; the element no longer reads it.
- Reading the properties of a module outside the DSPs during a playback
  (`/proc/aaudio/processors/processor_40/appsink/*/prop`) blocked in the kernel
  (`aproc_lc_read`); the reader could be killed. The DSPs' modules (`processors/dsp*`) read at once.
- At two boots out of four on 2026-12-08 the registry overlay's new registry vanished from /tmp
  between its build and the bind mount (`mount: special device ... does not exist`), so the plugin
  was not loaded for that boot. Nothing in LG's boot scripts, tmpfiles rules or the other boot
  hooks removes it, and GStreamer does not delete registries; what does is not known. At the boot
  of 2026-12-09 it was mounted at the first try and gone from /tmp about half a minute later; the
  mount kept it (the registry LG reads held the plugin). The boot hook builds and mounts up to
  three times.

## Upstream GStreamer bugs

### HLS with fMP4 segments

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
  chunk instead ([DEVELOPMENT.md](DEVELOPMENT.md)), which the caller already supports for data it
  cannot parse yet. With it the stream that crashed about every other playback played 17 times
  without a crash (2026-12-07, Pass Through and Auto, one with a seek), as did HLS and DASH with
  DTS, E-AC3 and AAC.

### DTS stored as PCM in WAV

- `wavparse` looks for DTS in files marked as PCM (DTS CDs) with
  `gst_type_find_helper_for_buffer_with_caps()`. That helper only considers typefind factories
  without a function (`gst_type_find_list_factories_for_caps`: "We only want to check those
  factories without a function"), which in practice means those of plugins not loaded yet. In a
  player the typefinders are loaded by the time `wavparse` looks (they found the WAV file), so the
  check never runs and DTS CDs play as PCM noise; with `gst-launch-1.0 filesrc ! wavparse` it does.
  The same code is in upstream GStreamer 1.24.10 and main.

## The earlier route (until 2026-12-11)

Until 2026-12-11 the element sent the bitstream on the sink's PCM-bypass route, as Kodi does, and
decoded to 8-channel PCM with the sink's `pcm-multi-ch` on, as LG's directmedia player plays
multichannel PCM. The TV's decoder's route replaced both. These findings hold for those routes and
are why they were left.

- The bitstream rode the PCM-bypass route ("Cloud Game PCM Multi Channel Bypass" in
  `alsa_sndout.c` `_get_output_format`) because the kernel connects an ES bypass only for an LG
  kernel decoder (`_is_decoder_bypass`). It took 8-channel 16-bit PCM at 192 kHz with Kodi's caps
  (`audio/x-raw, format=S16LE, acmod=0, es=true, codec-str=mat, clock-x4=true, data-rate=192000,
  data-channels=8, data-bps=16, rate=192000, channels=8`) on the bypass input, bit-exact once the
  converter on that path was set to 192 kHz, 8 channels, 16 bit in and out (`PCMCVT_SET_ALLFMT`
  through `/dev/lg/audio_uimc`; it defaults to 2 output channels and nothing official sets it),
  before the link ran through it (set later, the receiver showed Dolby Audio instead of Dolby Atmos
  and DTS instead of DTS:X). `pcm-multi-ch` had to be on when the sink connected, off at the first
  buffer after the caps (so the sink announced the bypass input) and on again (so the sink copied
  the buffers to it): from the sink's code (`lgao_push_first_event`, `lgao_feed`). Each switch of
  the eARC mode rerouted the output and reset the converter.
- Failures of that route: a player that resumes at its last position (Litefin with Jellyfin)
  seeks while the sink holds its first buffer, and the bitstream went out as PCM (noise, or the
  right format shown and silence) until the `pcm-multi-ch` sequence was started over after each
  flush (2026-12-08); at one start in about fifty the sink set up no bypass input until the caps
  were sent again; a change of track from TrueHD to DTS replayed 0.2–0.27 s of the old track as
  eARC came back from a 40 ms change of mode, until the queued link was silenced (2026-12-09);
  switching to the bitstream in the middle of a playback never worked (eARC switched and the
  converter was set, but the receiver got PCM; new caps, `restart=true` and an early converter
  set-up did not help).
- Start latency on that route (2026-12-09, from starting the test player to the first 0.3 s of a
  5.1 tone clip at the microphone): TrueHD 2.1–2.4 s (mean 2.2 s over 16 starts), LG's own E-AC3
  passthrough of the same clip 1.6–2.1 s (mean 2.0 s). About 0.9 s passed before the element got
  its caps, 0.1–0.2 s until eARC was in TrueHD mode (60–80 ms of it for the settings and receiver
  queries) and 1.1–1.2 s until the soundbar played.
- Decoded multichannel PCM stayed silent for a whole playback at times, with the digital output
  Auto: 9 of 40 starts of a 5.1 tone clip on 2026-12-10 (with the setting switched before each
  start; 0 of 10 and 3 of 5 with it left on Auto; 2 of 28 on 2026-12-09). The mixer got a stereo
  first event about 0.34 s after the sink's in every start and, in audible ones only, a 5.1 one
  shortly after; the eARC output takes its layout from the DSP's mixer (`lgmix_event_first`,
  relayed by `output.c` `_cb_output_status`), so it stayed at `ARC pcm 8 ch 2 acmod`. A pause and
  resume brought the sound back: at the resume the sink sets the play speed again and the kernel
  reconnects the output, which takes its layout anew (every pause put the output back to `8 ch 2`,
  every resume to `8 ch 7`). What did not help: holding the sink's first buffer until eARC
  showed 6-channel PCM (7 of 40 silent); reporting the codec again (4 of 20; the audio service's
  eARC writes return early when the routing parameters do not change); setting the sink's
  `play-speed` to its own value (3 of 20; the kernel acts only on a change); taking only the sink
  to PAUSED and back; new caps, `restart=true`, or `pcm-multi-ch` off and on again. Matching LG's
  directmedia player (`app-type=DIRECTMEDIA`, `sync=FALSE`, `nodelay=TRUE`,
  `disable-gstsync=TRUE`, 6 channels with mask 0x3f; libpf `DirectMediaPlayer::createAudioPath`)
  did not help either: 15 decoded starts each, 8 channels 1 silent, 6 channels 1 silent, DIRECTMEDIA
  mode 8 silent (2026-12-10). Under Auto every PCM route goes through the mixer; the mixer-free
  route needs the eARC output type unmixed, which the audio service writes only under Pass Through.
- A change into decoding after LG's decoder went silent at times on that route (S12, S13, E21;
  2026-12-10, more often with the TV's microphone recording), and S13's change from DTS back to
  TrueHD was silent every time until the element gave the sink the stream start it already had for
  a new input while decoding: the sink's renderer restart for the new stream id made the mixer take the stream
  as stereo (`lgmix_event_first ... acmod 2`). In the silent ones the DSP's gain modules were
  unmuted at unity as in heard ones, and the kernel's messages did not tell the two apart.
- Level, measured with a microphone at a fixed soundbar volume: decoded PCM and Dolby Audio
  reached the room 7–12 dB quieter at times, Dolby Atmos, DTS and DTS:X bitstreams never: after the
  second change of audio track in a playback (also between the TV's own E-AC3 and AC-3 tracks),
  after a switch from the bitstream to PCM (5 of 7 runs) and in 2 of 10 runs of a DTS core clip
  decoded from the start; with the soundbar fixed at Standard, 6–17 dB quieter in some runs and
  louder in others (2026-12-09). Nothing on the TV's side differed between quiet and normal runs
  (the plugin's log, the audio service's input volume, the sink's `fade-volume`, the DSP's gain
  modules, the decoder's output level).
- Copying LG's decoder caps (`es`, `codec-str`, ...) from another element cannot route a real ES
  bypass, for E-AC3 as for MAT: the kernel needs a decoder of its own behind them.

## Dead ends

- LG's own decoders pass AC3/E-AC3 through by sending, next to the decoded PCM, IEC 61937 bursts
  flagged with buffer flag bit 21 (`0x200000`) and caps describing them (`es=true`,
  `codec-str=eac3`, `data-rate`, `data-channels`, ...); the sink feeds those to its renderer's
  bypass input (with `pcm-multi-ch` off). For E-AC3 the audio service wires that input to eARC
  (`2,5,0,0,0`, the receiver shows Dolby Audio). The same with `codec-str=mat` and a `truehd`
  report from an element without a kernel decoder leaves the bypass input unconnected in the DSP's
  module graph: the receiver gets the decoded PCM. Restarting the renderer (caps `restart=true`) or
  reconnecting the port does not connect it, and a renderer restart makes LG's pipeline report
  `true-hd` again.
- Making LG's pipeline report `truehd` with a `codec-name=truehd` field in a `media-info` message,
  or a `codec-name` field or the name `audio/x-truehd` in the stream's caps
  (`gst_stream_set_caps`), left the report at `true-hd`: libpf uses `codec-name` only for DTS and
  keeps a track's mime type once it has one. The `mime-type` field works ("Codec reports and the
  eARC output").
- Playback through the TV's media service without an app window (`com.webos.media/load`) has no
  focus: the pipeline reports no codec and its port has to be connected by hand. Results there
  differ from apps (E-AC3 Pass Through showed PCM at the receiver); test in an app.

## The soundbar (S80TR)

- It reports the format it receives over LG's local control protocol (TCP 9741, AES with the fixed
  key and IV of the temescal library): `SPK_LIST_VIEW_INFO` → `s_audio_source`.
- What it shows is not a check of the sound: a bitstream that reached it as PCM was sometimes still
  shown as DTS, and in a failing and a working resume the TV's routing
  (`/proc/lgtv-driver/audio/sndout`) and module graph were the same (2026-12-09). Only a microphone
  tells.
- It plays `dts9624.mkv`, a synthetic DTS-HD HRA test vector (six full-scale noise frames in a
  loop), as clicks in passthrough.

## The TV's microphone and capture devices

- ALSA card 1 device 0, "WoV PDM Mic", is the only physical microphone: two channels, 8–48 kHz,
  S24/S32, raw (no echo cancelling in the kernel driver `lgsic_pdm.c`), in the TV's bottom edge.
  Its level is very low (content at soundbar volume 5 peaks about -70 dBFS over a noise floor of
  -117 dBFS, high-frequency noise dominating); judged against its own noise floor it hears the
  soundbar's multichannel output (LG's E-AC3 at +17 dB), but not stereo PCM from the soundbar, LG's
  own included (2026-12-11).
- Card 1's other capture devices are internal taps: `MixerCapture` (`hw:1,2`, S32 48 kHz; asks for
  2–8 channels but gives a stereo downmix of the TV's mixer) records decoded sound digitally (about
  -11 dBFS for the 5.1 tone clip): it tells whether the mixer got sound, not what reaches the
  soundbar, and a bitstream does not pass the mixer. `SoundEngineCapture` (`hw:1,3`) gave an I/O
  error with nothing playing; `SpeakerFeedback` and `BluetoothCapture` are untried (2026-12-11).

## Other

- Homebrew Channel's failsafe mode: its startup script sets a flag
  (`/var/luna/preferences/webosbrew_failsafe`) before the boot hooks and clears it 10 s after them;
  a boot that finds the flag starts a root telnet on port 23 and neither SSH nor the boot hooks,
  and clears the flag about 15 s in. Booted so on purpose (flag set, then a reboot; 3 times on
  2026-12-14), the TV answered ping and its control port 3001 while port 22 was closed, telnet
  opened about 25 s after the reboot, the home screen (`com.webos.app.home`) was in the foreground
  and lit the screen again after a single `turnOffScreen`. A reboot once the flag was gone brought a
  normal boot with SSH.
- The TV left without SSH on 2026-12-13 (ping and port 3001 answering, port 22 refused, the screen
  lit) had been put into standby about 8 s after its boot hooks finished, inside that flag's window,
  and woken about 40 s later: the failsafe mode's signature (telnet was not checked then). Standby
  28 s to 2 minutes after a boot with the flag gone, and a wake 25–50 s later, gave a normal boot
  with SSH 4 times out of 4 (2026-12-14). The TV stops answering ping and port 3001 about 11 s after
  `powerOff` (reason `remoteKey`), in Active Standby.
- The failsafe telnet's shell took command lines of about 500 characters and hung on lines of 1000
  (2026-12-14).
- `luna-send -n 1` printed nothing on this TV; `luna-send -i`, read until the first reply and then
  killed, works (the test scripts do so).

## Related work

- Kodi's webOS eARC passthrough ([xbmc/xbmc#30556](https://github.com/xbmc/xbmc/pull/30556)): Kodi
  plays the audio through its own `appsrc ! audiosink` on a mixer port, registers and reports under
  the Starfish media id (Starfish plays the video only, so nothing reports over it), sets the
  converter, reads the receiver's formats from `getARCState`, decodes when passthrough goes away.
  The link format (IEC 61937, big-endian) comes from it.
- [dts_restore_plus](https://github.com/josippapez/dts_restore_plus) (webOS 25): decoders inside
  LG's pipeline; for DTS-HD/TrueHD to a receiver it labels its carrier as 8-channel PCM and on most
  models needs a kernel module (`earc_route`) to force the bypass. It bind-mounts patched builds of
  LG's demuxer plugins (from the webOS 25 source) over LG's, gated by a table of verified stock
  hashes; the copies of LG's demuxers here follow that approach, from the webOS 26 source.
- [webos-lghd](https://github.com/File48/webos-lghd) (webOS 24): decodes TrueHD and DTS to
  multichannel PCM inside LG's pipeline; the plugin's FFmpeg decoding and the registry overlay
  derive from it.
- [native-jelly](https://github.com/sostk/native-jelly/pull/46) (webOS 6, native app): carries DTS
  inside LG's Dolby Digital Plus passthrough by replacing the ES renderer writes; TrueHD and full
  DTS-HD need a kernel module for an 8-channel link.
