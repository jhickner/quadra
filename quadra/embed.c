#include "embed.h"

#include <stdlib.h>
#include <string.h>

#ifndef QUADRA_EMBED_MODEL_PATH
#define QUADRA_EMBED_MODEL_PATH ""
#endif

const char *quadra_embed_default_model(void) {
  const char *p = getenv("QUADRA_EMBED_MODEL");
  return p && *p ? p : QUADRA_EMBED_MODEL_PATH;
}

#ifdef QUADRA_EMBED
#include "qembed.h"

static void elog(void *ctx, int level, const char *msg) {
  (void)ctx;
  quadra_log(level >= QEMBED_LOG_ERROR ? QUADRA_ERROR : level >= QEMBED_LOG_WARN ? QUADRA_WARN : QUADRA_DEBUG, "embed: %s", msg);
}

static int qe_embed(void *self, int task, const char *const *texts, int n, float *out, quadra_err *e) {
  qembed_err qe = {0};
  if (qembed_embed(self, task == QUADRA_EMBED_QUERY ? QEMBED_QUERY : QEMBED_DOCUMENT, texts, n, out, &qe))
    return quadra_fail(e, qe.status ? qe.status : 500, "%s", qe.msg);
  return 0;
}

static void qe_free(void *self) { qembed_free(self); }

quadra_embedder *quadra_embed_local(const quadra_embed_opts *o, quadra_err *e) {
  qembed_opts qo;
  memset(&qo, 0, sizeof qo);
  qo.model_path = o->model_path;
  qo.model_id = o->model;
  qo.dim = o->dim;
  qo.threads = o->threads;
  qo.cpu_only = o->cpu_only;
  qo.doc_prefix = o->doc_prefix;
  qo.query_prefix = o->query_prefix;
  qo.log = elog;
  qembed *h = 0;
  qembed_err qe = {0};
  if (qembed_open(&qo, &h, &qe)) {
    quadra_fail(e, qe.status ? qe.status : 500, "%s", qe.msg);
    return 0;
  }
  quadra_embedder *em = calloc(1, sizeof *em);
  if (!em) abort();
  em->self = h;
  em->model = qembed_model_id(h);
  em->dim = qembed_dim(h);
  em->backend = qembed_backend(h);
  em->device = qembed_device(h);
  quadra_log(QUADRA_INFO, "embed: %s on %s, %s", em->model, em->backend, em->device);
  em->embed = qe_embed;
  em->free = qe_free;
  return em;
}
#else
quadra_embedder *quadra_embed_local(const quadra_embed_opts *o, quadra_err *e) {
  (void)o;
  quadra_fail(e, 503, "this quadra was built without the in-process embedder (make EMBED=1)");
  return 0;
}
#endif
