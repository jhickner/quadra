#ifndef QUADRA_EMBED_H
#define QUADRA_EMBED_H

#include "json.h"

enum { QUADRA_EMBED_DOCUMENT, QUADRA_EMBED_QUERY };

typedef struct quadra_embedder {
  void *self;
  const char *model, *backend, *device;
  int dim;
  int (*embed)(void *self, int task, const char *const *texts, int n, float *out, quadra_err *e);
  void (*free)(void *self);
} quadra_embedder;

typedef struct {
  const char *url, *model, *doc_prefix, *query_prefix, *model_path;
  int dim, batch, threads, cpu_only;
  double timeout_s;
} quadra_embed_opts;

const char *quadra_embed_default_model(void);
quadra_embedder *quadra_embed_local(const quadra_embed_opts *o, quadra_err *e);
int quadra_embed(quadra_embedder *em, int task, const char *const *texts, int n, float *out, quadra_err *e);
void quadra_embedder_free(quadra_embedder *em);

#endif
