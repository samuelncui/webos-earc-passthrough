/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * earcpass: Dolby TrueHD and DTS (core, DTS-HD HRA/MA, DTS:X) for LG webOS's own media pipeline,
 * which has no decoder for them. The element is plugged in as their audio decoder and works in
 * one of two modes, following the TV's sound settings as the TV does for its own formats:
 *   - bitstream, when the TV would pass a bitstream through itself (sound to the external device
 *     only, digital output Pass Through, eARC on);
 *   - multichannel PCM otherwise (WOW Orchestra, TV speakers, digital output Auto or PCM...),
 *     derived from webos-lghd (see "decoding to multichannel PCM" below).
 * A change of the settings away from passthrough during the playback switches to PCM at once (a
 * change to passthrough waits for the next playback), and bitstream also falls back to PCM if the
 * receiver does not take the format or eARC never switches.
 *
 * Bitstream: the frames are packed into IEC 61937 bursts (FFmpeg's spdif muxer, big-endian like
 * Kodi): TrueHD as MAT bursts, DTS as DTS-HD type IV bursts at 768 kHz, both on an 8-channel
 * 192 kHz link (the TV refuses to mark eARC as DTS; the receiver recognises DTS by its burst
 * headers). The link goes to LG's own audio sink as 8-channel 16-bit PCM at 192 kHz with Kodi's
 * description of it (es=true, codec-str=mat, ...; xbmc/xbmc#30556): the sink feeds it to its
 * renderer's bypass input, which in the DSP runs through a sample rate converter and lip sync to
 * the bypass module and from there to eARC when eARC is in its TrueHD mode. So
 *   - the element tells LG's pipeline the stream's mime type is "audio/x-truehd" (a media-info
 *     message), so the pipeline reports the codec to the audio service as "truehd" rather than
 *     as "true-hd" or "unknown", which the service takes for PCM;
 *   - the element sets the converter on the bypass path to pass 192 kHz, 8 channels, 16 bit
 *     through, as soon as the sink creates it and again whenever eARC has switched to TrueHD mode
 *     (the switch reroutes the output and resets it);
 *   - while eARC is not in TrueHD mode, the sink gets silence instead of bursts, which would play
 *     as noise.
 * The sink's thread checks eARC as the data reaches the sink: LG offers no event for the eARC
 * mode.
 *
 * LG builds its GStreamer without DTS, and its demuxers drop TrueHD and DTS tracks outside MKV;
 * copies of the components concerned, built from LG's webOS 26 source with DTS on
 * (scripts/build-lg-plugins.sh), hand them over.
 *
 * Log: /tmp/earcpass.log
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sound/asound.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <gst/gst.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>

#define PACKAGE "webos-earc-passthrough"
#ifndef PACKAGE_VERSION
#define PACKAGE_VERSION "0.0.0"
#endif
#define LOG_PATH "/tmp/earcpass.log"
#define CONTROL_DEVICE "/dev/snd/controlC0"
#define IPC_DEVICE "/dev/lg/audio_uimc"
#define EARC_OUTPUT_TYPE "Sndout EARC Outputtype"
#define EARC_ON_OFF "Sndout EARC OnOff"
#define SETTINGS_PATH "/media/developer/earcpass/earcpass.conf"

/* the bitstream link: IEC 61937 in 8 x 16-bit channels at 192 kHz (HBR) */
#define LINK_RATE 192000
#define LINK_CHANNELS 8
#define LINK_BPF (LINK_CHANNELS * 2)
#define LINK_BYTE_RATE ((guint64)LINK_RATE * LINK_BPF)
#define RECAPS_AFTER LINK_BYTE_RATE     /* 1 s of link at the sink without a bypass path */
#define RECAPS_MAX 2
#define DTSHD_RATE 768000
#define DTS_SUBSTREAM 0x64582025        /* DTS-HD substream sync word */
#define UNPACKED_MAX 4          /* DTS streams the link carries begin with at most a stray frame */

/* ------------------------------------------------------------------------------------------ */
/* log, settings, TV state                                                                    */
/* ------------------------------------------------------------------------------------------ */

static void
elog (const char *fmt, ...)
{
  FILE *f = fopen (LOG_PATH, "a");
  if (!f)
    return;
  struct timespec ts;
  clock_gettime (CLOCK_REALTIME, &ts);
  struct tm tm;
  localtime_r (&ts.tv_sec, &tm);
  fprintf (f, "%02d:%02d:%02d.%03ld [%d] ", tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000,
      (int) getpid ());
  va_list ap;
  va_start (ap, fmt);
  vfprintf (f, fmt, ap);
  va_end (ap);
  fputc ('\n', f);
  fclose (f);
}

/* read the first N values of the ALSA control NAME of card 0; FALSE if unreadable */
static gboolean
ctl_read (const char *name, long *v, int n)
{
  int fd = open (CONTROL_DEVICE, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return FALSE;
  struct snd_ctl_elem_value e;
  memset (&e, 0, sizeof e);
  e.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
  strncpy ((char *) e.id.name, name, sizeof e.id.name - 1);
  int r = ioctl (fd, SNDRV_CTL_IOCTL_ELEM_READ, &e);
  close (fd);
  if (r < 0)
    return FALSE;
  for (int i = 0; i < n; i++)
    v[i] = e.value.integer.value[i];
  return TRUE;
}

/* "Sndout EARC Outputtype" [?, codec, channels, 0, mixed]: the link carries the main output
 * unmixed as TrueHD (MAT) */
static gboolean
earc_truehd (void)
{
  long v[5];
  return ctl_read (EARC_OUTPUT_TYPE, v, 5) && v[1] == 6 && v[4] == 0;
}

/* the TV's sample rate converters: /proc/aaudio/instances/<uid> -> .../srcbin/... */
#define MAX_CONVERTERS 64
static guint
list_converters (guint32 * out)
{
  guint n = 0;
  DIR *d = opendir ("/proc/aaudio/instances");
  if (!d)
    return 0;
  struct dirent *e;
  char path[300], target[300];
  while ((e = readdir (d)) && n < MAX_CONVERTERS) {
    snprintf (path, sizeof path, "/proc/aaudio/instances/%s", e->d_name);
    ssize_t l = readlink (path, target, sizeof target - 1);
    if (l <= 0)
      continue;
    target[l] = 0;
    if (strstr (target, "/srcbin/"))
      out[n++] = (guint32) strtoul (e->d_name, NULL, 16);
  }
  closedir (d);
  return n;
}

/* set a converter to pass the link through untouched: 192 kHz, 8 channels, 16 bit in and out */
#define PCMCVT_SET_ALLFMT 0x50020020u
struct ipc_header
{
  uint32_t command, identifier, sender, action, option, target, event, length;
};
struct converter_message
{
  struct ipc_header header;
  uint32_t format[8];
};
struct ipc_request
{
  int32_t timeout;
  uint32_t length;
  uint64_t message;
};
#define UIMC_IPC_WRITE _IOW ('M', 2, struct ipc_request)

static void
configure_converter (guint32 uid)
{
  int fd = open (IPC_DEVICE, O_RDWR | O_CLOEXEC);
  if (fd < 0) {
    elog ("open %s: %s", IPC_DEVICE, strerror (errno));
    return;
  }
  struct converter_message m;
  memset (&m, 0, sizeof m);
  m.header.command = PCMCVT_SET_ALLFMT;
  m.header.action = 1;
  m.header.target = uid;
  m.header.length = sizeof m.format;
  uint32_t f[8] = { LINK_RATE, LINK_CHANNELS, 16, 0, 0, LINK_RATE, LINK_CHANNELS, 16 };
  memcpy (m.format, f, sizeof f);
  struct ipc_request r = {.timeout = 0,.length = sizeof m.format,.message = (uintptr_t) & m };
  if (ioctl (fd, UIMC_IPC_WRITE, &r) < 0)
    elog ("converter %08x: PCMCVT_SET_ALLFMT failed: %s", uid, strerror (errno));
  else
    elog ("converter %08x: set to %u Hz, %u channels, 16 bit", uid, LINK_RATE, LINK_CHANNELS);
  close (fd);
}

/* settings: KEY=value lines in SETTINGS_PATH; NULL if unset (g_free it) */
static gchar *
setting (const char *key)
{
  gchar *text = NULL, *value = NULL;
  if (!g_file_get_contents (SETTINGS_PATH, &text, NULL, NULL))
    return NULL;
  gchar **lines = g_strsplit (text, "\n", -1);
  gsize klen = strlen (key);
  for (gchar ** l = lines; *l && !value; l++) {
    gchar *s = g_strstrip (*l);
    if (s[0] != '#' && !strncmp (s, key, klen) && s[klen] == '=')
      value = g_strdup (g_strstrip (s + klen + 1));
  }
  g_strfreev (lines);
  g_free (text);
  return value;
}

/* in a luna-send process: die with the thread that started it, which waits for it or reads it for
 * as long as it runs, so only a crash of the pipeline process ends the thread first (and would
 * otherwise leave the process running); GLib closes the descriptors it would inherit */
static void
die_with_parent (gpointer unused)
{
  prctl (PR_SET_PDEATHSIG, SIGKILL);
}

/* luna-send -i URL PAYLOAD; logs and returns the first reply line (free with g_free; NULL if
 * none). -n 1 does not get through without a terminal, so the call is killed once it has
 * answered (or after 3 s). */
static gchar *
luna_call (const char *url, const char *payload)
{
  char *argv[] = { (char *) "luna-send", (char *) "-i", (char *) url, (char *) payload, NULL };
  GPid pid;
  int out = -1;
  if (!g_spawn_async_with_pipes (NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL
          | G_SPAWN_DO_NOT_REAP_CHILD, die_with_parent, NULL, &pid, NULL, &out, NULL, NULL)) {
    elog ("luna-send: cannot start");
    return NULL;
  }
  char buf[8192] = "";
  size_t len = 0;
  gint64 until = g_get_monotonic_time () + 3 * G_USEC_PER_SEC;
  fcntl (out, F_SETFL, O_NONBLOCK);
  while (len < sizeof buf - 1 && !memchr (buf, '\n', len) && g_get_monotonic_time () < until) {
    ssize_t n = read (out, buf + len, sizeof buf - 1 - len);
    if (n > 0)
      len += n;
    else if (n == 0)
      break;
    else
      g_usleep (20000);
    buf[len] = 0;
  }
  kill (pid, SIGKILL);          /* not SIGTERM: the child may inherit it blocked */
  waitpid (pid, NULL, 0);
  g_spawn_close_pid (pid);
  close (out);
  char *nl = strchr (buf, '\n');
  if (nl)
    *nl = 0;
  elog ("%s %s -> %.300s", url, payload, len ? buf : "(no reply)");
  return len ? g_strdup (buf) : NULL;
}

/* the value of KEY in a settings service reply, NULL if absent (g_free it) */
static gchar *
json_string (const char *reply, const char *key)
{
  gchar *pat = g_strdup_printf ("\"%s\":\"", key);
  const char *p = reply ? strstr (reply, pat) : NULL;
  gchar *v = NULL;
  if (p) {
    p += strlen (pat);
    const char *e = strchr (p, '"');
    if (e)
      v = g_strndup (p, e - p);
  }
  g_free (pat);
  return v;
}

#define SETTINGS_URL "luna://com.webos.settingsservice/getSystemSettings"
#define SETTINGS_QUERY "{\"category\":\"sound\",\"keys\":[\"soundOutput\",\"soundOutputDigital\"]"

/* Like the TV does for the formats it handles: bitstream when the sound goes to the external
 * device only (soundOutput external_arc, not WOW Orchestra / TV speakers / Bluetooth), the
 * digital output is Pass Through and the link is eARC (ARC cannot carry TrueHD or DTS-HD).
 * Otherwise decode: with Auto the TV re-encodes Dolby input to Dolby MAT itself (from PCM), with
 * PCM it wants PCM. */
static gboolean
bitstream_for (const char *output, const char *digital)
{
  long on = 0;
  gboolean earc = ctl_read (EARC_ON_OFF, &on, 1) && on == 1;
  gboolean b = !g_strcmp0 (output, "external_arc") && !g_strcmp0 (digital, "passThrough") && earc;
  elog ("sound output %s, digital %s, eARC %s: %s", output ? output : "?", digital ? digital : "?",
      earc ? "on" : "off", b ? "bitstream" : "decoding to PCM");
  return b;
}

/* Can the receiver take this stream as we send it? The TV's eARC capabilities
 * (arccontroller getARCState, as Kodi reads them): the TV switches eARC to its TrueHD mode only
 * if "TrueHD" is in its list (earcCapability); DTS rides on that link and the receiver must also
 * list DTS-HD or DTS:X among the formats it reports (advancedEarcCapability; the TV keeps DTS
 * off its own list). TRUE if the TV does not answer. */
static gboolean
receiver_takes (enum AVCodecID codec)
{
  gchar *r = luna_call ("luna://com.webos.service.arccontroller/getARCState", "{}");
  if (!r || !strstr (r, "earcCapability")) {
    g_free (r);
    return TRUE;
  }
  const char *list = strstr (r, "\"earcCapability\"");
  const char *end = list ? strchr (list, ']') : NULL;
  gboolean link = list && end && g_strstr_len (list, end - list, "\"TrueHD\"");
  const char *adv = strstr (r, "\"advancedEarcCapability\"");
  const char *adv_end = adv ? strchr (adv, ']') : NULL;
  gboolean dts = adv && adv_end && (g_strstr_len (adv, adv_end - adv, "DTSHD") ||
      g_strstr_len (adv, adv_end - adv, "DTSX"));
  gboolean ok = link && (codec != AV_CODEC_ID_DTS || dts);
  elog ("receiver: TrueHD link %s, DTS-HD %s: %s", link ? "yes" : "no", dts ? "yes" : "no",
      ok ? "bitstream possible" : "decoding");
  g_free (r);
  return ok;
}

/* ------------------------------------------------------------------------------------------ */
/* element                                                                                    */
/* ------------------------------------------------------------------------------------------ */

typedef struct
{
  GstElement parent;
  GstPad *sinkpad, *srcpad;

  enum AVCodecID codec;
  gboolean enabled;             /* passthrough not turned off in the settings file */
  gboolean bitstream;           /* the current mode */
  gint want;                    /* the mode the sound settings ask for: 1 bitstream, 0 decoding */
  gboolean fallback;            /* decode for the rest of the playback: eARC never took the
                                 * bitstream, or the link cannot carry the DTS */
  gboolean later;               /* passthrough became possible during the playback: logged */
  gboolean receiver_ok;         /* the receiver can take this stream as a bitstream */
  gboolean swap_clfe;
  gint direct;                  /* one frame per input buffer so far: -1 none seen yet */
  guint64 frames_in, frames_bad, bursts;
  long earc[5];                 /* last eARC output type logged */

  /* bitstream: IEC 61937 packing */
  AVCodecContext *pctx;
  AVCodecParserContext *parser;
  AVFormatContext *mux;
  AVPacket *pkt;
  GByteArray *link;             /* packed bytes not yet sent */
  GstClockTime base;            /* stream time of the first packed frame since start or flush */
  guint64 link_bytes;           /* link bytes sent since base */
  guint64 packets;              /* frames handed to the packer */
  guint unpacked;               /* DTS frames refused by the packer before the first one taken */
  gboolean silent;              /* the last eARC check found it out of TrueHD mode */
  gboolean reached;             /* eARC has been in TrueHD mode since bitstream mode began */
  gboolean caps_due;            /* the link's caps go out with its first buffer */
  guint64 mode_bytes;           /* link bytes sent since bitstream mode began */
  guint32 before[MAX_CONVERTERS];       /* the converters before the bitstream caps */
  guint n_before;

  /* decoding */
  AVCodecContext *dctx, *dpctx;
  AVCodecParserContext *dparser;
  AVFrame *frame;
  AVPacket *dpkt;
  GByteArray *out;              /* decoded PCM not yet sent */
  GstClockTime out_pts;         /* timestamp of the first sample in out */
  guint64 out_samples;
  gint out_rate;                /* rate of the samples in out */
  gint caps_rate;               /* rate of the decoding caps sent, 0 = none */
  gint64 next_check;            /* monotonic time of the next eARC check */

  /* LG's sink and pipeline */
  GstElement *sink;
  GstPad *sink_pad;
  gulong sink_probe;
  gboolean sink_multi_ch;       /* the sink's pcm-multi-ch before us, restored when we leave */
  gint toggle;                  /* sink thread: pcm-multi-ch for the next buffer, 1 off, 2 on again */
  gboolean sink_es;             /* sink thread: the sink's caps are the bitstream's */
  guint32 sink_conv;            /* sink thread: the bypass converter set since eARC's last switch */
  gint sink_state;              /* sink thread: what the gate did with the last buffer */
  guint64 sink_wait;            /* sink thread: link bytes silenced waiting for the bypass path */
  guint sink_recaps;            /* sink thread: caps asked for again since the last burst */
  gint recaps;                  /* sink thread sets, element thread takes: send the caps again */
  gint hold;                    /* element thread sets, sink thread clears: new input's caps
                                 * on their way */
  GstBin *top;
  gulong deep_added;
  gchar *stream_id;             /* the input's, from its stream-start */

  /* the settings thread: follows the sound settings */
  GThread *watcher;
  GMutex lock;
  gboolean running;
  GPid watcher_pid;
} GstEarcPass;

typedef struct
{
  GstElementClass parent_class;
} GstEarcPassClass;

GType gst_earc_pass_get_type (void);
G_DEFINE_TYPE (GstEarcPass, gst_earc_pass, GST_TYPE_ELEMENT);

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink", GST_PAD_SINK,
    GST_PAD_ALWAYS, GST_STATIC_CAPS ("audio/x-true-hd; audio/x-gst-fourcc-mlpa; audio/x-dts; "
        "audio/x-dtsh; audio/x-dtsl; audio/x-dtse; "
        "audio/x-unknown, codec-id=(string){ A_TRUEHD, A_DTS }"));

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src", GST_PAD_SRC,
    GST_PAD_ALWAYS, GST_STATIC_CAPS ("audio/x-raw, format=(string)S16LE, "
        "layout=(string)interleaved, rate=(int)192000, channels=(int)8; "
        "audio/x-raw, format=(string)S32LE, layout=(string)interleaved, "
        "rate=(int)[ 8000, 192000 ], channels=(int)8, channel-mask=(bitmask)0xc3f"));

/* log the eARC output type when it has changed */
static void
log_earc (GstEarcPass * self)
{
  long v[5];
  if (ctl_read (EARC_OUTPUT_TYPE, v, 5) && memcmp (v, self->earc, sizeof v)) {
    elog ("eARC output type %ld,%ld,%ld,%ld,%ld", v[0], v[1], v[2], v[3], v[4]);
    memcpy (self->earc, v, sizeof v);
  }
}

/* ---- IEC 61937 packing (FFmpeg) ---- */

static int
mux_write (void *opaque, const uint8_t * buf, int size)
{
  GstEarcPass *self = opaque;
  g_byte_array_append (self->link, buf, size);
  return size;
}

static void
packer_free (GstEarcPass * self)
{
  if (self->mux) {
    if (self->mux->pb) {
      av_freep (&self->mux->pb->buffer);
      avio_context_free (&self->mux->pb);
    }
    avformat_free_context (self->mux);
    self->mux = NULL;
  }
  if (self->parser) {
    av_parser_close (self->parser);
    self->parser = NULL;
  }
  avcodec_free_context (&self->pctx);
  av_packet_free (&self->pkt);
  g_byte_array_set_size (self->link, 0);
  self->base = GST_CLOCK_TIME_NONE;
  self->link_bytes = 0;
  self->packets = 0;
  self->unpacked = 0;
}

static gboolean
packer_open (GstEarcPass * self)
{
  packer_free (self);
  self->parser = av_parser_init (self->codec);
  self->pctx = avcodec_alloc_context3 (NULL);
  self->pkt = av_packet_alloc ();
  if (!self->parser || !self->pctx || !self->pkt)
    goto fail;
  self->pctx->codec_id = self->codec;
  self->pctx->codec_type = AVMEDIA_TYPE_AUDIO;

  if (avformat_alloc_output_context2 (&self->mux, NULL, "spdif", NULL) < 0)
    goto fail;
  AVStream *st = avformat_new_stream (self->mux, NULL);
  if (!st)
    goto fail;
  st->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
  st->codecpar->codec_id = self->codec;
  st->codecpar->sample_rate = 48000;
  av_channel_layout_default (&st->codecpar->ch_layout, LINK_CHANNELS);
  av_opt_set (self->mux->priv_data, "spdif_flags", "be", 0);
  if (self->codec == AV_CODEC_ID_DTS)
    av_opt_set_int (self->mux->priv_data, "dtshd_rate", DTSHD_RATE, 0);
  unsigned char *iobuf = av_malloc (65536);
  if (!iobuf)
    goto fail;
  self->mux->pb = avio_alloc_context (iobuf, 65536, 1, self, NULL, mux_write, NULL);
  if (!self->mux->pb) {
    av_free (iobuf);
    goto fail;
  }
  if (avformat_write_header (self->mux, NULL) < 0)
    goto fail;
  return TRUE;
fail:
  elog ("could not set up the IEC 61937 packer");
  packer_free (self);
  return FALSE;
}

/* the size of a DTS frame's core when it has an extension substream, else 0 */
static gsize
dts_core_size (const guint8 * d, gsize size)
{
  if (size < 8 || GST_READ_UINT32_BE (d) != 0x7ffe8001)
    return 0;
  gsize core = ((((gsize) d[5] & 3) << 12) | (d[6] << 4) | (d[7] >> 4)) + 1;
  return core + 4 <= size && GST_READ_UINT32_BE (d + core) == DTS_SUBSTREAM ? core : 0;
}

/* pack one complete frame; the first frame the muxer accepts since a (re)start sets the base
 * timestamp (TrueHD needs a major sync first, DTS-HD may begin with a stray extension frame) */
static void
pack_frame (GstEarcPass * self, const guint8 * data, gsize size, GstClockTime pts)
{
  self->pkt->data = (uint8_t *) data;
  self->pkt->size = (int) size;
  self->pkt->stream_index = 0;
  self->pkt->pts = self->pkt->dts = (int64_t) self->packets++;
  int r = av_write_frame (self->mux, self->pkt);
  if (r < 0 && !GST_CLOCK_TIME_IS_VALID (self->base) && self->codec == AV_CODEC_ID_DTS)
    self->unpacked++;
  if (r < 0) {
    /* frames before the first one taken (TrueHD needs a major sync) are expected after a start
     * or seek; others are logged, up to 20 per playback */
    if (GST_CLOCK_TIME_IS_VALID (self->base) && self->frames_bad++ < 20) {
      char e[64];
      av_strerror (r, e, sizeof e);
      elog ("frame %" G_GUINT64_FORMAT " (%" G_GSIZE_FORMAT " bytes) not packed: %s",
          self->packets - 1, size, e);
    }
    return;
  }
  if (!GST_CLOCK_TIME_IS_VALID (self->base) && GST_CLOCK_TIME_IS_VALID (pts)) {
    self->base = pts;
    self->link_bytes = 0;
    elog ("first frame packed: frame %" G_GUINT64_FORMAT " (the ones before not taken), pts %"
        GST_TIME_FORMAT, self->packets - 1, GST_TIME_ARGS (pts));
  }
}

/* does one input buffer hold exactly one frame? LG's MKV and MP4 demuxers deliver a TrueHD access
 * unit, or a DTS-HD core frame with its extension, per buffer, and so mostly does a Blu-ray M2TS
 * for TrueHD. Other input goes through FFmpeg's parsers: a DTS core frame alone may be followed by
 * its extension in the next buffer (Blu-ray M2TS carries them in separate PES packets), and a PES
 * may hold several TrueHD access units. Every buffer is checked until one is not a single frame;
 * the parser takes over from that one, which begins at a frame boundary, until the next flush. */
static gboolean
whole_frame (enum AVCodecID codec, const guint8 * d, gsize size)
{
  if (size < 8)
    return FALSE;
  if (codec == AV_CODEC_ID_TRUEHD)      /* access unit length, in 16-bit words */
    return (gsize) ((((d[0] & 0x0f) << 8) | d[1]) * 2) == size;
  return dts_core_size (d, size) != 0;
}

typedef void (*FrameFunc) (GstEarcPass * self, const guint8 * data, gsize size, GstClockTime pts);

/* split DATA (NULL to drain) into frames with PARSER and hand them to FUNC, each with the
 * timestamp of the buffer it began in (the parser returns a frame once the next one begins), or
 * PTS when that buffer had none or the frame began after the first one in it */
static void
split (GstEarcPass * self, AVCodecParserContext * parser, AVCodecContext * pctx, FrameFunc func,
    const guint8 * data, gsize size, GstClockTime pts)
{
  gboolean drain = data == NULL;
  if (!drain && self->direct) {
    func (self, data, size, pts);
    return;
  }
  while (drain || size > 0) {
    uint8_t *frame = NULL;
    int frame_size = 0;
    int used = av_parser_parse2 (parser, pctx, &frame, &frame_size, data, (int) size,
        GST_CLOCK_TIME_IS_VALID (pts) ? (int64_t) pts : AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (used < 0)
      break;
    if (!drain) {
      data += used;
      size -= used;
    }
    if (frame_size > 0)
      func (self, frame, frame_size, parser->pts != AV_NOPTS_VALUE ? (GstClockTime) parser->pts :
          pts);
    else if (drain || used == 0)
      break;
  }
}



/* ------------------------------------------------------------------------------------------ */
/* LG's sink, the DSP's converters, the codec report, the sound settings                      */
/* ------------------------------------------------------------------------------------------ */

/* Bitstream, in the sink's thread: a buffer goes through only while eARC is in TrueHD mode and
 * the bypass path's converter is set for it, else as silence (bursts outside that mode, or
 * through a converter not set, play as noise). Each switch of the eARC mode reroutes the output
 * and resets the converter, so it is set again after each return to TrueHD mode, once the module
 * graph shows the bypass path. Judged as each buffer reaches the sink: about a second of queue
 * lies between the element and the sink, so a judgement in the element's own thread came too
 * early for the buffers playing at that moment. After a change of input the queued link of the
 * old one is silenced too, until the new input's caps reach the sink: once eARC was back in
 * TrueHD mode after LG's own report, the receiver played a quarter second of the old track. */
static guint32 bypass_converter (void);

static void
gate (GstEarcPass * self, GstPadProbeInfo * info)
{
  static const char *why[] = { "bursts", "silence while eARC is out of TrueHD mode",
    "silence until the bypass path shows", "silence until the new input's caps"
  };
  gboolean earc = earc_truehd (), hold = g_atomic_int_get (&self->hold);
  if (!earc)
    self->sink_conv = 0;
  else if (!self->sink_conv && (self->sink_conv = bypass_converter ()))
    configure_converter (self->sink_conv);
  gint state = hold ? 3 : !earc ? 1 : !self->sink_conv ? 2 : 0;
  if (state != self->sink_state)
    elog ("at the sink: %s", why[state]);
  self->sink_state = state;
  /* no bypass path although eARC is in TrueHD mode: the sink did not set up its bypass input
   * (seen once in about fifty starts); after a second of link let the element send the caps
   * again, which makes the sink set up its inputs anew, at most RECAPS_MAX times in a row */
  if (state == 0)
    self->sink_recaps = 0;
  if (state != 2) {
    self->sink_wait = 0;
  } else {
    guint64 before = self->sink_wait;
    self->sink_wait += gst_buffer_get_size (GST_PAD_PROBE_INFO_BUFFER (info));
    if (before < RECAPS_AFTER && self->sink_wait >= RECAPS_AFTER
        && self->sink_recaps < RECAPS_MAX) {
      self->sink_recaps++;
      g_atomic_int_set (&self->recaps, 1);
      elog ("at the sink: no bypass path after a second of link: caps again (%u)",
          self->sink_recaps);
    }
  }
  if (state) {
    GstBuffer *b = gst_buffer_make_writable (GST_PAD_PROBE_INFO_BUFFER (info));
    gst_buffer_memset (b, 0, 0, gst_buffer_get_size (b));
    GST_PAD_PROBE_INFO_DATA (info) = b;
  }
}

/* What reaches LG's sink. With the first buffer after its caps the sink announces its inputs to
 * the renderer: with pcm-multi-ch off it also announces the bypass input (es, codec "mat", data
 * rate...), which the bitstream needs; with it on, only the PCM input. So after bitstream caps
 * (es=true) pcm-multi-ch is off for the first buffer and on again after it (Kodi's sequence);
 * it is followed here, in the sink's thread, because buffers sent before the caps may still be
 * queued in front of the sink. The sink may set its inputs up again after a flush, with the first
 * buffer it then renders: a seek while it holds its first buffer, paused (a player resuming at
 * its last position seeks before it plays), turned pcm-multi-ch on again before the sink had
 * announced the bypass input, and the bitstream played as PCM noise. So the sequence starts over
 * after each flush. */
static GstPadProbeReturn
sink_probe (GstPad * pad, GstPadProbeInfo * info, gpointer data)
{
  GstEarcPass *self = data;     /* held by the probe until it is removed */
  GstElement *sink = GST_PAD_PARENT (pad);
  if (info->type & (GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH)) {
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT (info);
    if (GST_EVENT_TYPE (ev) == GST_EVENT_CAPS) {
      GstCaps *caps;
      gboolean es = FALSE;
      gst_event_parse_caps (ev, &caps);
      gst_structure_get_boolean (gst_caps_get_structure (caps, 0), "es", &es);
      self->sink_es = es;
      self->toggle = es ? 1 : 0;
      if (!es)
        g_object_set (sink, "pcm-multi-ch", TRUE, NULL);
      self->sink_conv = 0;
      self->sink_state = 0;
      self->sink_wait = 0;
      g_atomic_int_set (&self->hold, 0);
    } else if (GST_EVENT_TYPE (ev) == GST_EVENT_FLUSH_STOP && self->sink_es) {
      self->toggle = 1;
      self->sink_conv = 0;
      self->sink_wait = 0;
    }
    return GST_PAD_PROBE_OK;
  }
  if (self->toggle == 1) {
    g_object_set (sink, "pcm-multi-ch", FALSE, NULL);
    self->toggle = 2;
    /* The sink has created its renderer's inputs and their converters with these caps: set the
     * bypass path's one now, before data runs through it (set only later, after eARC has
     * switched, the link reaches the receiver with its extension layers broken: Atmos and
     * DTS:X are lost, seen on the G6). The newest converter created since the caps is the
     * bypass path's (Kodi's choice); eARC's switch is followed by a check in the module graph. */
    guint32 now[MAX_CONVERTERS], newest = 0;
    guint n = list_converters (now);
    for (guint i = 0; i < n; i++) {
      gboolean old = FALSE;
      for (guint j = 0; j < self->n_before; j++)
        old |= now[i] == self->before[j];
      if (!old)
        newest = MAX (newest, now[i]);
    }
    if (newest)
      configure_converter (newest);
    else
      elog ("no converter created since the caps (%u before, %u now)", self->n_before, n);
  } else if (self->toggle == 2) {
    g_object_set (sink, "pcm-multi-ch", TRUE, NULL);
    self->toggle = 0;
  }
  if (self->sink_es)
    gate (self, info);
  return GST_PAD_PROBE_OK;
}

/* LG's sink of this pipeline, also when it is created after us: it gets pcm-multi-ch before it
 * opens (multichannel PCM when decoding; the bitstream needs it too, after the first buffer) and
 * the probe above. Its own value is put back when we leave it: LG's decoders, which may follow
 * us in the same playback (another audio track), pass AC-3/E-AC3 through with it off. */
static void
sink_found (GstEarcPass * self, GstElement * e)
{
  if (self->sink || strcmp (G_OBJECT_TYPE_NAME (e), "GstLgAudioRender") ||
      !g_object_class_find_property (G_OBJECT_GET_CLASS (e), "pcm-multi-ch"))
    return;
  g_object_get (e, "pcm-multi-ch", &self->sink_multi_ch, NULL);
  g_object_set (e, "pcm-multi-ch", TRUE, NULL);
  self->sink = gst_object_ref (e);
  self->sink_pad = gst_element_get_static_pad (e, "sink");
  if (self->sink_pad)
    self->sink_probe = gst_pad_add_probe (self->sink_pad, GST_PAD_PROBE_TYPE_BUFFER |
        GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH, sink_probe,
        gst_object_ref (self),
        gst_object_unref);
  elog ("LG sink %s: pcm-multi-ch set", GST_ELEMENT_NAME (e));
}

static void
sink_deep_added (GstBin * bin, GstBin * sub, GstElement * e, gpointer data)
{
  sink_found (data, e);
}

static void
sink_hook (GstEarcPass * self)
{
  if (self->top)
    return;
  GstObject *o = gst_object_ref (GST_OBJECT (self)), *p;
  while ((p = gst_object_get_parent (o))) {
    gst_object_unref (o);
    o = p;
  }
  if (!GST_IS_BIN (o) || o == GST_OBJECT (self)) {
    gst_object_unref (o);
    return;
  }
  self->top = GST_BIN (o);
  GstIterator *it = gst_bin_iterate_recurse (self->top);
  GValue v = G_VALUE_INIT;
  while (gst_iterator_next (it, &v) == GST_ITERATOR_OK) {
    sink_found (self, GST_ELEMENT (g_value_get_object (&v)));
    g_value_reset (&v);
  }
  g_value_unset (&v);
  gst_iterator_free (it);
  self->deep_added = g_signal_connect (self->top, "deep-element-added",
      G_CALLBACK (sink_deep_added), self);
}

static void
sink_unhook (GstEarcPass * self)
{
  if (self->sink_pad) {
    if (self->sink_probe)
      gst_pad_remove_probe (self->sink_pad, self->sink_probe);
    gst_object_unref (self->sink_pad);
    self->sink_pad = NULL;
    self->sink_probe = 0;
  }
  self->toggle = 0;
  self->sink_es = FALSE;
  self->sink_conv = 0;
  self->sink_state = 0;
  self->sink_wait = 0;
  self->sink_recaps = 0;
  g_atomic_int_set (&self->recaps, 0);
  g_atomic_int_set (&self->hold, 0);
  if (self->sink)
    g_object_set (self->sink, "pcm-multi-ch", self->sink_multi_ch, NULL);
  g_clear_object (&self->sink);
  if (self->top) {
    if (self->deep_added)
      g_signal_handler_disconnect (self->top, self->deep_added);
    self->deep_added = 0;
    gst_object_unref (self->top);
    self->top = NULL;
  }
}

/* the demuxers and parsers in this pipeline, by factory name ("qtdemux", ...; g_free it) */
static gchar *
demuxers (GstEarcPass * self)
{
  GString *names = g_string_new (NULL);
  if (!self->top)
    return g_string_free (names, FALSE);
  GstIterator *it = gst_bin_iterate_recurse (self->top);
  GValue v = G_VALUE_INIT;
  while (gst_iterator_next (it, &v) == GST_ITERATOR_OK) {
    GstElementFactory *f = gst_element_get_factory (GST_ELEMENT (g_value_get_object (&v)));
    const gchar *klass = f ? gst_element_factory_get_metadata (f, GST_ELEMENT_METADATA_KLASS) : NULL;
    if (klass && (strstr (klass, "Demux") || strstr (klass, "Parser")))
      g_string_append_printf (names, "%s%s", names->len ? ", " : "", GST_OBJECT_NAME (f));
    g_value_reset (&v);
  }
  g_value_unset (&v);
  gst_iterator_free (it);
  return g_string_free (names, FALSE);
}

/* A node of the DSP's module graph from its name in /proc/aaudio/dot_module_connection:
 * "srcbin_04260041_00000000377a6f92_out0" -> "srcbin_04260041", "shared_buf_<16 hex>" kept. */
static gchar *
graph_node (const char *name)
{
  gchar **t = g_strsplit (name, "_", -1);
  GString *k = g_string_new (NULL);
  for (gchar ** p = t; *p; p++) {
    if (k->len)
      g_string_append_c (k, '_');
    g_string_append (k, *p);
    gsize n = strlen (*p);
    if ((n == 8 || n == 16) && strspn (*p, "0123456789abcdef") == n)
      break;
  }
  g_strfreev (t);
  return g_string_free (k, FALSE);
}

static gboolean
leads_to_bypass (GHashTable * graph, const char *node, GHashTable * seen)
{
  if (g_str_has_prefix (node, "bypass_"))
    return TRUE;
  if (g_hash_table_contains (seen, node))
    return FALSE;
  g_hash_table_add (seen, (gpointer) node);
  GPtrArray *next = g_hash_table_lookup (graph, node);
  for (guint i = 0; next && i < next->len; i++)
    if (leads_to_bypass (graph, next->pdata[i], seen))
      return TRUE;
  return FALSE;
}

/* The sample rate converter on the way of LG's sink's bypass input to eARC: the converter
 * (srcbin) from which the module graph leads to the DSP's bypass module. 0 if none (the graph is
 * connected once eARC is in TrueHD mode). */
static guint32
bypass_converter (void)
{
  gchar *text = NULL;
  if (!g_file_get_contents ("/proc/aaudio/dot_module_connection", &text, NULL, NULL))
    return 0;
  GHashTable *graph = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
      (GDestroyNotify) g_ptr_array_unref);
  gchar **lines = g_strsplit (text, "\n", -1);
  for (gchar ** l = lines; *l; l++) {
    gchar *arrow = strstr (*l, " -> ");
    if (!arrow)
      continue;
    *arrow = 0;
    gchar *to = arrow + 4;
    to += strspn (to, " ");
    to[strcspn (to, " ;[")] = 0;
    gchar *a = graph_node (g_strstrip (*l)), *b = graph_node (to);
    GPtrArray *next = g_hash_table_lookup (graph, a);
    if (!next) {
      next = g_ptr_array_new_with_free_func (g_free);
      g_hash_table_insert (graph, a, next);
    } else {
      g_free (a);
    }
    g_ptr_array_add (next, b);
  }
  g_strfreev (lines);
  g_free (text);
  guint32 found = 0, uids[MAX_CONVERTERS];
  guint n = list_converters (uids);
  for (guint i = 0; i < n; i++) {
    gchar *node = g_strdup_printf ("srcbin_%08x", uids[i]);
    GHashTable *seen = g_hash_table_new (g_str_hash, g_str_equal);
    if (leads_to_bypass (graph, node, seen))
      found = MAX (found, uids[i]);
    g_hash_table_unref (seen);
    g_free (node);
  }
  g_hash_table_unref (graph);
  return found;
}

#define PCM_CH 8
#define PCM_INFO_CH 6

/* Follows the sound settings (a settings service subscription) and keeps self->want in step. */
static gpointer
watcher_thread (gpointer data)
{
  GstEarcPass *self = data;
  int out = -1;
  char *argv[] = { (char *) "luna-send", (char *) "-i", (char *) SETTINGS_URL,
    (char *) SETTINGS_QUERY ",\"subscribe\":true}", NULL
  };
  GPid pid;
  if (!g_spawn_async_with_pipes (NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL
          | G_SPAWN_DO_NOT_REAP_CHILD, die_with_parent, NULL, &pid, NULL, &out, NULL, NULL)) {
    elog ("settings subscription: cannot start luna-send");
    return NULL;
  }
  g_mutex_lock (&self->lock);
  self->watcher_pid = pid;
  gboolean running = self->running;
  g_mutex_unlock (&self->lock);
  if (!running)
    kill (pid, SIGKILL);
  gchar *output = NULL, *digital = NULL;
  GString *buf = g_string_new (NULL);
  char chunk[1024];
  ssize_t n;
  while ((n = read (out, chunk, sizeof chunk)) > 0) {
    g_string_append_len (buf, chunk, n);
    gchar *nl;
    while ((nl = strchr (buf->str, '\n'))) {
      *nl = 0;
      gchar *o = json_string (buf->str, "soundOutput"), *d = json_string (buf->str, "soundOutputDigital");
      if (o || d) {
        if (o) {
          g_free (output);
          output = o;
        }
        if (d) {
          g_free (digital);
          digital = d;
        }
        g_atomic_int_set (&self->want, bitstream_for (output, digital));
      }
      g_string_erase (buf, 0, nl - buf->str + 1);
    }
  }
  g_string_free (buf, TRUE);
  g_free (output);
  g_free (digital);
  close (out);
  g_mutex_lock (&self->lock);   /* no kill from watcher_stop once the pid may be reused */
  self->watcher_pid = 0;
  g_mutex_unlock (&self->lock);
  waitpid (pid, NULL, 0);
  g_spawn_close_pid (pid);
  return NULL;
}

/* the settings watcher, from the first output on, unless passthrough is turned off */
static void
watcher_start (GstEarcPass * self)
{
  if (self->watcher || !self->enabled)
    return;
  self->running = TRUE;
  self->watcher = g_thread_new ("earcpass-settings", watcher_thread, self);
}

static void
watcher_stop (GstEarcPass * self)
{
  if (!self->watcher)
    return;
  g_mutex_lock (&self->lock);
  self->running = FALSE;
  if (self->watcher_pid)
    kill (self->watcher_pid, SIGKILL);
  g_mutex_unlock (&self->lock);
  g_thread_join (self->watcher);
  self->watcher = NULL;
}

/* ------------------------------------------------------------------------------------------ */
/* decoding to multichannel PCM                                                               */
/* ------------------------------------------------------------------------------------------ */
/* Derived from gstlghdaudiodec.c of webos-lghd (https://github.com/File48/webos-lghd, commit
 * 727edc2, LGPL-2.1-or-later): FFmpeg decodes TrueHD (its own lossless 5.1 presentation when the
 * stream has one) and DTS (core and DTS-HD MA) to 8 x S32LE in the slot order LG's DSP takes
 * (FL FR FC LFE RL RR - -; 7.1 side channels fold into the rears at -3 dB), reported as 6-channel
 * PCM (LG's pipeline reports "true-hd", for which the audio service picks stereo). */

static void
decoder_free (GstEarcPass * self)
{
  if (self->dparser) {
    av_parser_close (self->dparser);
    self->dparser = NULL;
  }
  avcodec_free_context (&self->dpctx);
  avcodec_free_context (&self->dctx);
  av_frame_free (&self->frame);
  av_packet_free (&self->dpkt);
  g_byte_array_set_size (self->out, 0);
  self->out_samples = 0;
}

static gboolean
decoder_open (GstEarcPass * self)
{
  decoder_free (self);
  const AVCodec *codec = avcodec_find_decoder (self->codec);
  self->dctx = codec ? avcodec_alloc_context3 (codec) : NULL;
  self->frame = av_frame_alloc ();
  self->dpkt = av_packet_alloc ();
  self->dparser = av_parser_init (self->codec);
  self->dpctx = avcodec_alloc_context3 (NULL);
  if (!self->dctx || !self->frame || !self->dpkt || !self->dparser || !self->dpctx)
    goto fail;
  /* the stream's own 5.1 presentation, when it has one (TrueHD's 6-channel substream, the DTS core
   * without its 6.1/7.1 extension, DTS-HD MA's first channel set): the output is 5.1 */
  av_opt_set (self->dctx, "downmix", "5.1(side)", AV_OPT_SEARCH_CHILDREN);
  if (avcodec_open2 (self->dctx, codec, NULL) < 0)
    goto fail;
  self->dpctx->codec_id = self->codec;
  self->dpctx->codec_type = AVMEDIA_TYPE_AUDIO;
  return TRUE;
fail:
  elog ("could not open the %s decoder", self->codec == AV_CODEC_ID_DTS ? "DTS" : "TrueHD");
  decoder_free (self);
  return FALSE;
}

/* sample I of channel C as S32 */
static inline gint32
sample_at (const AVFrame * f, int c, int i, int nch)
{
  switch (f->format) {
    case AV_SAMPLE_FMT_S16:
      return ((gint32) ((const gint16 *) f->data[0])[i * nch + c]) << 16;
    case AV_SAMPLE_FMT_S16P:
      return ((gint32) ((const gint16 *) f->data[c])[i]) << 16;
    case AV_SAMPLE_FMT_S32:
      return ((const gint32 *) f->data[0])[i * nch + c];
    case AV_SAMPLE_FMT_S32P:
      return ((const gint32 *) f->data[c])[i];
    case AV_SAMPLE_FMT_FLT:
    case AV_SAMPLE_FMT_FLTP:{
      float x = f->format == AV_SAMPLE_FMT_FLT ?
          ((const float *) f->data[0])[i * nch + c] : ((const float *) f->data[c])[i];
      double d = (double) x * 2147483647.0;
      return (gint32) CLAMP (d, -2147483648.0, 2147483647.0);
    }
    default:
      return 0;
  }
}

/* append one decoded frame to self->out as 8 x S32LE in LG's slot order */
static void
convert_frame (GstEarcPass * self, const AVFrame * f)
{
  const AVChannelLayout *L = &f->ch_layout;
  int nch = L->nb_channels;
  int fl = av_channel_layout_index_from_channel (L, AV_CHAN_FRONT_LEFT);
  int fr = av_channel_layout_index_from_channel (L, AV_CHAN_FRONT_RIGHT);
  int fc = av_channel_layout_index_from_channel (L, AV_CHAN_FRONT_CENTER);
  int lfe = av_channel_layout_index_from_channel (L, AV_CHAN_LOW_FREQUENCY);
  int bl = av_channel_layout_index_from_channel (L, AV_CHAN_BACK_LEFT);
  int br = av_channel_layout_index_from_channel (L, AV_CHAN_BACK_RIGHT);
  int sl = av_channel_layout_index_from_channel (L, AV_CHAN_SIDE_LEFT);
  int sr = av_channel_layout_index_from_channel (L, AV_CHAN_SIDE_RIGHT);
  /* G6: WAV order (FL FR FC LFE); some older models swap centre and LFE (EARCPASS_SWAP_CLFE) */
  int slot_c = self->swap_clfe ? 3 : 2, slot_lfe = self->swap_clfe ? 2 : 3;
  if (L->order != AV_CHANNEL_ORDER_NATIVE && L->order != AV_CHANNEL_ORDER_CUSTOM) {
    fl = nch > 0 ? 0 : -1;
    fr = nch > 1 ? 1 : -1;
    fc = nch > 2 ? 2 : -1;
    lfe = nch > 3 ? 3 : -1;
    bl = nch > 4 ? 4 : -1;
    br = nch > 5 ? 5 : -1;
    sl = sr = -1;
  }
  if (nch == 1 && fc < 0)
    fc = 0;
  guint old = self->out->len;
  g_byte_array_set_size (self->out, old + f->nb_samples * PCM_CH * 4);
  gint32 *dst = (gint32 *) (self->out->data + old);
  for (int i = 0; i < f->nb_samples; i++, dst += PCM_CH) {
    memset (dst, 0, PCM_CH * 4);
    if (fl >= 0)
      dst[0] = sample_at (f, fl, i, nch);
    if (fr >= 0)
      dst[1] = sample_at (f, fr, i, nch);
    if (fc >= 0)
      dst[slot_c] = sample_at (f, fc, i, nch);
    if (lfe >= 0)
      dst[slot_lfe] = sample_at (f, lfe, i, nch);
    if (bl >= 0 && br >= 0 && sl >= 0 && sr >= 0) {
      dst[4] = (gint32) CLAMP (((gint64) sample_at (f, bl, i, nch) + sample_at (f, sl, i, nch)) *
          46341 / 65536, G_MININT32, G_MAXINT32);
      dst[5] = (gint32) CLAMP (((gint64) sample_at (f, br, i, nch) + sample_at (f, sr, i, nch)) *
          46341 / 65536, G_MININT32, G_MAXINT32);
    } else {
      dst[4] = bl >= 0 ? sample_at (f, bl, i, nch) : sl >= 0 ? sample_at (f, sl, i, nch) : 0;
      dst[5] = br >= 0 ? sample_at (f, br, i, nch) : sr >= 0 ? sample_at (f, sr, i, nch) : 0;
    }
  }
}

/* decode one frame (NULL to drain) into self->out; the first samples there take PTS */
static void
decode_frame (GstEarcPass * self, const guint8 * data, gsize size, GstClockTime pts)
{
  self->dpkt->data = (uint8_t *) data;
  self->dpkt->size = (int) size;
  if (avcodec_send_packet (self->dctx, data ? self->dpkt : NULL) < 0)
    self->frames_bad++;
  while (avcodec_receive_frame (self->dctx, self->frame) >= 0) {
    int rate = self->frame->sample_rate;
    if (rate > 0 && (!self->out->len || rate == self->out_rate)) {
      if (!self->out->len) {
        self->out_pts = pts;
        self->out_rate = rate;
      }
      convert_frame (self, self->frame);
      self->out_samples += self->frame->nb_samples;
    }
    av_frame_unref (self->frame);
  }
}



/* ------------------------------------------------------------------------------------------ */
/* output                                                                                     */
/* ------------------------------------------------------------------------------------------ */

#define FALLBACK_AFTER (4 * LINK_BYTE_RATE)    /* 4 s of link sent */

/* bitstream: the link as 8-channel 16-bit PCM at 192 kHz, with Kodi's description of it (LG's
 * sink then feeds it to its renderer's bypass input); decoding: 8-channel PCM at RATE */
static gboolean
send_caps (GstEarcPass * self, int rate)
{
  GstCaps *caps;
  if (self->bitstream)
    caps = gst_caps_new_simple ("audio/x-raw", "format", G_TYPE_STRING, "S16LE",
        "acmod", G_TYPE_UINT, 0, "es", G_TYPE_BOOLEAN, TRUE, "codec-str", G_TYPE_STRING, "mat",
        "clock-x4", G_TYPE_BOOLEAN, TRUE, "data-rate", G_TYPE_INT, LINK_RATE,
        "data-channels", G_TYPE_INT, LINK_CHANNELS, "data-bps", G_TYPE_INT, 16,
        "layout", G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, LINK_RATE,
        "channels", G_TYPE_INT, LINK_CHANNELS, "channel-mask", GST_TYPE_BITMASK, (guint64) 0xc3f,
        NULL);
  else
    caps = gst_caps_new_simple ("audio/x-raw", "format", G_TYPE_STRING, "S32LE",
        "layout", G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, rate,
        "channels", G_TYPE_INT, PCM_CH, "channel-mask", GST_TYPE_BITMASK, (guint64) 0xc3f, NULL);
  gboolean ok = gst_pad_push_event (self->srcpad, gst_event_new_caps (caps));
  gst_caps_unref (caps);
  self->caps_rate = ok && !self->bitstream ? rate : 0;
  if (!ok)
    elog ("LG's sink refused the caps");
  return ok;
}

/* LG's pipeline reports the codec of a track to the audio service, which sets the eARC output by
 * it, as the track's mime type minus "audio/x-": "true-hd" for TrueHD and "unknown" for DTS in
 * MKV, both taken for PCM (stereo). A "media-info" message with the input's stream id and a
 * "mime-type" sets the mime type it goes by (libpf, Pipeline::handleGstMediaInfoAudio), and the
 * pipeline reports again: "truehd" (the DTS link goes as MAT too) or 6-channel "pcm". It reports
 * the same again whenever it reconnects its audio (a resume). */
static void
post_media_info (GstEarcPass * self, gboolean bitstream)
{
  const char *mime = bitstream ? "audio/x-truehd" : "audio/x-pcm";
  if (!self->stream_id) {
    elog ("media-info: no stream id");
    return;
  }
  GstStructure *s = gst_structure_new ("media-info", "stream-id", G_TYPE_STRING, self->stream_id,
      "type", G_TYPE_INT, 0, "mime-type", G_TYPE_STRING, mime, NULL);
  if (!bitstream)
    gst_structure_set (s, "channels", G_TYPE_INT, PCM_INFO_CH, NULL);
  elog ("media-info %s for %s", mime, self->stream_id);
  gst_element_post_message (GST_ELEMENT (self), gst_message_new_application (GST_OBJECT (self), s));
}

/* Set the element up for MODE (bitstream or decoding): packer or decoder, caps. Used at the
 * start and when the sound settings change or eARC never takes the bitstream. */
static gboolean
set_mode (GstEarcPass * self, gboolean bitstream, const char *why)
{
  elog ("%s mode (%s)", bitstream ? "bitstream" : "decoding", why);
  post_media_info (self, bitstream);
  self->bitstream = bitstream;
  self->direct = -1;
  self->silent = FALSE;
  self->reached = FALSE;
  self->mode_bytes = 0;
  self->next_check = 0;
  if (bitstream) {
    decoder_free (self);
    if (!packer_open (self))
      return FALSE;
  } else {
    packer_free (self);
    if (!decoder_open (self))
      return FALSE;
  }
  /* Caps go out with the first buffer of the mode, never two without data between them: LG's sink
   * reopens its renderer for new caps and crashes the pipeline on a second set before any data
   * (null module in aud_module_new_output). Until a frame is packed the stream may still turn out
   * to be one the link cannot carry (DTS Express); the decoder gives the real rate only with its
   * first frame (push_pcm sends the decoding caps then). A new input in bitstream mode (a change
   * between TrueHD and DTS tracks) sends them again: the sink reopens its renderer, and the
   * receiver switches to the new format only then (without it, it stayed on Dolby for DTS). */
  self->caps_due = bitstream;
  return TRUE;
}

/* decoding: the PCM collected in self->out, as one buffer; every 0.25 s, the eARC output type in
 * the log when it has changed */
static GstFlowReturn
push_pcm (GstEarcPass * self)
{
  if (!self->out->len)
    return GST_FLOW_OK;
  if (self->out_rate != self->caps_rate && !send_caps (self, self->out_rate)) {
    g_byte_array_set_size (self->out, 0);
    self->out_samples = 0;
    return GST_FLOW_NOT_NEGOTIATED;
  }
  GstBuffer *b = gst_buffer_new_allocate (NULL, self->out->len, NULL);
  gst_buffer_fill (b, 0, self->out->data, self->out->len);
  GST_BUFFER_PTS (b) = self->out_pts;
  GST_BUFFER_DURATION (b) = gst_util_uint64_scale (self->out_samples, GST_SECOND, self->out_rate);
  g_byte_array_set_size (self->out, 0);
  self->out_samples = 0;
  watcher_start (self);
  gint64 now = g_get_monotonic_time ();
  if (now >= self->next_check) {
    log_earc (self);
    self->next_check = now + G_USEC_PER_SEC / 4;
  }
  return gst_pad_push (self->srcpad, b);
}

/* bitstream: the whole link frames collected in self->link, as one buffer (gate() silences them
 * at the sink until they can reach the receiver); decoding instead if eARC has not taken the bitstream within 4 s of it sent
 * (counted in link data, not on the clock: the time the sink waits for the playback to start,
 * while the player buffers, does not count) */
static GstFlowReturn
push_link (GstEarcPass * self)
{
  guint n = self->link->len - self->link->len % LINK_BPF;
  if (!n || !GST_CLOCK_TIME_IS_VALID (self->base))
    return GST_FLOW_OK;
  if (g_atomic_int_compare_and_exchange (&self->recaps, 1, 0))
    self->caps_due = TRUE;
  if (self->caps_due) {
    /* the converters before the caps: the sink creates the link's with the first buffer after
     * them (the probe takes the newest one since) */
    self->n_before = list_converters (self->before);
    if (!send_caps (self, LINK_RATE))
      return GST_FLOW_NOT_NEGOTIATED;
    self->caps_due = FALSE;
  }
  watcher_start (self);
  gboolean earc = earc_truehd ();
  if (earc != !self->silent || !self->bursts) {
    elog ("%s", earc ? "eARC in TrueHD mode" : "eARC not in TrueHD mode");
    log_earc (self);
  }
  self->reached |= earc;
  self->silent = !earc;
  if (!self->reached && self->mode_bytes >= FALLBACK_AFTER) {
    self->fallback = TRUE;
    g_byte_array_set_size (self->link, 0);
    return set_mode (self, FALSE, "eARC did not switch to TrueHD mode") ? GST_FLOW_OK :
        GST_FLOW_NOT_NEGOTIATED;
  }
  GstBuffer *b = gst_buffer_new_allocate (NULL, n, NULL);
  gst_buffer_fill (b, 0, self->link->data, n);
  GST_BUFFER_PTS (b) = self->base + gst_util_uint64_scale (self->link_bytes, GST_SECOND,
      LINK_BYTE_RATE);
  GST_BUFFER_DURATION (b) = gst_util_uint64_scale (n, GST_SECOND, LINK_BYTE_RATE);
  if (self->link_bytes == 0)
    GST_BUFFER_FLAG_SET (b, GST_BUFFER_FLAG_DISCONT);
  self->link_bytes += n;
  self->mode_bytes += n;
  g_byte_array_remove_range (self->link, 0, n);
  self->bursts++;
  return gst_pad_push (self->srcpad, b);
}

/* ---- data flow ---- */

static GstFlowReturn
chain (GstPad * pad, GstObject * parent, GstBuffer * buf)
{
  GstEarcPass *self = (GstEarcPass *) parent;
  if (!gst_buffer_get_size (buf)) {     /* nothing to parse; empty data would drain FFmpeg */
    gst_buffer_unref (buf);
    return GST_FLOW_OK;
  }
  /* The sound settings changed: away from passthrough, decode at once. Towards it, from the next
   * playback: in the middle of one the link does not reach the receiver, which gets PCM, however
   * LG's sink is asked (seen on the G6 with new caps, with caps marked restart=true, and with the
   * converter on the bypass path set as early as the sink creates it). */
  gboolean want = g_atomic_int_get (&self->want) && self->receiver_ok && !self->fallback;
  if (self->bitstream && !want && !set_mode (self, FALSE, "the sound settings changed")) {
    gst_buffer_unref (buf);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  if (!self->bitstream && want && !self->later) {
    elog ("the sound settings now allow passthrough: from the next playback");
    self->later = TRUE;
  }
  if (self->bitstream ? !self->mux : !self->dctx) {
    gst_buffer_unref (buf);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  GstClockTime pts = GST_BUFFER_PTS (buf);
  GstMapInfo map;
  gboolean ok = TRUE;
  if (gst_buffer_map (buf, &map, GST_MAP_READ)) {
    if (map.size) {
      const guint8 *data = map.data;
      gsize size = map.size;
      if (self->direct)         /* from the first buffer that is not one frame on: the parser */
        self->direct = whole_frame (self->codec, data, size);
      if (self->bitstream) {
        split (self, self->parser, self->pctx, pack_frame, data, size, pts);
        avio_flush (self->mux->pb);
        /* DTS the link cannot carry: decode, from this buffer on. DTS-HD type IV bursts carry
         * DTS with its core, 16-bit big-endian, at 48 kHz or a multiple: not DTS Express (no
         * core), 14-bit or little-endian DTS (DTS CDs), or DTS at 44.1 kHz. */
        if (self->unpacked >= UNPACKED_MAX) {
          self->fallback = TRUE;
          ok = set_mode (self, FALSE, "DTS the link cannot carry: DTS Express, DTS CD or 44.1 kHz");
          if (ok) {
            self->direct = whole_frame (self->codec, data, size);
            split (self, self->dparser, self->dpctx, decode_frame, data, size, pts);
          }
        }
      } else {
        split (self, self->dparser, self->dpctx, decode_frame, data, size, pts);
      }
      self->frames_in++;
    }
    gst_buffer_unmap (buf, &map);
  }
  gst_buffer_unref (buf);
  if (!ok)
    return GST_FLOW_NOT_NEGOTIATED;
  return self->bitstream ? push_link (self) : push_pcm (self);
}

static void
drain (GstEarcPass * self)
{
  if (self->mux) {
    split (self, self->parser, self->pctx, pack_frame, NULL, 0, GST_CLOCK_TIME_NONE);
    avio_flush (self->mux->pb);
    push_link (self);
  }
  if (self->dctx) {
    split (self, self->dparser, self->dpctx, decode_frame, NULL, 0, GST_CLOCK_TIME_NONE);
    decode_frame (self, NULL, 0, GST_CLOCK_TIME_NONE);
    push_pcm (self);
  }
}

static gboolean
sink_event (GstPad * pad, GstObject * parent, GstEvent * event)
{
  GstEarcPass *self = (GstEarcPass *) parent;
  switch (GST_EVENT_TYPE (event)) {
    case GST_EVENT_CAPS:{
      GstCaps *caps;
      gst_event_parse_caps (event, &caps);
      GstStructure *s = gst_caps_get_structure (caps, 0);
      const gchar *id = gst_structure_get_string (s, "codec-id");
      const gchar *name = gst_structure_get_name (s);
      gboolean dts = g_str_has_prefix (name, "audio/x-dts") || (id && !strcmp (id, "A_DTS"));
      gchar *str = gst_caps_to_string (caps), *from = demuxers (self);
      elog ("earcpass %s: input %s, from %s", PACKAGE_VERSION, str, from[0] ? from : "?");
      g_free (str);
      g_free (from);
      self->codec = dts ? AV_CODEC_ID_DTS : AV_CODEC_ID_TRUEHD;
      gst_event_unref (event);
      self->receiver_ok = receiver_takes (self->codec);
      /* The bitstream begins with the playback only (see chain), not when this element comes in
       * during one, after another decoder has fed the sink (a change of audio track), or when the
       * input changes in decoding mode. A change of track in bitstream mode stays in it. */
      gboolean first = !self->mux && !self->dctx;
      gboolean underway = first ? self->sink_pad && gst_pad_has_current_caps (self->sink_pad) :
          !self->bitstream;
      gboolean want = g_atomic_int_get (&self->want) && self->receiver_ok && !self->fallback;
      if (want && underway && !self->later) {
        elog ("the playback is under way: decoding, passthrough from the next playback");
        self->later = TRUE;
      }
      /* the old input's link still queued in front of the sink is silenced until these caps
       * get there (gate) */
      if (!first && self->bitstream)
        g_atomic_int_set (&self->hold, 1);
      return set_mode (self, want && !underway, first ? "start" : "new input");
    }
    case GST_EVENT_STREAM_START:{
      const gchar *sid;
      gst_event_parse_stream_start (event, &sid);
      g_free (self->stream_id);
      self->stream_id = g_strdup (sid);
      break;
    }
    case GST_EVENT_FLUSH_STOP:
      if (self->dctx) {
        avcodec_flush_buffers (self->dctx);
        av_parser_close (self->dparser);
        self->dparser = av_parser_init (self->codec);
        g_byte_array_set_size (self->out, 0);
        self->out_samples = 0;
      }
      if (self->mux)
        packer_open (self);
      self->direct = -1;
      break;
    case GST_EVENT_EOS:
      drain (self);
      elog ("end of stream: %" G_GUINT64_FORMAT " buffers, %" G_GUINT64_FORMAT " frames not "
          "taken, %" G_GUINT64_FORMAT " link buffers", self->frames_in, self->frames_bad,
          self->bursts);
      break;
    default:
      break;
  }
  return gst_pad_event_default (pad, parent, event);
}

static void
stop (GstEarcPass * self)
{
  watcher_stop (self);
  sink_unhook (self);
  packer_free (self);
  decoder_free (self);
  self->caps_rate = 0;
  self->silent = FALSE;
  self->fallback = FALSE;
  self->later = FALSE;
}

static GstStateChangeReturn
change_state (GstElement * element, GstStateChange transition)
{
  GstEarcPass *self = (GstEarcPass *) element;
  if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
    /* EARCPASS_PASSTHROUGH=0 always decodes */
    gchar *pt = setting ("EARCPASS_PASSTHROUGH");
    self->enabled = !pt || strcmp (pt, "0");
    g_free (pt);
    if (self->enabled) {
      gchar *r = luna_call (SETTINGS_URL, SETTINGS_QUERY "}");
      gchar *o = json_string (r, "soundOutput"), *d = json_string (r, "soundOutputDigital");
      g_atomic_int_set (&self->want, bitstream_for (o, d));
      g_free (o);
      g_free (d);
      g_free (r);
    } else {
      g_atomic_int_set (&self->want, FALSE);
      elog ("passthrough disabled (EARCPASS_PASSTHROUGH=0): decoding to PCM");
    }
    gchar *swap = setting ("EARCPASS_SWAP_CLFE");
    self->swap_clfe = swap && !strcmp (swap, "1");
    g_free (swap);
    memset (self->earc, 0xff, sizeof self->earc);
  }
  /* LG's sink needs pcm-multi-ch before it opens, so watch for it from the start */
  if (transition == GST_STATE_CHANGE_NULL_TO_READY || transition == GST_STATE_CHANGE_READY_TO_PAUSED)
    sink_hook (self);
  GstStateChangeReturn ret = GST_ELEMENT_CLASS (gst_earc_pass_parent_class)->change_state (element,
      transition);
  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY) {
    elog ("stopped: %" G_GUINT64_FORMAT " buffers, %" G_GUINT64_FORMAT " frames not taken, %"
        G_GUINT64_FORMAT " link buffers", self->frames_in, self->frames_bad, self->bursts);
    log_earc (self);
    stop (self);
    self->bursts = self->frames_in = self->frames_bad = 0;
  }
  /* also when it never got to PAUSED: the hook holds the top-level bin, which holds us */
  if (transition == GST_STATE_CHANGE_READY_TO_NULL)
    sink_unhook (self);
  return ret;
}

static void
finalize (GObject * object)
{
  GstEarcPass *self = (GstEarcPass *) object;
  stop (self);
  g_byte_array_unref (self->link);
  g_byte_array_unref (self->out);
  g_free (self->stream_id);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (gst_earc_pass_parent_class)->finalize (object);
}

static void
gst_earc_pass_init (GstEarcPass * self)
{
  self->sinkpad = gst_pad_new_from_static_template (&sink_template, "sink");
  gst_pad_set_chain_function (self->sinkpad, chain);
  gst_pad_set_event_function (self->sinkpad, sink_event);
  gst_element_add_pad (GST_ELEMENT (self), self->sinkpad);
  self->srcpad = gst_pad_new_from_static_template (&src_template, "src");
  gst_pad_use_fixed_caps (self->srcpad);
  gst_element_add_pad (GST_ELEMENT (self), self->srcpad);
  self->link = g_byte_array_new ();
  self->out = g_byte_array_new ();
  self->base = GST_CLOCK_TIME_NONE;
  self->direct = -1;
  g_mutex_init (&self->lock);
}

static void
gst_earc_pass_class_init (GstEarcPassClass * klass)
{
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  G_OBJECT_CLASS (klass)->finalize = finalize;
  element_class->change_state = change_state;
  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class, "TrueHD/DTS for LG webOS",
      "Codec/Decoder/Audio", "Passes TrueHD and DTS through to the eARC receiver as IEC 61937, "
      "or decodes them to multichannel PCM", "webos-earc-passthrough contributors");
}

static gboolean
plugin_init (GstPlugin * plugin)
{
  return gst_element_register (plugin, "earcpass", GST_RANK_PRIMARY + 20, gst_earc_pass_get_type ());
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR, GST_VERSION_MINOR, earcpass,
    "TrueHD/DTS passthrough and decoding for LG webOS", plugin_init, PACKAGE_VERSION, "GPL",
    PACKAGE, "https://github.com/samuelncui/webos-earc-passthrough")
