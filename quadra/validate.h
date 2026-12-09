#ifndef QUADRA_VALIDATE_H
#define QUADRA_VALIDATE_H

#include <libpq-fe.h>

#include "json.h"

typedef struct {
  const char *focus_sql;
  const char *shapes_graph;
  const char *shapes_ttl;
  int limit;
} quadra_validate_req;

typedef struct {
  void *self;
  int (*check)(void *self, PGconn *db, const quadra_validate_req *r, quadra_arena *a, qj **violations, int *shapes, quadra_err *e);
  void (*free)(void *self);
} quadra_validator;

quadra_validator quadra_validator_default(void);
int quadra_validate(const quadra_validator *v, PGconn *db, const quadra_validate_req *r, quadra_arena *a, qj **violations, int *shapes, quadra_err *e);

#endif
