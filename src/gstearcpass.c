/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * earcpass: Dolby TrueHD and DTS (core, DTS-HD HRA/MA, DTS:X) for LG webOS's own media pipeline,
 * which has no decoder for them. The element is plugged in as their audio decoder and, when the
 * pipeline goes to READY, picks one of two modes from the TV's sound settings:
 *   - bitstream, when the TV would pass a bitstream through itself (sound to the external device
 *     only, digital output Pass Through, eARC on);
 *   - multichannel PCM otherwise (WOW Orchestra, TV speakers, digital output Auto or PCM...),
 *     derived from webos-lghd (see "decoding to multichannel PCM" below).
 *
 * Bitstream: the frames are packed into IEC 61937 bursts (FFmpeg's spdif muxer, big-endian like
 * Kodi): TrueHD as MAT bursts, DTS as DTS-HD type IV bursts at 768 kHz, both on an 8-channel
 * 192 kHz link (the TV refuses to mark eARC as DTS; the receiver recognises DTS by its burst
 * headers). The link goes to LG's own audio sink as 8-channel 16-bit PCM at 192 kHz, as Kodi
 * sends it (xbmc/xbmc#30556), and reaches the receiver untouched because
 *   - the element reports the stream as "truehd" to the audio service under the pipeline's id
 *     (as webos-lghd reports "pcm"; LG's pipeline itself reports "true-hd", which the service
 *     takes for PCM), so the service puts eARC in its TrueHD mode, where the main output goes out
 *     unmixed;
 *   - the sink's sample rate converter is set to pass 192 kHz, 8 channels, 16 bit through.
 * (LG's ES bypass, which its own decoders use for AC3/E-AC3, is not connected to eARC for TrueHD.)
 * While eARC is not in that mode, as before the first report, the sink gets silence instead of
 * bursts, which would play as noise.
 *
 * Log: /tmp/earcpass.log
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sound/asound.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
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
#define QUALITY_URL "luna://com.webos.service.audiooutput/quality/setQualityAttribute"

/* the bitstream link: IEC 61937 in 8 x 16-bit channels at 192 kHz (HBR) */
#define LINK_RATE 192000
#define LINK_CHANNELS 8
#define LINK_BPF (LINK_CHANNELS * 2)
#define LINK_BYTE_RATE ((guint64)LINK_RATE * LINK_BPF)
#define DTSHD_RATE 768000

extern char **environ;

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

/* luna-send -i URL PAYLOAD; logs and returns the first reply line (free with g_free; NULL if
 * none). -n 1 does not get through without a terminal, so the call is killed once it has
 * answered (or after 3 s). */
static gchar *
luna_call (const char *url, const char *payload)
{
  int p[2];
  if (pipe2 (p, O_CLOEXEC) < 0)
    return NULL;
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init (&fa);
  posix_spawn_file_actions_addopen (&fa, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2 (&fa, p[1], 1);
  posix_spawn_file_actions_adddup2 (&fa, p[1], 2);
  char *argv[] = { (char *) "luna-send", (char *) "-i", (char *) url, (char *) payload, NULL };
  pid_t pid;
  int r = posix_spawnp (&pid, "luna-send", &fa, NULL, argv, environ);
  posix_spawn_file_actions_destroy (&fa);
  close (p[1]);
  if (r != 0) {
    elog ("luna-send: %s", strerror (r));
    close (p[0]);
    return NULL;
  }
  char buf[512] = "";
  size_t len = 0;
  gint64 until = g_get_monotonic_time () + 3 * G_USEC_PER_SEC;
  fcntl (p[0], F_SETFL, O_NONBLOCK);
  while (len < sizeof buf - 1 && !memchr (buf, '\n', len) && g_get_monotonic_time () < until) {
    ssize_t n = read (p[0], buf + len, sizeof buf - 1 - len);
    if (n > 0)
      len += n;
    else if (n == 0)
      break;
    else
      g_usleep (20000);
    buf[len] = 0;
  }
  kill (pid, SIGTERM);
  waitpid (pid, NULL, 0);
  close (p[0]);
  char *nl = strchr (buf, '\n');
  if (nl)
    *nl = 0;
  elog ("%s %s -> %s", url, payload, len ? buf : "(no reply)");
  return len ? g_strdup (buf) : NULL;
}

/* Like the TV does for the formats it handles: the sound goes to the external device only
 * (soundOutput external_arc, not WOW Orchestra / TV speakers / Bluetooth), the digital output is
 * Pass Through, and the link is eARC (ARC cannot carry TrueHD or DTS-HD). Otherwise decode: with
 * Auto the TV re-encodes Dolby input to Dolby MAT itself (from PCM), with PCM it wants PCM. */
static gboolean
bitstream_wanted (void)
{
  gchar *r = luna_call ("luna://com.webos.settingsservice/getSystemSettings",
      "{\"category\":\"sound\",\"keys\":[\"soundOutput\",\"soundOutputDigital\"]}");
  gboolean external = r && strstr (r, "\"soundOutput\":\"external_arc\"");
  gboolean passthrough = r && strstr (r, "\"soundOutputDigital\":\"passThrough\"");
  long on = 0;
  gboolean earc = ctl_read (EARC_ON_OFF, &on, 1) && on == 1;
  g_free (r);
  elog ("sound output: external device only %s, digital Pass Through %s, eARC %s: %s",
      external ? "yes" : "no", passthrough ? "yes" : "no", earc ? "on" : "off",
      external && passthrough && earc ? "bitstream" : "decoding to PCM");
  return external && passthrough && earc;
}

/* ------------------------------------------------------------------------------------------ */
/* element                                                                                    */
/* ------------------------------------------------------------------------------------------ */

typedef struct
{
  GstElement parent;
  GstPad *sinkpad, *srcpad;

  enum AVCodecID codec;
  gboolean bitstream;           /* decided when going to READY, from the TV's sound settings */
  gboolean swap_clfe;
  gint direct;                  /* one frame per input buffer: -1 not known yet */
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
  gboolean silent;              /* the last link buffer went out as silence */

  /* bitstream: the sink's sample rate converter */
  guint32 converters[MAX_CONVERTERS];   /* those that existed before the sink's */
  guint n_converters;
  guint32 converter;            /* the sink's, 0 = not known yet */
  gint sink_buffers;            /* buffers seen at the sink's pad */
  GstPad *sink_pad;
  gulong sink_probe;

  /* decoding */
  AVCodecContext *dctx, *dpctx;
  AVCodecParserContext *dparser;
  AVFrame *frame;
  AVPacket *dpkt;
  GByteArray *out;              /* decoded PCM not yet sent */
  GstClockTime out_pts;         /* timestamp of the first sample in out */
  guint64 out_samples;
  gint out_rate;                /* rate of the samples in out */
  gint caps_rate;               /* rate of the caps sent, 0 = none */

  /* codec report to the audio service; LG's sink */
  GThread *report_thread;
  gint report_run;
  GstElement *sink;
  GstBin *top;
  gulong deep_added;
  gchar main_id[64];            /* LG's pipeline: id (from argv) and audio resource */
  gchar main_resource[16];
} GstEarcPass;

typedef struct
{
  GstElementClass parent_class;
} GstEarcPassClass;

GType gst_earc_pass_get_type (void);
G_DEFINE_TYPE (GstEarcPass, gst_earc_pass, GST_TYPE_ELEMENT);

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink", GST_PAD_SINK,
    GST_PAD_ALWAYS, GST_STATIC_CAPS ("audio/x-true-hd; audio/x-dts; "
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
  if (r < 0) {
    if (self->frames_bad++ < 10) {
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
    elog ("first frame packed: frame %" G_GUINT64_FORMAT ", pts %" GST_TIME_FORMAT,
        self->packets - 1, GST_TIME_ARGS (pts));
  }
}

/* does one input buffer hold exactly one frame? LG's demuxers deliver TrueHD access units and
 * DTS frames one per buffer; other sources go through FFmpeg's parsers */
static gboolean
whole_frame (enum AVCodecID codec, const guint8 * d, gsize size)
{
  if (size < 4)
    return FALSE;
  if (codec == AV_CODEC_ID_TRUEHD)      /* access unit length, in 16-bit words */
    return (gsize) ((((d[0] & 0x0f) << 8) | d[1]) * 2) == size;
  guint32 sync = GST_READ_UINT32_BE (d);
  return sync == 0x7ffe8001 || sync == 0xfe7f0180 || sync == 0x1fffe800 || sync == 0xff1f00e8 ||
      sync == 0x64582025;
}

typedef void (*FrameFunc) (GstEarcPass * self, const guint8 * data, gsize size, GstClockTime pts);

/* split DATA (NULL to drain) into frames with PARSER and hand them to FUNC */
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
        AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (used < 0)
      break;
    if (!drain) {
      data += used;
      size -= used;
    }
    if (frame_size > 0)
      func (self, frame, frame_size, pts);
    else if (drain || used == 0)
      break;
  }
}


/* ------------------------------------------------------------------------------------------ */
/* LG's sink, codec report                                                                    */
/* ------------------------------------------------------------------------------------------ */

/* Bitstream: the first buffers at LG's sink (Kodi's sequence). The sink has created its sample
 * rate converter: configure the newest converter that appeared since the snapshot taken before
 * the sink got its caps. pcm-multi-ch goes off for the first buffer and back on after it. */
static GstPadProbeReturn
sink_probe (GstPad * pad, GstPadProbeInfo * info, gpointer data)
{
  GstEarcPass *self = data;
  gint index = g_atomic_int_add (&self->sink_buffers, 1);
  if (index > 0) {
    g_object_set (self->sink, "pcm-multi-ch", TRUE, NULL);
    return GST_PAD_PROBE_REMOVE;
  }
  g_object_set (self->sink, "pcm-multi-ch", FALSE, NULL);
  guint32 now[MAX_CONVERTERS], newest = 0;
  guint n = list_converters (now), fresh = 0;
  for (guint i = 0; i < n; i++) {
    gboolean old = FALSE;
    for (guint j = 0; j < self->n_converters; j++)
      old |= now[i] == self->converters[j];
    if (!old) {
      fresh++;
      newest = MAX (newest, now[i]);
    }
  }
  elog ("%u new sample rate converter(s)", fresh);
  if (fresh)
    configure_converter (self->converter = newest);
  return GST_PAD_PROBE_OK;
}

/* LG's sink of this pipeline, also when it is created after us: it gets pcm-multi-ch (before it
 * opens), and in bitstream mode the probe above */
static void
sink_found (GstEarcPass * self, GstElement * e)
{
  if (self->sink || strcmp (G_OBJECT_TYPE_NAME (e), "GstLgAudioRender") ||
      !g_object_class_find_property (G_OBJECT_GET_CLASS (e), "pcm-multi-ch"))
    return;
  g_object_set (e, "pcm-multi-ch", TRUE, NULL);
  self->sink = gst_object_ref (e);
  if (self->bitstream) {
    self->sink_pad = gst_element_get_static_pad (e, "sink");
    self->sink_buffers = 0;
    if (self->sink_pad)
      self->sink_probe = gst_pad_add_probe (self->sink_pad, GST_PAD_PROBE_TYPE_BUFFER, sink_probe,
          self, NULL);
  }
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
  g_clear_object (&self->sink);
  if (self->top) {
    if (self->deep_added)
      g_signal_handler_disconnect (self->top, self->deep_added);
    self->deep_added = 0;
    gst_object_unref (self->top);
    self->top = NULL;
  }
}

/* LG's pipeline: its id (argv: -scom.webos.pipeline.<id>) and the audio resource of its sink */
static void
main_pipeline_info (GstEarcPass * self)
{
  gchar *buf = NULL;
  gsize len = 0;
  const char *key = "-scom.webos.pipeline.";
  if (g_file_get_contents ("/proc/self/cmdline", &buf, &len, NULL))
    for (gsize i = 0; i < len; i += strlen (buf + i) + 1)
      if (g_str_has_prefix (buf + i, key)) {
        g_strlcpy (self->main_id, buf + i + strlen (key), sizeof self->main_id);
        break;
      }
  g_free (buf);

  guint index = G_MAXUINT;
  if (self->sink)
    g_object_get (self->sink, "index", &index, NULL);
  g_snprintf (self->main_resource, sizeof self->main_resource, "ADEC%u", index < 8 ? index : 0);
  elog ("LG pipeline %s, its sink on %s", self->main_id[0] ? self->main_id : "?", self->main_resource);
}

#define PCM_CH 8
#define PCM_REPORT_CH 6

/* the codec of LG's pipeline, under its id: "truehd" (bitstream) or 6-channel "pcm" */
static void
report (GstEarcPass * self, const char *why)
{
  const char *codec = self->bitstream ? "truehd" : "pcm";
  gchar *a = g_strdup_printf ("{\"categoryType\":\"audioInputInfo\",\"requestType\":"
      "\"setAudioInputInfo\",\"activeState\":true,\"pipelineInfo\":{\"pipelineId\":\"%s\","
      "\"streamType\":\"umimedia\",\"contentType\":\"movie\",\"sourceType\":\"MEDIA\","
      "\"resource\":\"%s\",\"sourceAttribute\":\"MEDIA\",\"reset\":false,\"gameInfo\":"
      "{\"isGameMode\":false}},\"categoryInfo\":{\"codec\":\"%s\",\"channel\":%d,"
      "\"immersive\":\"none\"}}", self->main_id, self->main_resource, codec,
      self->bitstream ? LINK_CHANNELS : PCM_REPORT_CH);
  elog ("%s report (%s)", codec, why);
  g_free (luna_call (QUALITY_URL, a));
  g_free (a);
}

/* From the first output, every 0.5 s on eARC: if the output type is not the one wanted
 * (decoding: multichannel PCM; bitstream: TrueHD, unmixed), report (LG's pipeline reports its own
 * codec when it starts and resumes playing; each report reconfigures the output, so at least 3 s
 * apart). Never reached: retry twice; reached and lost: up to 20 times. Bitstream: each time eARC
 * reaches TrueHD mode the output has been rerouted, which resets the converter: set it again. */
static gpointer
report_thread (gpointer data)
{
  GstEarcPass *self = data;
  int ticks = 0, sends = 0, last_send = -100, unreached = 0;
  gboolean reached = FALSE, initial = FALSE, was_ok = FALSE;
  long last[5] = { -1, -1, -1, -1, -1 };
  while (g_atomic_int_get (&self->report_run)) {
    g_usleep (250000);
    if (++ticks % 2)
      continue;
    long on = 0, cur[5];
    if (!ctl_read (EARC_ON_OFF, &on, 1) || !ctl_read (EARC_OUTPUT_TYPE, cur, 5))
      continue;
    if (memcmp (cur, last, sizeof cur)) {
      elog ("eARC output type %ld,%ld,%ld,%ld,%ld", cur[0], cur[1], cur[2], cur[3], cur[4]);
      memcpy (last, cur, sizeof cur);
    }
    if (on != 1)
      continue;
    gboolean ok = self->bitstream ? cur[1] == 6 && cur[4] == 0 : cur[1] == 1 && cur[2] >= 6;
    if (self->bitstream && ok && !was_ok && self->converter)
      configure_converter (self->converter);
    was_ok = ok;
    reached |= ok;
    if (!initial) {
      initial = TRUE;
      if (!ok) {
        report (self, "initial");
        sends++;
        last_send = ticks;
      }
    } else if (!ok && ticks - last_send >= 12 &&
        ((!reached && unreached < 2) || (reached && sends < 20))) {
      unreached += !reached;
      report (self, reached ? "drift" : "retry");
      sends++;
      last_send = ticks;
    }
  }
  return NULL;
}

/* with the first output: follow eARC and report the pipeline's codec */
static void
report_start (GstEarcPass * self)
{
  if (self->report_thread)
    return;
  main_pipeline_info (self);
  g_atomic_int_set (&self->report_run, 1);
  self->report_thread = g_thread_new ("earcpass-report", report_thread, self);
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
  /* the stream's own lossless 5.1 presentation, when it has one */
  if (self->codec == AV_CODEC_ID_TRUEHD)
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
    if (bl >= 0 && sl >= 0) {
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

/* bitstream: the link as 8-channel 16-bit PCM at 192 kHz, with Kodi's description of it;
 * decoding: 8-channel PCM at RATE */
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
  if (ok)
    self->caps_rate = rate;
  else
    elog ("LG's sink refused the caps");
  return ok;
}

/* decoding: the PCM collected in self->out, as one buffer */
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
  report_start (self);
  return gst_pad_push (self->srcpad, b);
}

/* bitstream: the whole link frames collected in self->link, as one buffer; silence while eARC is
 * not in TrueHD mode */
static GstFlowReturn
push_link (GstEarcPass * self)
{
  guint n = self->link->len - self->link->len % LINK_BPF;
  if (!n || !GST_CLOCK_TIME_IS_VALID (self->base))
    return GST_FLOW_OK;
  GstBuffer *b = gst_buffer_new_allocate (NULL, n, NULL);
  gboolean silent = !earc_truehd ();
  if (silent)
    gst_buffer_memset (b, 0, 0, n);
  else
    gst_buffer_fill (b, 0, self->link->data, n);
  if (silent != self->silent)
    elog ("%s", silent ? "eARC not in TrueHD mode: silence" : "eARC in TrueHD mode: bursts");
  self->silent = silent;
  GST_BUFFER_PTS (b) = self->base + gst_util_uint64_scale (self->link_bytes, GST_SECOND,
      LINK_BYTE_RATE);
  GST_BUFFER_DURATION (b) = gst_util_uint64_scale (n, GST_SECOND, LINK_BYTE_RATE);
  if (self->link_bytes == 0)
    GST_BUFFER_FLAG_SET (b, GST_BUFFER_FLAG_DISCONT);
  self->link_bytes += n;
  g_byte_array_remove_range (self->link, 0, n);
  self->bursts++;
  report_start (self);
  return gst_pad_push (self->srcpad, b);
}

/* ---- data flow ---- */

static GstFlowReturn
chain (GstPad * pad, GstObject * parent, GstBuffer * buf)
{
  GstEarcPass *self = (GstEarcPass *) parent;
  if (self->bitstream ? !self->mux : !self->dctx) {
    gst_buffer_unref (buf);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  GstClockTime pts = GST_BUFFER_PTS (buf);
  GstMapInfo map;
  if (gst_buffer_map (buf, &map, GST_MAP_READ)) {
    if (self->direct < 0)
      self->direct = whole_frame (self->codec, map.data, map.size);
    if (self->bitstream) {
      split (self, self->parser, self->pctx, pack_frame, map.data, map.size, pts);
      avio_flush (self->mux->pb);
    } else {
      split (self, self->dparser, self->dpctx, decode_frame, map.data, map.size, pts);
    }
    self->frames_in++;
    gst_buffer_unmap (buf, &map);
  }
  gst_buffer_unref (buf);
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
      gboolean dts = gst_structure_has_name (s, "audio/x-dts") || (id && !strcmp (id, "A_DTS"));
      gint rate = 48000;
      gst_structure_get_int (s, "rate", &rate);
      gchar *str = gst_caps_to_string (caps);
      elog ("earcpass %s: input %s (%s)", PACKAGE_VERSION, str,
          self->bitstream ? "bitstream" : "decoding");
      g_free (str);
      self->codec = dts ? AV_CODEC_ID_DTS : AV_CODEC_ID_TRUEHD;
      self->direct = -1;
      gst_event_unref (event);
      if (self->bitstream) {
        if (!packer_open (self))
          return FALSE;
        /* the converters before LG's sink has its own (it creates it with these caps) */
        if (!self->converter)
          self->n_converters = list_converters (self->converters);
      } else if (!decoder_open (self)) {
        return FALSE;
      }
      return send_caps (self, rate);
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
  if (self->report_thread) {
    g_atomic_int_set (&self->report_run, 0);
    g_thread_join (self->report_thread);
    self->report_thread = NULL;
  }
  sink_unhook (self);
  packer_free (self);
  decoder_free (self);
  self->caps_rate = 0;
  self->converter = 0;
  self->silent = FALSE;
}

static GstStateChangeReturn
change_state (GstElement * element, GstStateChange transition)
{
  GstEarcPass *self = (GstEarcPass *) element;
  if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
    /* EARCPASS_PASSTHROUGH=0 always decodes */
    gchar *pt = setting ("EARCPASS_PASSTHROUGH");
    gboolean enabled = !pt || strcmp (pt, "0");
    g_free (pt);
    self->bitstream = enabled && bitstream_wanted ();
    if (!enabled)
      elog ("passthrough disabled (EARCPASS_PASSTHROUGH=0): decoding to PCM");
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
  return ret;
}

static void
finalize (GObject * object)
{
  GstEarcPass *self = (GstEarcPass *) object;
  stop (self);
  g_byte_array_unref (self->link);
  g_byte_array_unref (self->out);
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
