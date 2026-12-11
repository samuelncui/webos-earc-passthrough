/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A front end to the TV's own audio decoder for media (/dev/lg/adec0), the way LG's ac3_audiodec
 * uses it for E-AC3: frames go in through LG's module IPC library (libaa: an appsrc and two
 * appsinks connected to the decoder in the DSP), decoded PCM and pass-through data come back
 * through callbacks on libaa's handler thread. */
#ifndef LGKDEC_H
#define LGKDEC_H

#include <stddef.h>
#include <stdint.h>

/* the decoder codecs as the TV's kernel is built (y26 board: no DTS) */
#define LGKDEC_CODEC_EAC3 3
#define LGKDEC_CODEC_MAT 5

typedef struct lgkdec lgkdec;

typedef struct {
  /* data from the decoder's PCM output (port 0) or its pass-through output (port 1): type 0 PCM,
   * 1 ES (IEC 61937 bursts), 2 and 3 metadata; timestamp in ns, -1 if none; the data is only
   * valid during the call */
  void (*data) (void *user, int port, int type, const uint8_t * data, size_t size, int64_t ts);
  /* an event from the decoder (its first event describes the format), as LG prints it */
  void (*event) (void *user, int port, const char *text);
} lgkdec_callbacks;

/* open slot (another slot if it is taken and any is 1) and start decoding codec; NULL and *err
 * set to a message on failure */
lgkdec *lgkdec_open (int slot, int any, unsigned int codec, const lgkdec_callbacks * cb,
    void *user, const char **err);
int lgkdec_slot (const lgkdec * d);
/* one frame; ts in ns (-1 if none). Blocks while the decoder is full. */
int lgkdec_feed (lgkdec * d, const uint8_t * data, size_t size, int64_t ts);
/* drop what is queued (a seek): the decoder sends its flush back through the event callback */
void lgkdec_flush (lgkdec * d);
/* end of stream */
void lgkdec_eos (lgkdec * d);
/* stop, disconnect, close: the DSP's graph as it was and the slot free */
void lgkdec_close (lgkdec * d);

#endif
