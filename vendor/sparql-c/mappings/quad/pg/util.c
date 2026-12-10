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

static unsigned long long tkey_hash(const char *s) {
  unsigned long long h = 1469598103934665603ull;
  while (*s) h = (h ^ (unsigned char)*s++) * 1099511628211ull;
  return h;
}

static char *tkey(int k, const char *v, const char *dt, const char *lang) {
  size_t n = strlen(v) + strlen(dt) + strlen(lang) + 16;
  char *r = xrealloc(0, n);
  snprintf(r, n, "%d\x1f%s\x1f%s\x1f%s", k, v, dt, lang);
  return r;
}

static long long tc_get(pgc *c, const char *key) {
  if (!c->ctc) return -1;
  for (unsigned long long i = tkey_hash(key) & (unsigned long long)(c->ctc - 1);; i = (i + 1) & (unsigned long long)(c->ctc - 1)) {
    if (!c->tc[i].key) return -1;
    if (!strcmp(c->tc[i].key, key)) return c->tc[i].id;
  }
}

static void tc_free(pgc *c) {
  for (int i = 0; i < c->ctc; i++) free(c->tc[i].key);
  free(c->tc);
  c->tc = 0;
  c->ntc = c->ctc = 0;
}

static void tc_put(pgc *c, char *key, long long id) {
  if (c->ntc >= 65536) tc_free(c);
  if (2 * (c->ntc + 1) > c->ctc) {
    int cap = c->ctc ? c->ctc * 2 : 256;
    tcent *t = xrealloc(0, sizeof *t * (size_t)cap);
    memset(t, 0, sizeof *t * (size_t)cap);
    for (int i = 0; i < c->ctc; i++)
      if (c->tc[i].key) {
        unsigned long long j = tkey_hash(c->tc[i].key) & (unsigned long long)(cap - 1);
        while (t[j].key) j = (j + 1) & (unsigned long long)(cap - 1);
        t[j] = c->tc[i];
      }
    free(c->tc);
    c->tc = t;
    c->ctc = cap;
  }
  unsigned long long j = tkey_hash(key) & (unsigned long long)(c->ctc - 1);
  while (c->tc[j].key) j = (j + 1) & (unsigned long long)(c->ctc - 1);
  c->tc[j] = (tcent){key, id};
  c->ntc++;
}

long long term_lookup(pgc *c, int k, const char *v, const char *dt, const char *lang, int intern) {
  dt = dt ? dt : "";
  lang = lang ? lang : "";
  for (int i = 0; i < c->nconst; i++) {
    cterm *t = &c->consts[i];
    if (t->k == k && !strcmp(t->v, v) && !strcmp(t->dt, dt) && !strcmp(t->lang, lang))
      return t->id;
  }
  char *key = tkey(k, v, dt, lang);
  long long id = tc_get(c, key);
  if (id >= 0) {
    free(key);
    return id;
  }
  char ks[8];
  snprintf(ks, sizeof ks, "%d", k);
  const char *vals[4] = {ks, v, dt, lang};
  PGresult *r = dbqp(c,
                     intern ? "select sp_intern(row($1::int2, $2, $3, $4)::rt)"
                            : "select id from term where h = sp_hash($1::int, $2, $3, $4)",
                     4, vals);
  if (!r) {
    free(key);
    return -2;
  }
  id = PQntuples(r) && !PQgetisnull(r, 0, 0) ? atoll(PQgetvalue(r, 0, 0)) : -1;
  PQclear(r);
  if (id >= 0 && !intern) {
    tc_put(c, key, id);
    return id;
  }
  free(key);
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

int pgc_load_stats(pgc *c) {
  if (c->ps_loaded) return 1;
  PGresult *r = dbq(c, "select p, sum(n), max(ns), max(no), bool_or(coalesce((to_jsonb(ps) ->> 'nd')::bigint, 1) > 0) from pred_stats ps group by p");
  if (!r) return 0;
  int n = PQntuples(r);
  c->nps = c->cps = c->npd = n;
  c->ps_p = xrealloc(c->ps_p, sizeof *c->ps_p * (size_t)(n + 1));
  c->ps_n = xrealloc(c->ps_n, sizeof *c->ps_n * (size_t)(n + 1));
  c->ps_s = xrealloc(c->ps_s, sizeof *c->ps_s * (size_t)(n + 1));
  c->ps_o = xrealloc(c->ps_o, sizeof *c->ps_o * (size_t)(n + 1));
  c->pd_p = xrealloc(c->pd_p, sizeof *c->pd_p * (size_t)(n + 1));
  c->pd_f = xrealloc(c->pd_f, (size_t)n + 1);
  c->ps_total = 0;
  c->pd_any = n == 0;
  for (int i = 0; i < n; i++) {
    c->pd_p[i] = c->ps_p[i] = atoll(PQgetvalue(r, i, 0));
    c->ps_total += c->ps_n[i] = atof(PQgetvalue(r, i, 1));
    c->ps_s[i] = atof(PQgetvalue(r, i, 2));
    c->ps_o[i] = atof(PQgetvalue(r, i, 3));
    c->pd_f[i] = PQgetvalue(r, i, 4)[0] == 't';
    c->pd_any |= c->pd_f[i];
  }
  PQclear(r);
  c->ps_loaded = c->pd_loaded = 1;
  return 1;
}

static int pstat(pgc *c, long long p, double *n, double *ns, double *no) {
  if (!pgc_load_stats(c)) return 0;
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
  *n = 0, *ns = *no = 1;
  return 1;
}

static int pred_dup(pgc *c, long long p) {
  if (!pgc_load_stats(c)) return 1;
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
    c->cpreds = xrealloc(0, sizeof *c->cpreds * (size_t)(c->ncpreds + 1));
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

void pgc_clear(pgc *c) {
  while (c->arena) {
    ablk *n = c->arena->next;
    free(c->arena);
    c->arena = n;
  }
  free(c->consts);
  c->consts = 0;
  c->nconst = c->cconst = 0;
  spm_quad_clear(&c->q);
  c->q.as_of = -1;
  c->q.fixed_order = 0;
  c->q.acl_on = c->q.acl_rel = c->q.dflt_rel = c->q.explicit_ds = 0;
  c->base = 0;
  c->err[0] = 0;
  snprintf(c->salt, sizeof c->salt, "%lx%lx", (unsigned long)rand(), (unsigned long)rand());
}

void pgc_flush(pgc *c) {
  free(c->cpreds);
  c->cpreds = 0;
  c->ncpreds = c->cpreds_loaded = 0;
  free(c->ps_p);
  free(c->ps_n);
  free(c->ps_s);
  free(c->ps_o);
  c->ps_p = 0;
  c->ps_n = c->ps_s = c->ps_o = 0;
  c->nps = c->cps = c->ps_loaded = 0;
  free(c->pd_p);
  free(c->pd_f);
  c->pd_p = 0;
  c->pd_f = 0;
  c->npd = c->pd_loaded = c->pd_any = 0;
  tc_free(c);
}

void pgc_reset(pgc *c) {
  pgc_clear(c);
  pgc_flush(c);
}
