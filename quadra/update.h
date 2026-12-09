#ifndef QUADRA_UPDATE_H
#define QUADRA_UPDATE_H

#include "store.h"

typedef struct {
  int apply;
  const char *expect, *action, *params, *base, *graph_map;
  const char *const *allow_load;
  int nallow;
  const char *const *checks;
  int nchecks;
  int (*hook)(void *ctx, PGconn *db, quadra_arena *a, qj **out, quadra_err *e);
  void *hook_ctx;
  int union_default;
} quadra_update_opts;

qj *quadra_update(quadra_conn *c, const char *text, const quadra_update_opts *o, quadra_arena *a, quadra_err *e);

#endif
