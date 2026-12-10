#ifndef SPD_PG_H
#define SPD_PG_H

#include "spc.h"

typedef struct {
  void *ctx;
  long long (*intern)(void *ctx, int k, const char *v, const char *dt, const char *lang);
  const char *salt;
  const char *(*ext)(void *ectx, const char *iri, int nargs);
  void *ectx;
  long long (*lookup)(void *ctx, int k, const char *v, const char *dt, const char *lang);
} spd_pg_host;

extern const spc_dialect spd_pg;

int spd_pg_lit(const sp_node *n, int *k, const char **dt, const char **lang);
long long spd_pg_const_id(spc *c, const sp_node *n);

#endif
