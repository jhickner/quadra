#ifndef QUADRA_STORE_H
#define QUADRA_STORE_H

#include <libpq-fe.h>

#include "sparql_pg.h"
#include "json.h"

#define QUADRA_VMAX "9223372036854775807"
#define QUADRA_RO_BASE 4611686018427387904LL

typedef struct quadra_app quadra_app;

typedef struct quadra_conn {
  PGconn *pg;
  spg *g;
  int read_only, ro_ready;
  const char *fns, *knn_iri, *knn_sql;
  char vis[4][17];
  long long vis_t[4], vis_tick, sgen;
  char *pre;
} quadra_conn;

typedef struct {
  const char *url, *schema, *options;
  int read_only;
} quadra_conn_opts;

quadra_conn *quadra_conn_open(const quadra_conn_opts *o, const char **lib, quadra_err *e);
void quadra_conn_close(quadra_conn *c);
int quadra_conn_ok(quadra_conn *c);
int quadra_conn_use(quadra_conn *c, const char *schema, const char *fns, const char *knn_iri, const char *knn_sql, quadra_err *e);
int quadra_conn_fail(quadra_conn *c, quadra_err *e);

qj *quadra_pg_rows(quadra_arena *a, PGresult *r);
qj *quadra_pg_value(quadra_arena *a, PGresult *r, int row, int col);
qj *quadra_exec(quadra_arena *a, PGconn *c, const char *sql, int n, const char *const *params, quadra_err *e);
int quadra_exec_cmd(PGconn *c, const char *sql, int n, const char *const *params, long long *rows, quadra_err *e);
char *quadra_pg_array(quadra_arena *a, const qj *arr);

void quadra_copy_start(quadra_buf *b);
void quadra_copy_row(quadra_buf *b, int nfields);
void quadra_copy_int8(quadra_buf *b, long long v);
void quadra_copy_text(quadra_buf *b, const char *s, size_t n);
void quadra_copy_vec(quadra_buf *b, const float *v, int dim);
int quadra_copy_send(PGconn *c, const char *sql, quadra_buf *b, quadra_err *e);
char *quadra_pg_int_array(quadra_arena *a, const qj *arr);

typedef struct quadra_tids quadra_tids;
quadra_tids *quadra_tids_new(void);
void quadra_tids_clear(quadra_tids *t);
int quadra_tids_get(quadra_tids *t, const char *iri, long long *id);
void quadra_tids_put(quadra_tids *t, const char *iri, long long id);

void quadra_term_hash(int kind, const char *v, size_t vn, const char *dt, const char *lang, unsigned char out[32]);

#endif
