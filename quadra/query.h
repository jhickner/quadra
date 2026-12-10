#ifndef QUADRA_QUERY_H
#define QUADRA_QUERY_H

#include "store.h"

typedef struct {
  long long as_of;
  const char *const *acl;
  int nacl, acl_on;
  const char *allow_sql;
  int acl_all;
  int union_default;
  const char *base;
  long long limit;
  int timeout_ms, max_patterns;
  double max_cost;
  const char *const *settings;
  int nsettings;
  int no_txn;
} quadra_query_opts;

typedef struct {
  int form;
  char **vars;
  int nvars;
  char *sql;
  double cost;
} quadra_plan;

typedef int (*quadra_row_fn)(void *ctx, const char *const *vals, int n);

void quadra_query_opts_init(quadra_query_opts *o);
int quadra_query_plan(quadra_conn *c, const char *text, size_t n, const quadra_query_opts *o, quadra_arena *a, quadra_plan *p, quadra_err *e);
int quadra_plan_compile(quadra_conn *c, const void *sp_query, const quadra_query_opts *o, quadra_arena *a, quadra_plan *p, quadra_err *e);
int quadra_query_rows(quadra_conn *c, const quadra_plan *p, long long limit, int batch, quadra_row_fn fn, void *ctx, quadra_err *e);
void quadra_query_end(quadra_conn *c);
qj *quadra_query_json(quadra_conn *c, const char *text, size_t n, const quadra_query_opts *o, quadra_arena *a, quadra_err *e);
qj *quadra_plan_result(quadra_conn *c, const quadra_plan *p, long long limit, quadra_arena *a, quadra_err *e);
qj *quadra_query_explain(quadra_conn *c, const quadra_plan *p, int analyze, quadra_arena *a, quadra_err *e);
const char *quadra_form_name(int form);

#endif
