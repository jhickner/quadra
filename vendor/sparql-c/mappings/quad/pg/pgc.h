#ifndef PGC_H
#define PGC_H

#include <libpq-fe.h>
#include <stddef.h>

#include "sparql.h"
#include "spc.h"
#include "spd_pg.h"
#include "spm_quad.h"

#define XSD "http://www.w3.org/2001/XMLSchema#"
#define RDFNS "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
#define VMAX "9223372036854775807"

typedef struct {
  char *p;
  size_t n, cap;
} buf;

void bputn(buf *b, const char *s, size_t n);
void bput(buf *b, const char *s);
void bputc(buf *b, char c);
void bprintf(buf *b, const char *fmt, ...);
void bsqlstr(buf *b, const char *s);
void bfree(buf *b);

typedef struct ablk ablk;

typedef struct {
  int k;
  char *v, *dt, *lang;
  long long id;
} cterm;

typedef struct {
  char *key;
  long long id;
} tcent;

typedef struct {
  tcent *t;
  int n, cap;
} tcache;

typedef struct pgc {
  PGconn *db;
  char *base;
  char err[2048];
  ablk *arena;
  cterm *consts;
  int nconst, cconst;
  tcache cc, pf;
  long long *cpreds;
  int ncpreds;
  int cpreds_loaded;
  long long *ps_p;
  double *ps_n, *ps_s, *ps_o;
  int nps, cps;
  double ps_total;
  int ps_loaded;
  long long *pd_p;
  unsigned char *pd_f;
  int npd, pd_loaded, pd_any;
  tcache tc;
  char salt[40];
  spm_quad_host qh;
  spd_pg_host dh;
  spm_quad q;
} pgc;

void *pa(pgc *c, size_t n);
char *pdup(pgc *c, const char *s);
char *pfmt(pgc *c, const char *fmt, ...);
char *pbuf(pgc *c, buf *b);

int cerr(pgc *c, const char *fmt, ...);

PGresult *dbq(pgc *c, const char *sql);
int dbx(pgc *c, const char *sql);
PGresult *dbqp(pgc *c, const char *sql, int n, const char *const *vals);

long long term_lookup(pgc *c, int k, const char *v, const char *dt, const char *lang, int intern);
int term_prefetch(pgc *c, const sp_node *root);
void term_prefetch_end(pgc *c);

void pgc_init(pgc *c, PGconn *db);
void pgc_reset(pgc *c);
void pgc_clear(pgc *c);
void pgc_flush(pgc *c);
int pgc_load_stats(pgc *c);
void pgc_spc(pgc *c, spc *k);
int pgc_spc_err(pgc *c, spc *k);

int rdf_load(pgc *c, const char *path, const char *base, long long graph, long long version, int syntax_hint);
char *file_uri(const char *path);

int run_update(pgc *c, const sp_request *req, long long *version);
long long begin_version(pgc *c, const char *action, const char *params);
int finish_version(pgc *c, long long v);

#endif
