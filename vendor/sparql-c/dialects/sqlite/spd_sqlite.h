#ifndef SPD_SQLITE_H
#define SPD_SQLITE_H

#include "spc.h"

enum {
  SPD_K_IRI = 1,
  SPD_K_BNODE,
  SPD_K_STRING,
  SPD_K_BOOLEAN,
  SPD_K_DECIMAL,
  SPD_K_INTEGER,
  SPD_K_DOUBLE,
  SPD_K_FLOAT,
  SPD_K_DATETIME
};

typedef struct {
  void *ctx;
  int (*kcode)(void *ctx, const char *t, int tn, int lang, long long *k);
} spd_sqlite_host;

extern const spc_dialect spd_sqlite;

int spd_sqlite_const_k(spc *c, const sp_node *n, long long *k);

#endif
