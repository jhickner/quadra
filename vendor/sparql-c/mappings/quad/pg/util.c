#include "pgc.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ablk {
  ablk *next;
};

static void *xrealloc(void *p, size_t n) {
  void *r = realloc(p, n);
  if (!r) {
    fprintf(stderr, "out of memory\n");
    exit(3);
  }
  return r;
}

void bputn(buf *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap * 2 : 256;
    while (cap < b->n + n + 1) cap *= 2;
    b->p = xrealloc(b->p, cap);
    b->cap = cap;
  }
  memcpy(b->p + b->n, s, n);
  b->n += n;
  b->p[b->n] = 0;
}

void bput(buf *b, const char *s) { bputn(b, s, strlen(s)); }

void bputc(buf *b, char c) { bputn(b, &c, 1); }

void bprintf(buf *b, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  char tmp[512];
  int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
  va_end(ap);
  if (n < (int)sizeof tmp) {
    bputn(b, tmp, (size_t)n);
    return;
  }
  char *big = xrealloc(0, (size_t)n + 1);
  va_start(ap, fmt);
  vsnprintf(big, (size_t)n + 1, fmt, ap);
  va_end(ap);
  bputn(b, big, (size_t)n);
  free(big);
}

void bsqlstr(buf *b, const char *s) {
  bputc(b, '\'');
  for (; *s; s++) {
    if (*s == '\'') bputc(b, '\'');
    bputc(b, *s);
  }
  bputc(b, '\'');
}

void bfree(buf *b) {
  free(b->p);
  b->p = 0;
  b->n = b->cap = 0;
}

void *pa(pgc *c, size_t n) {
  ablk *b = xrealloc(0, sizeof *b + n + 1);
  memset(b + 1, 0, n + 1);
  b->next = c->arena;
  c->arena = b;
  return b + 1;
}

char *pdup(pgc *c, const char *s) {
  size_t n = strlen(s);
  char *r = pa(c, n);
  memcpy(r, s, n);
  return r;
}

char *pfmt(pgc *c, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(0, 0, fmt, ap);
  va_end(ap);
  char *r = pa(c, (size_t)n);
  va_start(ap, fmt);
  vsnprintf(r, (size_t)n + 1, fmt, ap);
  va_end(ap);
  return r;
}

char *pbuf(pgc *c, buf *b) {
  char *r = pdup(c, b->p ? b->p : "");
  bfree(b);
  return r;
}

int cerr(pgc *c, const char *fmt, ...) {
  if (c->err[0]) return 0;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(c->err, sizeof c->err, fmt, ap);
  va_end(ap);
  return 0;
}

PGresult *dbq(pgc *c, const char *sql) {
  if (getenv("PGC_TRACE")) fprintf(stderr, "SQL: %s\n", sql);
  PGresult *r = PQexec(c->db, sql);
  ExecStatusType st = PQresultStatus(r);
  if (st != PGRES_TUPLES_OK && st != PGRES_COMMAND_OK) {
    cerr(c, "postgres: %s", PQresultErrorMessage(r));
    if (getenv("PGC_DEBUG")) fprintf(stderr, "SQL: %s\n", sql);
    PQclear(r);
    return 0;
  }
  return r;
}

int dbx(pgc *c, const char *sql) {
  PGresult *r = dbq(c, sql);
  if (!r) return 0;
  PQclear(r);
  return 1;
}

PGresult *dbqp(pgc *c, const char *sql, int n, const char *const *vals) {
  PGresult *r = PQexecParams(c->db, sql, n, 0, vals, 0, 0, 0);
  ExecStatusType st = PQresultStatus(r);
  if (st != PGRES_TUPLES_OK && st != PGRES_COMMAND_OK) {
    cerr(c, "postgres: %s", PQresultErrorMessage(r));
    PQclear(r);
    return 0;
  }
  return r;
}

long long term_lookup(pgc *c, int k, const char *v, const char *dt, const char *lang, int intern) {
  dt = dt ? dt : "";
  lang = lang ? lang : "";
  for (int i = 0; i < c->nconst; i++) {
    cterm *t = &c->consts[i];
    if (t->k == k && !strcmp(t->v, v) && !strcmp(t->dt, dt) && !strcmp(t->lang, lang))
      return t->id;
  }
  char ks[8];
  snprintf(ks, sizeof ks, "%d", k);
  const char *vals[4] = {ks, v, dt, lang};
  PGresult *r = dbqp(c,
                     intern ? "select sp_intern(row($1::int2, $2, $3, $4)::rt)"
                            : "select id from term where h = sp_hash($1::int, $2, $3, $4)",
                     4, vals);
  if (!r) return -2;
  long long id = PQntuples(r) && !PQgetisnull(r, 0, 0) ? atoll(PQgetvalue(r, 0, 0)) : -1;
  PQclear(r);
  if (id < 0) return id;
  if (c->nconst == c->cconst) {
    c->cconst = c->cconst ? c->cconst * 2 : 32;
    c->consts = xrealloc(c->consts, sizeof *c->consts * (size_t)c->cconst);
  }
  c->consts[c->nconst++] = (cterm){k, pdup(c, v), pdup(c, dt), pdup(c, lang), id};
  return id;
}

static long long h_lookup(void *ctx, int k, const char *v, const char *dt, const char *lang);
static long long h_intern(void *ctx, int k, const char *v, const char *dt, const char *lang);
static int h_pstat(void *ctx, long long p, double *n, double *ns, double *no);
static int h_closure(void *ctx, long long p);
static int h_pdup(void *ctx, long long p);

void pgc_init(pgc *c, PGconn *db) {
  memset(c, 0, sizeof *c);
  c->db = db;
  snprintf(c->salt, sizeof c->salt, "%lx%lx", (unsigned long)rand(), (unsigned long)rand());
  c->qh = (spm_quad_host){c, h_lookup, h_pstat, h_closure, 0, 0, h_pdup, 0};
  c->dh = (spd_pg_host){c, h_intern, c->salt, 0, 0, h_lookup};
  spm_quad_init(&c->q, &c->qh);
}

static int pstat(pgc *c, long long p, double *n, double *ns, double *no) {
  if (!c->ps_loaded) {
    PGresult *r = dbq(c, "select coalesce(sum(n), 0) from pred_stats");
    if (!r) return 0;
    c->ps_total = atof(PQgetvalue(r, 0, 0));
    PQclear(r);
    c->ps_loaded = 1;
  }
  if (p < 0) {
    *n = c->ps_total;
    *ns = *no = 1;
    return 1;
  }
  for (int i = 0; i < c->nps; i++)
    if (c->ps_p[i] == p) {
      *n = c->ps_n[i], *ns = c->ps_s[i], *no = c->ps_o[i];
      return 1;
    }
  PGresult *r = dbq(c, pfmt(c, "select coalesce(sum(n), 0), coalesce(max(ns), 1), coalesce(max(no), 1) from pred_stats where p = %lld", p));
  if (!r) return 0;
  if (c->nps == c->cps) {
    c->cps = c->cps ? c->cps * 2 : 16;
    c->ps_p = realloc(c->ps_p, sizeof *c->ps_p * (size_t)c->cps);
    c->ps_n = realloc(c->ps_n, sizeof *c->ps_n * (size_t)c->cps);
    c->ps_s = realloc(c->ps_s, sizeof *c->ps_s * (size_t)c->cps);
    c->ps_o = realloc(c->ps_o, sizeof *c->ps_o * (size_t)c->cps);
  }
  c->ps_p[c->nps] = p;
  *n = c->ps_n[c->nps] = atof(PQgetvalue(r, 0, 0));
  *ns = c->ps_s[c->nps] = atof(PQgetvalue(r, 0, 1));
  *no = c->ps_o[c->nps] = atof(PQgetvalue(r, 0, 2));
  c->nps++;
  PQclear(r);
  return 1;
}

static int pred_dup(pgc *c, long long p) {
  if (!c->pd_loaded) {
    c->pd_loaded = 1;
    c->pd_any = 1;
    PGresult *r = dbq(c, "select exists (select 1 from pg_attribute where attrelid = to_regclass('pred_stats') and attname = 'nd' and not attisdropped)");
    if (!r) return 1;
    int have = PQntuples(r) && PQgetvalue(r, 0, 0)[0] == 't';
    PQclear(r);
    if (!have || !(r = dbq(c, "select p, bool_or(nd is null or nd > 0) from pred_stats group by p"))) return 1;
    c->npd = PQntuples(r);
    c->pd_p = pa(c, sizeof *c->pd_p * (size_t)(c->npd + 1));
    c->pd_f = pa(c, (size_t)c->npd + 1);
    c->pd_any = c->npd == 0;
    for (int i = 0; i < c->npd; i++) {
      c->pd_p[i] = atoll(PQgetvalue(r, i, 0));
      c->pd_f[i] = PQgetvalue(r, i, 1)[0] == 't';
      c->pd_any |= c->pd_f[i];
    }
    PQclear(r);
  }
  if (p < 0) return c->pd_any;
  for (int i = 0; i < c->npd; i++)
    if (c->pd_p[i] == p) return c->pd_f[i];
  return 1;
}

static int closure_pred(pgc *c, long long p) {
  if (!c->cpreds_loaded) {
    PGresult *r = dbq(c, "select p from closure_pred");
    if (!r) return 0;
    c->ncpreds = PQntuples(r);
    c->cpreds = pa(c, sizeof *c->cpreds * (size_t)(c->ncpreds + 1));
    for (int i = 0; i < c->ncpreds; i++) c->cpreds[i] = atoll(PQgetvalue(r, i, 0));
    PQclear(r);
    c->cpreds_loaded = 1;
  }
  for (int i = 0; i < c->ncpreds; i++)
    if (c->cpreds[i] == p) return 1;
  return 0;
}

static long long h_lookup(void *ctx, int k, const char *v, const char *dt, const char *lang) { return term_lookup(ctx, k, v, dt, lang, 0); }
static int h_pdup(void *ctx, long long p) { return pred_dup(ctx, p); }
static long long h_intern(void *ctx, int k, const char *v, const char *dt, const char *lang) { return term_lookup(ctx, k, v, dt, lang, 1); }
static int h_pstat(void *ctx, long long p, double *n, double *ns, double *no) { return pstat(ctx, p, n, ns, no); }
static int h_closure(void *ctx, long long p) { return closure_pred(ctx, p); }

void pgc_spc(pgc *c, spc *k) {
  spc_init(k, &spd_pg, &spm_quad_mapping);
  k->dctx = &c->dh;
  k->mctx = &c->q;
  k->host = c->base;
}

int pgc_spc_err(pgc *c, spc *k) {
  if (k->rc == SPC_ERROR && k->err) return cerr(c, "%s", k->err);
  if (k->rc) return cerr(c, "out of memory");
  return 1;
}

void pgc_reset(pgc *c) {
  while (c->arena) {
    ablk *n = c->arena->next;
    free(c->arena);
    c->arena = n;
  }
  free(c->consts);
  c->consts = 0;
  c->nconst = c->cconst = 0;
  c->cpreds_loaded = 0;
  free(c->ps_p);
  free(c->ps_n);
  free(c->ps_s);
  free(c->ps_o);
  c->ps_p = 0;
  c->ps_n = c->ps_s = c->ps_o = 0;
  c->nps = c->cps = c->ps_loaded = 0;
  c->pd_p = 0;
  c->pd_f = 0;
  c->npd = c->pd_loaded = c->pd_any = 0;
  spm_quad_clear(&c->q);
  c->err[0] = 0;
}

