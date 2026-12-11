/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Front end to the TV's audio decoder for media; see lgkdec.h. The ioctls are the kernel's
 * (kdriver core/aud: aud_kapi_decoder.h, driver.c, aapi_media.c), the IPC calls libaa's
 * (kdriver core/aud/common: imc/aimc.h, manager/, buffer/data.h; libaabase's appsrc and appsink
 * modules as LG's libgstlgaudiodec calls them). */
#include "lgkdec.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define ADEC_IOC_MAGIC 'D'
#define ADEC_IOW_SET_INDEX _IOW (ADEC_IOC_MAGIC, 1, int)
#define ADEC_IOW_SET_CODEC _IOW (ADEC_IOC_MAGIC, 2, unsigned int)
#define ADEC_IOR_GET_UID _IOR (ADEC_IOC_MAGIC, 4, unsigned int)
#define ADEC_IO_START _IO (ADEC_IOC_MAGIC, 5)
#define ADEC_IO_STOP _IO (ADEC_IOC_MAGIC, 6)
#define ADEC_IOW_SET_INPUT _IOW (ADEC_IOC_MAGIC, 13, unsigned int)
#define ADEC_IOW_SET_PROC_ID _IOW (ADEC_IOC_MAGIC, 28, unsigned int)
#define ADEC_INPUT_SYSTEM 10
#define ADEC_SLOTS 2

/* libaudcommon, libaa, libaabase */
struct aud_object { unsigned int user, type; void (*destroy) (struct aud_object *); };
struct aud_data {
  struct aud_object object;
  struct { int type; unsigned int index, timestamp; unsigned long long timestamp64; unsigned int flag; } info;
  void *caller;
  unsigned int size;
  unsigned char *data;
};
struct aud_event;
struct aud_module;
struct aimc;
struct registry;
struct aud_connector;
struct module_appsink_callback {
  int (*handle_data) (void *user, int port, struct aud_data *);
  int (*handle_event) (void *user, int port, struct aud_event *);
};
struct aimc *aimc_create (void);
int aimc_create_handler (struct aimc *);
void aimc_finalize (struct aimc *);
int aimc_handler_sync (struct aimc *);
unsigned int aimc_get_processor_id (struct aimc *);
unsigned int aimc_module_create (struct aimc *, const char *, int);
int aimc_module_destroy (struct aimc *, unsigned int);
int aimc_module_connect (struct aimc *, unsigned int, int, unsigned int, int);
int aimc_module_disconnect_output (struct aimc *, unsigned int, int);
int aimc_module_disconnect_input (struct aimc *, unsigned int, int);
struct registry *ModuleRegistry_Init (struct aimc *);
void ModuleRegistry_Cleanup (struct registry *);
struct aud_module *ModuleRegistry_SearchInstByUid (const unsigned int);
struct aud_connector *Connector_Create (int, struct aimc *);
void Connector_Destroy (struct aud_connector *);
struct aud_data *aud_data_new (int);
struct aud_event *aud_event_new_first (void);
struct aud_event *aud_event_new_last (void);
struct aud_event *aud_event_new_flush (void);
struct aud_event *aud_event_new_flush_async (void);
struct aud_object *aud_object_get (struct aud_object *);
void aud_object_put (struct aud_object *);
char *aud_event_str (struct aud_event *);
int module_appsrc_push_data (struct aud_module *, struct aud_data *, _Bool);
int module_appsrc_push_event (struct aud_module *, struct aud_event *);
int module_appsink_set_callback (struct aud_module *, struct module_appsink_callback *, void *);

struct sink_ctx {
  lgkdec *d;
  int port;
};

struct lgkdec {
  int fd, slot, started, fed;
  struct aimc *imc;
  struct registry *reg;
  struct aud_connector *con;
  unsigned int src, snk[2], dec;
  struct aud_module *m_src, *m_snk[2];
  struct sink_ctx ctx[2];
  struct module_appsink_callback mcb;
  lgkdec_callbacks cb;
  void *user;
};

static int
on_data (void *user, int port, struct aud_data *a)
{
  struct sink_ctx *c = user;
  int64_t ts = a->info.timestamp == 0xffffffffu ? -1 : (int64_t) a->info.timestamp64;
  if (c->d->cb.data)
    c->d->cb.data (c->d->user, c->port, a->info.type, a->data, a->size, ts);
  return 0;
}

static int
on_event (void *user, int port, struct aud_event *e)
{
  struct sink_ctx *c = user;
  if (c->d->cb.event) {
    char *s = aud_event_str (e);
    c->d->cb.event (c->d->user, c->port, s ? s : "?");
    free (s);
  }
  return 1;   /* not handled: the module goes on with it */
}

lgkdec *
lgkdec_open (int slot, int any, unsigned int codec, const lgkdec_callbacks * cb, void *user,
    const char **err)
{
  lgkdec *d = calloc (1, sizeof *d);
  if (!d) {
    *err = "no memory";
    return NULL;
  }
  d->slot = -1;
  d->cb = *cb;
  d->user = user;
  d->fd = open ("/dev/lg/adec0", O_RDWR | O_CLOEXEC);
  if (d->fd < 0) {
    *err = "cannot open /dev/lg/adec0";
    free (d);
    return NULL;
  }
  for (int k = 0; k < (any ? ADEC_SLOTS : 1) && d->slot < 0; k++) {
    int i = (slot + k) % ADEC_SLOTS;
    if (ioctl (d->fd, ADEC_IOW_SET_INDEX, &i) == 0) {
      d->slot = i;
    } else {
      /* the device's release closes the slot it was last given, whoever opened it: forget it */
      int none = -1;
      ioctl (d->fd, ADEC_IOW_SET_INDEX, &none);
    }
  }
  if (d->slot < 0) {
    *err = "no free decoder slot";
    lgkdec_close (d);
    return NULL;
  }
  d->imc = aimc_create ();
  if (!d->imc || aimc_create_handler (d->imc) < 0) {
    *err = "libaa: no IPC handler";
    lgkdec_close (d);
    return NULL;
  }
  d->reg = ModuleRegistry_Init (d->imc);
  unsigned int pid = aimc_get_processor_id (d->imc);
  d->con = Connector_Create (pid, d->imc);
  if (ioctl (d->fd, ADEC_IOW_SET_PROC_ID, &pid) < 0 || ioctl (d->fd, ADEC_IOW_SET_CODEC, &codec) < 0) {
    *err = "decoder set-up failed";
    lgkdec_close (d);
    return NULL;
  }
  d->src = aimc_module_create (d->imc, "appsrc", 0);
  d->snk[0] = aimc_module_create (d->imc, "appsink", 0);
  d->snk[1] = aimc_module_create (d->imc, "appsink", 0);
  aimc_handler_sync (d->imc);
  d->m_src = d->src ? ModuleRegistry_SearchInstByUid (d->src) : NULL;
  for (int i = 0; i < 2; i++)
    d->m_snk[i] = d->snk[i] ? ModuleRegistry_SearchInstByUid (d->snk[i]) : NULL;
  if (ioctl (d->fd, ADEC_IOR_GET_UID, &d->dec) < 0 || !d->dec || !d->m_src || !d->m_snk[0]
      || !d->m_snk[1]) {
    *err = "libaa: modules not created";
    lgkdec_close (d);
    return NULL;
  }
  if (aimc_module_connect (d->imc, d->src, 0, d->dec, 0) < 0
      || aimc_module_connect (d->imc, d->dec, 0, d->snk[0], 0) < 0
      || aimc_module_connect (d->imc, d->dec, 1, d->snk[1], 0) < 0) {
    *err = "libaa: connect failed";
    lgkdec_close (d);
    return NULL;
  }
  d->mcb.handle_data = on_data;
  d->mcb.handle_event = on_event;
  for (int i = 0; i < 2; i++) {
    d->ctx[i].d = d;
    d->ctx[i].port = i;
    module_appsink_set_callback (d->m_snk[i], &d->mcb, &d->ctx[i]);
  }
  unsigned int input = ADEC_INPUT_SYSTEM;
  ioctl (d->fd, ADEC_IOW_SET_INPUT, &input);
  module_appsrc_push_event (d->m_src, aud_event_new_first ());
  if (ioctl (d->fd, ADEC_IO_START) < 0) {
    *err = "decoder start failed";
    lgkdec_close (d);
    return NULL;
  }
  d->started = 1;
  return d;
}

int
lgkdec_slot (const lgkdec * d)
{
  return d->slot;
}

int
lgkdec_feed (lgkdec * d, const uint8_t * data, size_t size, int64_t ts)
{
  /* a first event again before the first frame after the start or a flush, as LG's decoder
   * element does: after a flush the decoder takes nothing without one */
  if (!d->fed) {
    module_appsrc_push_event (d->m_src, aud_event_new_first ());
    d->fed = 1;
  }
  struct aud_data *a = aud_data_new ((int) size);
  if (!a)
    return -1;
  memcpy (a->data, data, size);
  a->info.type = 1;     /* ES */
  if (ts >= 0) {
    a->info.timestamp = (unsigned int) ((uint64_t) ts / 10 * 9 / 10000);       /* 90 kHz */
    a->info.timestamp64 = (unsigned long long) ts;
  } else {
    a->info.timestamp = 0xffffffffu;
  }
  int r = module_appsrc_push_data (d->m_src, (struct aud_data *) aud_object_get (&a->object), true);
  aud_object_put (&a->object);
  return r;
}

void
lgkdec_flush (lgkdec * d)
{
  module_appsrc_push_event (d->m_src, aud_event_new_flush_async ());
  module_appsrc_push_event (d->m_src, aud_event_new_flush ());
  d->fed = 0;
}

void
lgkdec_eos (lgkdec * d)
{
  module_appsrc_push_event (d->m_src, aud_event_new_last ());
}

void
lgkdec_close (lgkdec * d)
{
  if (!d)
    return;
  if (d->started) {
    ioctl (d->fd, ADEC_IO_STOP);
    lgkdec_flush (d);
  }
  if (d->imc) {
    if (d->src) {
      aimc_module_disconnect_output (d->imc, d->src, 0);
      aimc_module_destroy (d->imc, d->src);
    }
    for (int i = 0; i < 2; i++)
      if (d->snk[i]) {
        aimc_module_disconnect_input (d->imc, d->snk[i], 0);
        aimc_module_destroy (d->imc, d->snk[i]);
      }
    if (d->con)
      Connector_Destroy (d->con);
    if (d->reg)
      ModuleRegistry_Cleanup (d->reg);
    aimc_finalize (d->imc);
  }
  if (d->fd >= 0)
    close (d->fd);  /* frees the slot (the kernel closes it with the device) */
  free (d);
}
