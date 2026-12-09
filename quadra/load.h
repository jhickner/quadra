#ifndef QUADRA_LOAD_H
#define QUADRA_LOAD_H

#include "store.h"
#include "validate.h"

typedef int (*quadra_load_post)(void *ctx, PGconn *db, long long version, long long adds, long long retires, const char *hash, long long statements,
                                quadra_err *e);

typedef struct {
  const char *const *files;
  int nfiles;
  const char *graph, *base, *syntax, *action, *params;
  const char *const *graphs;
  int ngraphs;
  const char *const *graph_prefixes;
  int nprefixes;
  int replace;
  const quadra_validator *validator;
  quadra_validate_req vreq;
  quadra_load_post post;
  void *post_ctx;
} quadra_load_req;

qj *quadra_load(quadra_conn *c, const quadra_load_req *r, quadra_arena *a, quadra_err *e);

#endif
