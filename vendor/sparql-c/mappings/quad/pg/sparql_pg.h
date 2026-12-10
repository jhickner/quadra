#ifndef SPARQL_PG_H
#define SPARQL_PG_H

#include <libpq-fe.h>

#include "sparql.h"

#define SPG_VERSION "1.0.0"

typedef struct spg spg;

spg *spg_open(PGconn *db);
void spg_close(spg *g);
void spg_reset(spg *g);
void spg_clear(spg *g);
void spg_flush(spg *g);
int spg_prime(spg *g);
const char *spg_errmsg(const spg *g);

int spg_install(spg *g, const char **lib_schema);
int spg_store_exists(spg *g, const char *schema, int *exists);
int spg_store_create(spg *g, const char *schema);
int spg_store_use(spg *g, const char *schema);
int spg_register_closure(spg *g, const char *iri);
int spg_register_function(spg *g, const char *iri, const char *sql_name, int nargs);
int spg_register_knn(spg *g, const char *iri, const char *sql_template);
int spg_register_knn_score(spg *g, const char *iri, const char *fn_iri);
int spg_register_knn_column(spg *g, const char *iri, const char *fn_iri, const char *col);

long long spg_iri_id(spg *g, const char *iri, int intern);

typedef struct {
  long long as_of;
  int fixed_order;
  const char *const *allow;
  int nallow;
  const char *allow_sql;
  int union_default;
  const char *base;
} spg_opts;

void spg_opts_init(spg_opts *o);

typedef struct {
  int form;
  char *sql;
  char *decode_sql;
  char *ids_sql;
  char *decoded;
  int ncols;
  char **vars;
  int nvars;
} spg_plan;

int spg_compile(spg *g, const sp_query *q, const spg_opts *o, spg_plan *out);
void spg_plan_free(spg_plan *p);
const char *spg_decode_ids_sql(void);

long long spg_version_begin(spg *g, const char *action, const char *params);
int spg_version_finish(spg *g, long long version);
int spg_load(spg *g, const char *path, const char *base, const char *graph, long long version);
int spg_update(spg *g, const sp_request *req, const spg_opts *o, long long *version);

const char *spg_schema_sql(void);
const char *spg_funcs_sql(void);

#endif
