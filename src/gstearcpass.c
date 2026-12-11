/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * earcpass: Dolby TrueHD and DTS (core, DTS-HD HRA/MA, DTS:X) for LG webOS's own media pipeline,
 * which has no decoder for them. The element is plugged in as their audio decoder and hands them
 * to the TV the way LG's own decoder element (ac3_audiodec) hands it Dolby formats: through a
 * media decoder of the TV's kernel (/dev/lg/adec0, src/lgkdec.c), by which the kernel routes the
 * audio. The DSP has a MAT decoder:
 *   - TrueHD is packed into MAT frames (IEC 61937 bursts, FFmpeg's spdif muxer); the decoder decodes
 *     them, and its PCM goes to LG's sink with the caps LG's decoder element gives such PCM, so the
 *     TV takes it as one of its own decoded Dolby formats;
 *   - when the TV's sound settings pass a bitstream through (sound to the external device only,
 *     digital output Pass Through, eARC on) and the receiver takes the format, the bursts go to the
 *     sink as the pass-through stream too, and the kernel passes them to eARC as it passes LG's own
 *     Dolby formats;
 *   - DTS takes the same route with the decoder decoding frames of silence: the DTS link (DTS-HD
 *     type IV bursts) as the pass-through stream, or FFmpeg's decoded PCM in the decoder's format.
 * Changes of the settings or of the audio track take effect at once, both ways. Without the TV's
 * decoder (EARCPASS_TV_DECODER=0, or no decoder free) FFmpeg decodes to stereo PCM.
 *
 * LG builds its GStreamer without DTS, and its demuxers drop TrueHD and DTS tracks outside MKV;
 * copies of the components concerned, built from LG's webOS 26 source with DTS on
 * (scripts/build-lg-plugins.sh), hand them over.
 *
 * Log: /tmp/earcpass.log
 */
#define _GNU_SOURCE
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

#include "lgkdec.h"
#include "matsilence.h"
#include <libavutil/opt.h>

#define PACKAGE "webos-earc-passthrough"
#ifndef PACKAGE_VERSION
#define PACKAGE_VERSION "0.0.0"
#endif
#define LOG_PATH "/tmp/earcpass.log"
#define CONTROL_DEVICE "/dev/snd/controlC0"
#define EARC_OUTPUT_TYPE "Sndout EARC Outputtype"
#define EARC_ON_OFF "Sndout EARC OnOff"
#define PCM_CH 8
#define PCM_INFO_CH 6
#define SETTINGS_PATH "/media/developer/earcpass/earcpass.conf"

/* the bitstream link: IEC 61937 in 8 x 16-bit channels at 192 kHz (HBR) */
#define LINK_RATE 192000
#define LINK_CHANNELS 8
#define LINK_BPF (LINK_CHANNELS * 2)
#define LINK_BYTE_RATE ((guint64)LINK_RATE * LINK_BPF)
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
  gboolean fallback;            /* decode for the rest of the playback: the link cannot carry the
                                 * DTS */
  gboolean receiver_ok;         /* the receiver can take this stream as a bitstream */
  gboolean swap_clfe;
  gboolean stereo;              /* without the TV's decoder: FFmpeg's PCM folded down to stereo */
  gint direct;                  /* one frame per input buffer so far: -1 none seen yet */
  guint64 frames_in, frames_bad, bursts;
  GstClockTime in_pts;          /* the last input timestamp since the caps or a flush */
  guint in_notes;               /* input discontinuities logged for this input */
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

  /* through the TV's own decoder (MAT; EARCPASS_TV_DECODER, on by default): the packer's MAT frames
   * go in, its PCM comes back on libaa's thread through kq */
  gboolean kdec_enabled;
  gboolean kmode;
  gboolean kpass;               /* and the MAT frames go to the sink as the pass-through stream */
  gboolean kfeed;               /* the frames go to the decoder (TrueHD); for DTS it only holds the
                                 * route: the link goes to the sink with silent PCM, or FFmpeg's PCM
                                 * in the decoder's format (kpcm) */
  gboolean kpcm;
  gint kpcm_rate;               /* the rate of FFmpeg's PCM in the caps (kpcm), 0 before */
  lgkdec *kd;
  GAsyncQueue *kq;
  GMutex klock;
  GstCaps *kcaps;               /* the caps for the sink, not sent yet (klock) */
  GstCaps *kbase;               /* the decoder's PCM format, without the pass-through fields (klock) */
  gint krate, kbpf;             /* its rate and bytes per frame (klock) */
  gint kbps;                    /* bytes per second of that PCM */
  gint klast;                   /* the decoder's end of stream came back */
  guint64 kframes;              /* MAT frames fed since base */
  guint kpushed;                /* PCM buffers pushed since the decoder started */
  GstClockTime knext;           /* libaa's thread: where the last PCM buffer ended (klock) */
  GstClockTime kts0;            /* the first frame fed since the start or a flush (klock) */
  gint kother;                  /* buffers from the decoder that are not PCM (logged) */
  gint kflushing;               /* flushed, the decoder's flush not back yet: its data is old */
  guint restarts;               /* stream ids made for the sink (restart_renderer) */
  guint8 *ksilence;             /* a MAT frame of silence, for DTS (kdec_silence) */
  GstClockTime kdue;            /* DTS sent that the silence fed has not covered yet */

  /* LG's sink and pipeline */
  GstElement *sink;
  GstPad *sink_pad;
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
    GST_PAD_ALWAYS, GST_STATIC_CAPS ("audio/x-raw, format=(string)S32LE, "
        "layout=(string)interleaved, rate=(int)[ 8000, 192000 ], channels=(int)[ 1, 10 ]"));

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
/* LG's sink, the sound settings                                                              */
/* ------------------------------------------------------------------------------------------ */

/* LG's sink of this pipeline, also when it is created after us: its index is the decoder slot of
 * the pipeline's audio, and its pad holds the stream start it renders. Its pcm-multi-ch stays as
 * LG's decoders have it (off): turned on while it rendered another decoder's stream, its feed
 * copied every PCM buffer into its bypass input and it hung (FINDINGS.md). */
static void
sink_found (GstEarcPass * self, GstElement * e)
{
  if (self->sink || strcmp (G_OBJECT_TYPE_NAME (e), "GstLgAudioRender"))
    return;
  self->sink = gst_object_ref (e);
  self->sink_pad = gst_element_get_static_pad (e, "sink");
  elog ("LG sink %s", GST_ELEMENT_NAME (e));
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
    gst_object_unref (self->sink_pad);
    self->sink_pad = NULL;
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
/* decoding with FFmpeg                                                                       */
/* ------------------------------------------------------------------------------------------ */
/* Derived from gstlghdaudiodec.c of webos-lghd (https://github.com/File48/webos-lghd, commit
 * 727edc2, LGPL-2.1-or-later): FFmpeg decodes DTS (core and DTS-HD MA), and TrueHD without the
 * TV's decoder (its own lossless 5.1 presentation when the stream has one), to 8 x S32LE in the
 * slot order LG's DSP takes (FL FR FC LFE RL RR - -; 7.1 side channels fold into the rears at
 * -3 dB); the TV's decoder gives its 5.1 in the same order. */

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
    if (self->stereo) {
      /* L = FL + 0.707 FC + 0.707 RL (R alike), scaled by 1 / (1 + 2 x 0.707) against clipping:
       * the TV plays only the front pair of multichannel PCM it gets as plain PCM */
      gint64 c = (gint64) dst[slot_c] * 46341 / 65536;
      gint64 l = (gint64) dst[0] + c + (gint64) dst[4] * 46341 / 65536;
      gint64 r = (gint64) dst[1] + c + (gint64) dst[5] * 46341 / 65536;
      memset (dst, 0, PCM_CH * 4);
      dst[0] = (gint32) (l * 27146 / 65536);
      dst[1] = (gint32) (r * 27146 / 65536);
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

/* without the TV's decoder: FFmpeg's PCM, 8 channels at RATE */
static gboolean
send_caps (GstEarcPass * self, int rate)
{
  GstCaps *caps = gst_caps_new_simple ("audio/x-raw", "format", G_TYPE_STRING, "S32LE",
      "layout", G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, rate,
      "channels", G_TYPE_INT, PCM_CH, "channel-mask", GST_TYPE_BITMASK, (guint64) 0xc3f, NULL);
  gboolean ok = gst_pad_push_event (self->srcpad, gst_event_new_caps (caps));
  gst_caps_unref (caps);
  self->caps_rate = ok ? rate : 0;
  if (!ok)
    elog ("LG's sink refused the caps");
  return ok;
}

/* LG's pipeline reports the codec of a track to the audio service, which sets the eARC output by
 * it, as the track's mime type minus "audio/x-": "true-hd" for TrueHD and "unknown" for DTS in
 * MKV, both taken for PCM (stereo). A "media-info" message with the input's stream id and a
 * "mime-type" sets the mime type it goes by (libpf, Pipeline::handleGstMediaInfoAudio), and the
 * pipeline reports again: "truehd" (the DTS link goes as MAT too: eARC then follows the settings
 * as for LG's own Dolby, MAT passed through, re-encoded from PCM under Auto, PCM under PCM) or
 * 6-channel "pcm". It reports the same again whenever it reconnects its audio (a resume). */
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
    gst_structure_set (s, "channels", G_TYPE_INT, self->stereo ? 2 : PCM_INFO_CH, NULL);
  elog ("media-info %s for %s", mime, self->stream_id);
  gst_element_post_message (GST_ELEMENT (self), gst_message_new_application (GST_OBJECT (self), s));
}

/* ---- TrueHD and DTS through the TV's own decoder ----
 * The DSP has a MAT decoder that LG's media decoder interface reaches (FINDINGS.md): the element
 * packs TrueHD into MAT frames as for the link, feeds each frame to it and hands the PCM it
 * returns to LG's sink with the caps LG's own decoder element gives such PCM, so that the TV takes
 * it as one of its own decoded Dolby formats (pcm-multi-ch off), and under Pass Through the frames
 * as the pass-through stream. DTS keeps that route with the decoder given nothing of it: the DTS
 * link as the pass-through stream, or FFmpeg's PCM in the decoder's format. */
#define MAT_BURST 61440         /* one IEC 61937 MAT burst on the 192 kHz link: 20 ms */
#define LGADEC_CODEC_MAT 20     /* LG's decoder element's codec number for MAT (caps "codec") */

/* libaa's thread: the decoder's PCM (port 0, type 0); also metadata buffers come on that port,
 * and the pass-through port gives nothing for MAT */
static void
kdec_data (void *user, int port, int type, const uint8_t * data, size_t size, int64_t ts)
{
  GstEarcPass *self = user;
  if (!self->kfeed)             /* DTS: the decoder decoded only the frame of silence */
    return;
  if (port != 0 || type < 0 || type > 3 || type == 1 || !size) {
    if (g_atomic_int_add (&self->kother, 1) < 3)
      elog ("TV decoder: port %d type %d, %" G_GSIZE_FORMAT " bytes (not passed on)", port, type,
          size);
    return;
  }
  GstBuffer *b = gst_buffer_new_allocate (NULL, size, NULL);
  gst_buffer_fill (b, 0, data, size);
  if (g_atomic_int_get (&self->kflushing)) {
    gst_buffer_unref (b);
    return;
  }
  gint bps = g_atomic_int_get (&self->kbps);
  GstClockTime dur = type == 0 && bps > 0 ? gst_util_uint64_scale (size, GST_SECOND, bps) : 0;
  /* The decoder does not carry the frames' times through (its own count starts at 0 again after
   * a flush; LG's decoder element keeps them in a list of its own): the PCM goes on without gaps
   * from the first frame fed since the start or the flush */
  g_mutex_lock (&self->klock);
  if (!GST_CLOCK_TIME_IS_VALID (self->knext))
    self->knext = self->kts0;
  GstClockTime pts = self->knext;
  if (GST_CLOCK_TIME_IS_VALID (pts))
    self->knext = pts + dur;
  g_mutex_unlock (&self->klock);
  if (type != 0) {
    /* the decoder's metadata (Dolby's object metadata with Atmos), flagged as LG's decoder element
     * flags it (its metadata 0x100000, its second metadata kind 0x800000) */
    GST_BUFFER_FLAG_SET (b, type == 2 ? 0x100000 : 0x800000);
    GST_BUFFER_PTS (b) = pts;
    g_async_queue_push (self->kq, b);
    return;
  }
  GST_BUFFER_PTS (b) = pts;
  GST_BUFFER_DURATION (b) = dur ? dur : GST_CLOCK_TIME_NONE;
  g_async_queue_push (self->kq, b);
}

/* the caps for the sink: the decoder's PCM format, with the fields LG's decoder element adds for
 * its decoder's MAT pass-through stream under Pass Through ("es=true, codec=mat, data-rate=192000",
 * 8 channels of 16 bit). Before the decoder has described its PCM (it gets no DTS), the format it
 * gives for TrueHD: 10 channels of 32 bit, 3/2. */
static void
kdec_caps (GstEarcPass * self)
{
  g_mutex_lock (&self->klock);
  if (!self->kbase) {
    self->kbase = gst_caps_new_simple ("audio/x-raw", "format", G_TYPE_STRING, "S32LE",
        "layout", G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, 48000, "channels", G_TYPE_INT,
        10, "channel-mask", GST_TYPE_BITMASK, (guint64) 0, "codec", G_TYPE_UINT, LGADEC_CODEC_MAT,
        "acmod", G_TYPE_UINT, 7, "dolby", G_TYPE_BOOLEAN, TRUE, NULL);
    self->krate = 48000;
    self->kbpf = 40;
    g_atomic_int_set (&self->kbps, 48000 * 40);
  }
  GstCaps *caps = gst_caps_copy (self->kbase);
  if (self->kpcm_rate)          /* FFmpeg's PCM at the stream's rate (44.1 kHz DTS) */
    gst_caps_set_simple (caps, "rate", G_TYPE_INT, self->kpcm_rate, NULL);
  if (self->kpass)
    gst_caps_set_simple (caps, "es", G_TYPE_BOOLEAN, TRUE, "codec-str", G_TYPE_STRING, "mat",
        "data-rate", G_TYPE_INT, LINK_RATE, "data-channels", G_TYPE_INT, LINK_CHANNELS,
        "data-bps", G_TYPE_INT, 16, NULL);
  if (self->kcaps)
    gst_caps_unref (self->kcaps);
  self->kcaps = caps;
  g_mutex_unlock (&self->klock);
}

/* libaa's thread: the decoder's events, its first one describing the PCM ("first(1), prop
 * 00000003, channels=(int)10, bits-per-sample=(int)32, rate=(int)48000, acmod=(int)31, ...") */
static void
kdec_event (void *user, int port, const char *text)
{
  GstEarcPass *self = user;
  if (g_str_has_prefix (text, "first(") || g_str_has_prefix (text, "last(")
      || g_str_has_prefix (text, "flush"))
    elog ("TV decoder, %s: %s", port ? "pass-through" : "PCM", text);
  if (port == 0 && g_str_has_prefix (text, "last("))
    g_atomic_int_set (&self->klast, 1);
  if (port == 0 && g_str_has_prefix (text, "flush (sync)"))
    g_atomic_int_set (&self->kflushing, 0);
  const char *f = port == 0 && g_str_has_prefix (text, "first(") ? strstr (text, "prop ") : NULL;
  f = f ? strchr (f, ',') : NULL;
  if (!f)
    return;
  gchar *str = g_strconcat ("first", f, NULL);
  GstStructure *st = gst_structure_from_string (str, NULL);
  g_free (str);
  if (!st)
    return;
  gint ch = 0, bits = 0, rate = 0, acmod = 0;
  gboolean dolby = FALSE, atmos = FALSE;
  gst_structure_get_int (st, "channels", &ch);
  gst_structure_get_int (st, "bits-per-sample", &bits);
  gst_structure_get_int (st, "rate", &rate);
  gst_structure_get_int (st, "acmod", &acmod);
  gst_structure_get_boolean (st, "dolby", &dolby);
  gst_structure_get_boolean (st, "atmos", &atmos);
  gst_structure_free (st);
  if (ch <= 0 || (bits != 16 && bits != 32) || rate <= 0)
    return;
  gchar *fmt = g_strdup_printf ("S%dLE", bits);
  GstCaps *caps = gst_caps_new_simple ("audio/x-raw", "format", G_TYPE_STRING, fmt,
      "layout", G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, rate, "channels", G_TYPE_INT, ch,
      "channel-mask", GST_TYPE_BITMASK, (guint64) 0, "codec", G_TYPE_UINT, LGADEC_CODEC_MAT,
      "acmod", G_TYPE_UINT, (guint) acmod, NULL);
  g_free (fmt);
  if (dolby)
    gst_caps_set_simple (caps, "dolby", G_TYPE_BOOLEAN, TRUE, NULL);
  if (atmos)
    gst_caps_set_simple (caps, "atmos", G_TYPE_BOOLEAN, TRUE, NULL);
  g_atomic_int_set (&self->kbps, rate * ch * bits / 8);
  g_mutex_lock (&self->klock);
  if (self->kbase)
    gst_caps_unref (self->kbase);
  self->kbase = caps;
  self->krate = rate;
  self->kbpf = ch * bits / 8;
  g_mutex_unlock (&self->klock);
  kdec_caps (self);
}

static void
kdec_drop (GstEarcPass * self)
{
  GstBuffer *b;
  while ((b = g_async_queue_try_pop (self->kq)))
    gst_buffer_unref (b);
}

static void
kdec_stop (GstEarcPass * self)
{
  if (self->kd) {
    lgkdec_close (self->kd);
    self->kd = NULL;
    elog ("TV decoder closed");
  }
  self->kmode = FALSE;
  self->kpcm = FALSE;
  kdec_drop (self);
  g_mutex_lock (&self->klock);
  if (self->kcaps)
    gst_caps_unref (self->kcaps);
  self->kcaps = NULL;
  if (self->kbase)
    gst_caps_unref (self->kbase);
  self->kbase = NULL;
  g_mutex_unlock (&self->klock);
}

/* the TV's decoder in the slot of the pipeline's audio resource (the sink's index: the kernel takes
 * that decoder as the main audio); FALSE (and FFmpeg decodes) if it cannot be had */
static gboolean
kdec_start (GstEarcPass * self)
{
  if (self->kd)
    return TRUE;
  guint index = G_MAXUINT;
  if (self->sink && g_object_class_find_property (G_OBJECT_GET_CLASS (self->sink), "index"))
    g_object_get (self->sink, "index", &index, NULL);
  static const lgkdec_callbacks cb = { kdec_data, kdec_event };
  const char *err = NULL;
  self->klast = 0;
  self->kframes = 0;
  self->kpushed = 0;
  self->knext = self->kts0 = GST_CLOCK_TIME_NONE;
  self->kother = 0;
  self->kd = lgkdec_open (index < 2 ? (int) index : 0, index >= 2, LGKDEC_CODEC_MAT, &cb, self, &err);
  if (!self->kd) {
    elog ("TV decoder (sink index %d): %s: decoding here", (int) index, err);
    return FALSE;
  }
  elog ("TV decoder: slot %d (sink index %d), MAT", lgkdec_slot (self->kd), (int) index);
  self->kmode = TRUE;
  return TRUE;
}

/* For DTS the decoder decodes frames of silence (its output dropped), one for each 20 ms of DTS
 * sent (DUR) and one when it is opened or flushed: the kernel sets the decoder's route up only once
 * it has decoded a frame (its first event then describes the PCM format the DTS goes in), and
 * routes eARC anew at a resume or a change of the setting only for a decoder that decodes (with one
 * frame at the start only, the soundbar lost the signal some seconds after a resume). */
static void
kdec_silence (GstEarcPass * self, GstClockTime dur)
{
  if (!self->ksilence) {
    self->ksilence = g_malloc0 (MAT_SILENCE_SIZE);
    for (guint i = 0; i < G_N_ELEMENTS (mat_silence); i++)
      memcpy (self->ksilence + mat_silence[i].at, mat_silence[i].b, mat_silence[i].len);
  }
  for (self->kdue += dur; self->kdue >= GST_SECOND / 50; self->kdue -= GST_SECOND / 50)
    if (lgkdec_feed (self->kd, self->ksilence, MAT_SILENCE_SIZE, -1) < 0 && self->frames_bad++ < 20)
      elog ("TV decoder: a frame of silence not taken");
}

/* DTS decoded on the decoder's route: FFmpeg's PCM (self->out, 8 slots) in the decoder's format,
 * its 5.1 in the first six channels */
static void
kdec_pcm (GstEarcPass * self)
{
  if (!self->out->len)
    return;
  g_mutex_lock (&self->klock);
  gint ch = self->kbpf / 4;
  g_mutex_unlock (&self->klock);
  if (!ch && self->out_samples < (guint64) self->out_rate)
    return;                     /* the decoder's first event (its format) still to come */
  if (ch && self->out_rate != self->kpcm_rate) {
    self->kpcm_rate = self->out_rate;
    kdec_caps (self);
  }
  if (ch < 6) {
    if (self->frames_bad++ < 20)
      elog ("TV decoder's format unknown (%d channels): DTS dropped", ch);
  } else {
    GstBuffer *b = gst_buffer_new_allocate (NULL, self->out_samples * ch * 4, NULL);
    GstMapInfo m;
    gst_buffer_map (b, &m, GST_MAP_WRITE);
    const gint32 *src = (const gint32 *) self->out->data;
    gint32 *dst = (gint32 *) m.data;
    for (guint64 i = 0; i < self->out_samples; i++, src += PCM_CH, dst += ch) {
      memcpy (dst, src, 6 * 4);
      memset (dst + 6, 0, (ch - 6) * 4);
    }
    gst_buffer_unmap (b, &m);
    GST_BUFFER_PTS (b) = self->out_pts;
    GST_BUFFER_DURATION (b) = gst_util_uint64_scale (self->out_samples, GST_SECOND,
        self->out_rate);
    g_async_queue_push (self->kq, b);
    kdec_silence (self, GST_BUFFER_DURATION (b));
  }
  g_byte_array_set_size (self->out, 0);
  self->out_samples = 0;
}

/* DTS on the decoder's route: the link as the pass-through stream, with silent PCM of the same
 * length in the decoder's format for the sink's main input */
static void
kdec_link (GstEarcPass * self)
{
  guint n = self->link->len - self->link->len % (LINK_BPF * 4);
  if (!n || !GST_CLOCK_TIME_IS_VALID (self->base))
    return;
  GstClockTime pts = self->base + gst_util_uint64_scale (self->link_bytes, GST_SECOND,
      LINK_BYTE_RATE), dur = gst_util_uint64_scale (n, GST_SECOND, LINK_BYTE_RATE);
  g_mutex_lock (&self->klock);
  gsize size = gst_util_uint64_scale (n / LINK_BPF, self->krate, LINK_RATE) * self->kbpf;
  g_mutex_unlock (&self->klock);
  GstBuffer *pcm = gst_buffer_new_allocate (NULL, size, NULL);
  gst_buffer_memset (pcm, 0, 0, size);
  GST_BUFFER_PTS (pcm) = pts;
  GST_BUFFER_DURATION (pcm) = dur;
  g_async_queue_push (self->kq, pcm);
  GstBuffer *es = gst_buffer_new_allocate (NULL, n, NULL);
  gst_buffer_fill (es, 0, self->link->data, n);
  GST_BUFFER_FLAG_SET (es, 0x200000);
  GST_BUFFER_PTS (es) = pts;
  GST_BUFFER_DURATION (es) = dur;
  g_async_queue_push (self->kq, es);
  kdec_silence (self, dur);
  self->link_bytes += n;
  self->bursts++;
  g_byte_array_remove_range (self->link, 0, n);
}

/* the MAT frames packed so far to the decoder: each burst's payload (the packer writes big-endian,
 * the MAT bitstream's own byte order), 20 ms apart from the first packed frame's time */
static void
kdec_feed (GstEarcPass * self)
{
  if (!self->kfeed) {
    kdec_link (self);
    return;
  }
  while (self->link->len >= MAT_BURST) {
    const guint8 *p = self->link->data;
    if (p[0] != 0xf8 || p[1] != 0x72 || p[2] != 0x4e || p[3] != 0x1f) {
      guint i = 2;
      while (i + 4 <= self->link->len && !(p[i] == 0xf8 && p[i + 1] == 0x72 && p[i + 2] == 0x4e
              && p[i + 3] == 0x1f))
        i += 2;
      g_byte_array_remove_range (self->link, 0, MIN (i, self->link->len));
      continue;
    }
    guint len = MIN ((guint) (p[6] << 8 | p[7]), MAT_BURST - 8);
    gint64 ts = GST_CLOCK_TIME_IS_VALID (self->base) ? (gint64) (self->base + self->kframes *
        (GST_SECOND / 50)) : -1;
    if (self->kframes == 0) {
      g_mutex_lock (&self->klock);
      self->kts0 = ts >= 0 ? (GstClockTime) ts : GST_CLOCK_TIME_NONE;
      g_mutex_unlock (&self->klock);
    }
    if (lgkdec_feed (self->kd, p + 8, len, ts) < 0 && self->frames_bad++ < 20)
      elog ("TV decoder: frame %" G_GUINT64_FORMAT " not taken", self->kframes);
    if (self->kpass) {
      /* the burst itself as the pass-through stream, flagged as LG's decoder element flags its
       * decoder's pass-through data (0x200000): the sink feeds it to its bypass input */
      GstBuffer *b = gst_buffer_new_allocate (NULL, MAT_BURST, NULL);
      gst_buffer_fill (b, 0, p, MAT_BURST);
      GST_BUFFER_FLAG_SET (b, 0x200000);
      GST_BUFFER_PTS (b) = ts >= 0 ? (GstClockTime) ts : GST_CLOCK_TIME_NONE;
      GST_BUFFER_DURATION (b) = GST_SECOND / 50;
      g_async_queue_push (self->kq, b);
    }
    self->kframes++;
    g_byte_array_remove_range (self->link, 0, MAT_BURST);
  }
}

/* the decoder's PCM downstream, its caps first (only when they change) */
static GstFlowReturn
kdec_push (GstEarcPass * self)
{
  GstBuffer *b;
  while ((b = g_async_queue_try_pop (self->kq))) {
    g_mutex_lock (&self->klock);
    GstCaps *caps = self->kcaps;
    self->kcaps = NULL;
    g_mutex_unlock (&self->klock);
    if (caps) {
      GstCaps *cur = gst_pad_get_current_caps (self->srcpad);
      if (!cur || !gst_caps_is_equal (cur, caps)) {
        gchar *str = gst_caps_to_string (caps);
        elog ("TV decoder's PCM: %s", str);
        g_free (str);
        if (!gst_pad_push_event (self->srcpad, gst_event_new_caps (gst_caps_ref (caps))))
          elog ("LG's sink refused the caps");
      }
      if (cur)
        gst_caps_unref (cur);
      gst_caps_unref (caps);
    }
    if (!gst_pad_has_current_caps (self->srcpad)) {
      gst_buffer_unref (b);     /* before the decoder described its PCM */
      continue;
    }
    watcher_start (self);
    gint64 now = g_get_monotonic_time ();
    if (now >= self->next_check) {
      log_earc (self);
      self->next_check = now + G_USEC_PER_SEC / 4;
    }
    if (self->kpushed++ < 4)
      elog ("TV decoder's PCM: buffer %u, %" G_GSIZE_FORMAT " bytes, pts %" GST_TIME_FORMAT,
          self->kpushed, gst_buffer_get_size (b), GST_TIME_ARGS (GST_BUFFER_PTS (b)));
    GstFlowReturn r = gst_pad_push (self->srcpad, b);
    if (r != GST_FLOW_OK)
      return r;
  }
  return GST_FLOW_OK;
}

/* end of stream: what the decoder still holds, at most half a second */
static void
kdec_drain (GstEarcPass * self)
{
  lgkdec_eos (self->kd);
  for (int i = 0; i < 50 && !g_atomic_int_get (&self->klast); i++) {
    kdec_push (self);
    g_usleep (G_USEC_PER_SEC / 100);
  }
  kdec_push (self);
}

/* A change of the setting on the decoder's route (the pass-through stream added or dropped): the
 * caps differ only in their pass-through fields, for which the sink keeps its renderer as it is
 * (it compares rate, channels and sample format), and after a change to Auto the soundbar got no
 * signal at times. A new stream id makes it set its renderer up again, as for a change of track
 * between LG's own decoders. */
static void
restart_renderer (GstEarcPass * self)
{
  GstEvent *cur = gst_pad_get_sticky_event (self->srcpad, GST_EVENT_STREAM_START, 0);
  if (!cur)
    return;
  const gchar *id;
  guint group;
  GstStream *stream = NULL;
  gst_event_parse_stream_start (cur, &id);
  gchar *nid = g_strdup_printf ("%s/earcpass-%u", id, ++self->restarts);
  GstEvent *e = gst_event_new_stream_start (nid);
  if (gst_event_parse_group_id (cur, &group))
    gst_event_set_group_id (e, group);
  gst_event_parse_stream (cur, &stream);
  if (stream) {
    gst_event_set_stream (e, stream);
    gst_object_unref (stream);
  }
  elog ("the sink's renderer set up again (stream id %s)", nid);
  g_free (nid);
  gst_event_unref (cur);
  gst_pad_push_event (self->srcpad, e);
}

/* Set the element up for MODE (bitstream or decoding): at the start, for a new input (a change
 * of audio track), when the sound settings change, and for DTS the link cannot carry. */
static gboolean
set_mode (GstEarcPass * self, gboolean bitstream, const char *why)
{
  elog ("%s mode (%s)", bitstream ? "bitstream" : "decoding", why);
  self->direct = -1;
  self->next_check = 0;
  gboolean was_kpass = self->kpass, open = self->kd != NULL;
  gboolean dts = self->codec == AV_CODEC_ID_DTS;
  /* decoding while the TV passes through (the receiver does not take the format, passthrough
   * turned off in the settings file, DTS the link cannot carry): reported as PCM, not TrueHD, for
   * which eARC stays in its pass-through mode (silent with no pass-through stream) */
  gboolean pt_decode = !bitstream && !(self->enabled && !g_atomic_int_get (&self->want));
  if (self->kdec_enabled && kdec_start (self)) {
    self->stereo = FALSE;
    self->bitstream = bitstream;
    self->kpass = bitstream;
    /* TrueHD's frames go to the decoder; for DTS it decodes silence, its PCM dropped */
    self->kfeed = !dts;
    self->kpcm = dts && !bitstream;
    self->kpcm_rate = 0;
    elog ("TV decoder: %s", self->kpcm ? "DTS decoded here, its PCM in the decoder's format" :
        dts ? "the DTS link passed through, the decoder holding the route" :
        bitstream ? "decoding, the MAT frames passed through" : "decoding");
    post_media_info (self, !pt_decode);
    if (self->kpcm) {
      packer_free (self);
      if (!decoder_open (self))
        return FALSE;
    } else {
      decoder_free (self);
      if (!packer_open (self))
        return FALSE;
    }
    /* a new input or setting on the open decoder: what it holds is dropped, the frames count from
     * the next one packed, and the caps follow the setting; once the sink has had caps from it, a
     * change of the pass-through stream sets its renderer up again (restart_renderer) */
    if (open) {
      g_atomic_int_set (&self->kflushing, 1);
      lgkdec_flush (self->kd);
      kdec_drop (self);
      if (was_kpass != bitstream && gst_pad_has_current_caps (self->srcpad))
        restart_renderer (self);
    }
    /* a new decoder for DTS, or one just flushed: a frame of silence sets its route up (again) */
    if (dts) {
      self->kdue = 0;
      kdec_silence (self, GST_SECOND / 50);
    }
    self->kframes = 0;
    self->kpushed = 0;
    g_mutex_lock (&self->klock);
    self->knext = self->kts0 = GST_CLOCK_TIME_NONE;
    gboolean known = self->kbase != NULL;
    g_mutex_unlock (&self->klock);
    if (known)
      kdec_caps (self);         /* else they come with the decoder's first event (kdec_push) */
    return TRUE;
  }
  /* Without the TV's decoder FFmpeg decodes to PCM, whatever the settings; the caps go out with
   * the first decoded frame, at its rate (push_pcm): LG's sink reopens its renderer for new caps
   * and crashed the pipeline on a second set before any data (null module in
   * aud_module_new_output). */
  if (bitstream)
    elog ("no passthrough without the TV's decoder: decoding");
  self->bitstream = self->kpass = self->kpcm = FALSE;
  self->stereo = TRUE;
  kdec_stop (self);
  packer_free (self);
  post_media_info (self, FALSE);
  return decoder_open (self);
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

/* ---- data flow ---- */

static GstFlowReturn
chain (GstPad * pad, GstObject * parent, GstBuffer * buf)
{
  GstEarcPass *self = (GstEarcPass *) parent;
  if (!gst_buffer_get_size (buf)) {     /* nothing to parse; empty data would drain FFmpeg */
    gst_buffer_unref (buf);
    return GST_FLOW_OK;
  }
  /* the sound settings changed: the mode follows at once, both ways (without the TV's decoder it
   * stays decoding) */
  gboolean want = g_atomic_int_get (&self->want) && self->receiver_ok && !self->fallback;
  if (self->bitstream != want && (self->bitstream || self->kmode)
      && !set_mode (self, want, "the sound settings changed")) {
    gst_buffer_unref (buf);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  if (self->kmode && !self->kpcm ? !self->mux : !self->dctx) {
    gst_buffer_unref (buf);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  GstClockTime pts = GST_BUFFER_PTS (buf);
  /* in the log, at most 20 per input: a discontinuity or a jump of the input (a stream's segment
   * boundary, a frame lost upstream), the places to look at for a click or a dropout */
  if (GST_CLOCK_TIME_IS_VALID (pts)) {
    gboolean discont = GST_BUFFER_FLAG_IS_SET (buf, GST_BUFFER_FLAG_DISCONT);
    if (GST_CLOCK_TIME_IS_VALID (self->in_pts) && self->in_notes < 20 && (discont
            || pts < self->in_pts || pts - self->in_pts > GST_SECOND / 2)) {
      self->in_notes++;
      elog ("input %s at %" GST_TIME_FORMAT ", the one before at %" GST_TIME_FORMAT,
          discont ? "discontinuity" : "jump", GST_TIME_ARGS (pts), GST_TIME_ARGS (self->in_pts));
    }
    self->in_pts = pts;
  }
  GstMapInfo map;
  gboolean ok = TRUE;
  if (gst_buffer_map (buf, &map, GST_MAP_READ)) {
    if (map.size) {
      const guint8 *data = map.data;
      gsize size = map.size;
      if (self->direct)         /* from the first buffer that is not one frame on: the parser */
        self->direct = whole_frame (self->codec, data, size);
      if (self->mux) {          /* MAT frames for the TV's decoder, or the DTS link */
        split (self, self->parser, self->pctx, pack_frame, data, size, pts);
        avio_flush (self->mux->pb);
        /* DTS the link cannot carry: decode, from this buffer on. DTS-HD type IV bursts carry
         * DTS with its core, 16-bit big-endian, at 48 kHz or a multiple: not DTS Express (no
         * core), 14-bit or little-endian DTS (DTS CDs), or DTS at 44.1 kHz. */
        if (self->bitstream && self->unpacked >= UNPACKED_MAX) {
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
  if (self->kmode) {
    if (self->kpcm)
      kdec_pcm (self);
    else
      kdec_feed (self);
    return kdec_push (self);
  }
  return push_pcm (self);
}

static void
drain (GstEarcPass * self)
{
  if (self->mux) {
    split (self, self->parser, self->pctx, pack_frame, NULL, 0, GST_CLOCK_TIME_NONE);
    avio_flush (self->mux->pb);
    kdec_feed (self);
    if (self->kfeed)
      kdec_drain (self);
    else
      kdec_push (self);
  }
  if (self->dctx) {
    split (self, self->dparser, self->dpctx, decode_frame, NULL, 0, GST_CLOCK_TIME_NONE);
    decode_frame (self, NULL, 0, GST_CLOCK_TIME_NONE);
    if (self->kmode) {
      kdec_pcm (self);
      kdec_push (self);
    } else {
      push_pcm (self);
    }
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
      self->in_pts = GST_CLOCK_TIME_NONE;
      self->in_notes = 0;
      gst_event_unref (event);
      self->receiver_ok = receiver_takes (self->codec);
      gboolean want = g_atomic_int_get (&self->want) && self->receiver_ok && !self->fallback;
      return set_mode (self, want, !self->mux && !self->dctx ? "start" : "new input");
    }
    case GST_EVENT_STREAM_START:{
      const gchar *sid;
      gst_event_parse_stream_start (event, &sid);
      g_free (self->stream_id);
      self->stream_id = g_strdup (sid);
      /* A new input while decoding (decodebin3 keeps this element for a change between TrueHD and
       * DTS tracks) decodes to PCM again (FFmpeg's, or the TV decoder's before), and a new stream id
       * made it restart the renderer about a second later ("Restart renderer - audio track
       * changed"), after the codec report and the eARC routing update of the change, and the
       * output stayed silent for the rest of the playback (suite case S13, every time). So the
       * sink gets its own stream start again, which it ignores. Not when this element comes in
       * after another decoder: the sink reopens its renderer for the caps then, and without the
       * restart a second later the sound stayed silent in one sequence (S12, every time). */
      if ((self->dctx || self->kmode) && !self->bitstream && self->sink_pad) {
        GstEvent *cur = gst_pad_get_sticky_event (self->sink_pad, GST_EVENT_STREAM_START, 0);
        if (cur) {
          elog ("new input while decoding: the sink keeps its stream id");
          gst_event_unref (event);
          event = cur;
        }
      }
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
      if (self->kd) {
        g_atomic_int_set (&self->kflushing, 1);
        lgkdec_flush (self->kd);
        kdec_drop (self);
        if (!self->kfeed) {
          self->kdue = 0;
          kdec_silence (self, GST_SECOND / 50);
        }
        self->kframes = 0;
        self->kpushed = 0;
        elog ("TV decoder flushed");
        g_mutex_lock (&self->klock);
        self->knext = self->kts0 = GST_CLOCK_TIME_NONE;
        g_mutex_unlock (&self->klock);
      }
      self->direct = -1;
      self->in_pts = GST_CLOCK_TIME_NONE;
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
  kdec_stop (self);
  sink_unhook (self);
  packer_free (self);
  decoder_free (self);
  self->caps_rate = 0;
  self->fallback = FALSE;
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
    /* EARCPASS_TV_DECODER=0: FFmpeg decodes, no passthrough */
    gchar *k = setting ("EARCPASS_TV_DECODER");
    self->kdec_enabled = !k || strcmp (k, "0");
    g_free (k);
    g_free (swap);
    memset (self->earc, 0xff, sizeof self->earc);
  }
  /* LG's sink, also when it is created after us (its index is the decoder slot to take) */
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
  g_async_queue_unref (self->kq);
  g_mutex_clear (&self->klock);
  g_free (self->ksilence);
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
  self->in_pts = GST_CLOCK_TIME_NONE;
  self->direct = -1;
  g_mutex_init (&self->lock);
  g_mutex_init (&self->klock);
  self->kq = g_async_queue_new_full ((GDestroyNotify) gst_buffer_unref);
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
