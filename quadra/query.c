#include "query.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void quadra_query_opts_init(quadra_query_opts *o) {
  memset(o, 0, sizeof *o);
  o->as_of = -1;
}

const char *quadra_form_name(int form) {
  return form == SP_Q_ASK ? "ask" : form == SP_Q_SELECT ? "select" : form == SP_Q_DESCRIBE ? "describe" : "construct";
}

static int pgx(quadra_conn *c, const char *sql, quadra_err *e) { return quadra_exec_cmd(c->pg, sql, 0, 0, 0, e); }

static int count_pat(const sp_node *n, const sp_node *parent, int depth, void *x) {
  (void)parent, (void)depth;
  if (n->type == SP_N_TRIPLE || n->type == SP_A_PATH) (*(int *)x)++;
  return 0;
}

static void abort_txn(quadra_conn *c) {
  if (PQtransactionStatus(c->pg) != PQTRANS_IDLE) PQclear(PQexec(c->pg, "rollback"));
}

void quadra_query_end(quadra_conn *c) { abort_txn(c); }

static char *acl_strip(quadra_arena *a, const char *sql) {
  static const char pat[] = " in (select id from sp_acl)";
  quadra_buf b = {0};
  const char *p = sql, *h;
  while ((h = strstr(p, pat))) {
    const char *t = h;
    while (t > p && (isalnum((unsigned char)t[-1]) || t[-1] == '_' || t[-1] == '.')) t--;
    quadra_buf_putn(&b, p, (size_t)(t - p));
    quadra_buf_put(&b, t < h ? "true" : pat);
    p = h + sizeof pat - 1;
  }
  quadra_buf_put(&b, p);
  return quadra_buf_take(&b, a);
}

int quadra_plan_compile(quadra_conn *c, const void *qv, const quadra_query_opts *o, quadra_arena *a, quadra_plan *p, quadra_err *e) {
  const sp_query *q = qv;
  memset(p, 0, sizeof *p);
  if (o->max_patterns) {
    int np = 0;
    sp_walk(q->algebra, count_pat, 0, &np);
    if (np > o->max_patterns) return quadra_fail(e, 400, "query has %d triple patterns; the limit is %d", np, o->max_patterns);
  }
  spg_opts so;
  spg_opts_init(&so);
  so.as_of = o->as_of;
  so.fixed_order = 0;
  so.base = o->base && *o->base ? o->base : 0;
  so.union_default = o->union_default;
  so.allow_sql = o->allow_sql;
  if (o->acl_on) {
    so.allow = o->acl;
    so.nallow = o->nacl;
  }
  spg_plan sp;
  if (!spg_compile(c->g, q, &so, &sp)) return quadra_conn_fail(c, e);
  p->form = sp.form;
  p->sql = o->acl_all ? acl_strip(a, sp.decode_sql) : quadra_strdup(a, sp.decode_sql);
  p->ids_sql = o->acl_all ? acl_strip(a, sp.ids_sql) : quadra_strdup(a, sp.ids_sql);
  p->ncols = sp.ncols;
  p->decoded = quadra_alloc(a, (size_t)sp.ncols + 1);
  if (sp.ncols) memcpy(p->decoded, sp.decoded, (size_t)sp.ncols);
  p->nvars = sp.form == SP_Q_SELECT ? sp.nvars : 3;
  p->vars = quadra_alloc(a, sizeof *p->vars * (size_t)(p->nvars + 1));
  static const char *spo[] = {"subject", "predicate", "object"};
  for (int i = 0; i < p->nvars; i++) p->vars[i] = quadra_strdup(a, sp.form == SP_Q_SELECT ? sp.vars[i] : spo[i]);
  spg_plan_free(&sp);
  return 0;
}

int quadra_query_plan(quadra_conn *c, const char *text, size_t n, const quadra_query_opts *o, quadra_arena *a, quadra_plan *p, quadra_err *e) {
  spg_reset(c->g);
  if (c->read_only && pgx(c, "delete from pg_temp.sp_qterm", e)) return -1;
  sp_options so = {0};
  so.base = o->base && *o->base ? (char *)o->base : 0;
  so.accept = SP_ACCEPT_QUERY;
  sp_request *q = 0;
  sp_error pe;
  memset(&pe, 0, sizeof pe);
  int rc = sp_parse(text, (int)n, &so, &q, &pe);
  if (rc != SP_OK) {
    quadra_fail(e, 400, "%s", rc == SP_NOMEM ? "out of memory" : pe.msg);
    e->extra = qj_obj(a);
    qj_set(e->extra, "line", qj_int(a, pe.line));
    qj_set(e->extra, "col", qj_int(a, pe.col));
    return -1;
  }
  int r = quadra_plan_compile(c, q->query, o, a, p, e);
  sp_request_free(q);
  if (r) return -1;
  if (!o->no_txn && pgx(c, "begin", e)) return -1;
  if (pgx(c, "set local join_collapse_limit = 1", e)) goto bad;
  for (int i = 0; i < o->nsettings; i++) {
    const char *vals[2] = {o->settings[2 * i], o->settings[2 * i + 1]};
    if (quadra_exec_cmd(c->pg, "select set_config($1, $2, true)", 2, vals, 0, e)) goto bad;
  }
  if (o->timeout_ms) {
    char t[64];
    snprintf(t, sizeof t, "set local statement_timeout = %d", o->timeout_ms);
    if (pgx(c, t, e)) goto bad;
  }
  qj *ex = quadra_exec(a, c->pg, quadra_printf(a, "explain (format json) %s", o->ids ? p->ids_sql : p->sql), 0, 0, e);
  if (!ex) goto bad;
  qj *plan = qj_at(ex, 0);
  const char *txt = plan && plan->n ? qj_s(plan->v[0]) : 0;
  if (!txt && plan && plan->n) txt = qj_text(a, plan->v[0]);
  const char *tc = txt ? strstr(txt, "\"Total Cost\":") : 0;
  p->cost = tc ? atof(tc + 13) : 0;
  if (o->max_cost > 0 && p->cost > o->max_cost) {
    quadra_fail(e, 400, "estimated cost %.0f is over the limit %.0f", p->cost, o->max_cost);
    e->extra = qj_obj(a);
    qj_set(e->extra, "cost", qj_num(a, (double)(long long)(p->cost * 10) / 10));
    goto bad;
  }
  return 0;
bad:
  if (!o->no_txn) abort_txn(c);
  return -1;
}

int quadra_query_rows(quadra_conn *c, const quadra_plan *p, long long limit, int batch, quadra_row_fn fn, void *ctx, quadra_err *e) {
  if (p->form == SP_Q_ASK) {
    PGresult *r = PQexec(c->pg, p->sql);
    if (PQresultStatus(r) != PGRES_TUPLES_OK) {
      quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
      PQclear(r);
      return -1;
    }
    const char *v = PQntuples(r) && PQgetvalue(r, 0, 0)[0] == 't' ? "true" : "false";
    PQclear(r);
    return fn(ctx, &v, 1) < 0 ? -1 : 0;
  }
  quadra_buf b = {0};
  quadra_buf_put(&b, "declare quadra_rows no scroll cursor for ");
  quadra_buf_put(&b, p->sql);
  if (limit > 0) quadra_buf_printf(&b, " limit %lld", limit);
  PGresult *r = PQexec(c->pg, b.p);
  quadra_buf_free(&b);
  if (PQresultStatus(r) != PGRES_COMMAND_OK) {
    quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
    PQclear(r);
    return -1;
  }
  PQclear(r);
  char fetch[64];
  snprintf(fetch, sizeof fetch, "fetch %d from quadra_rows", batch > 0 ? batch : 2000);
  const char **vals = malloc(sizeof *vals * (size_t)(p->nvars + 1));
  if (!vals) abort();
  int rc = 0;
  for (;;) {
    r = PQexec(c->pg, fetch);
    if (PQresultStatus(r) != PGRES_TUPLES_OK) {
      quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
      PQclear(r);
      rc = -1;
      break;
    }
    int nr = PQntuples(r), nf = PQnfields(r);
    for (int i = 0; i < nr && !rc; i++) {
      for (int j = 0; j < p->nvars; j++) vals[j] = j < nf && !PQgetisnull(r, i, j) ? PQgetvalue(r, i, j) : 0;
      if (fn(ctx, vals, p->nvars) < 0) rc = -2;
    }
    PQclear(r);
    if (rc || !nr) break;
  }
  free(vals);
  PQclear(PQexec(c->pg, "close quadra_rows"));
  if (rc == -2) return quadra_fail(e, 499, "client went away");
  return rc;
}

typedef struct {
  quadra_arena *a;
  qj *rows;
  long long limit;
  int truncated;
  int boolean;
  int form;
} collect;

static int collect_row(void *ctx, const char *const *vals, int n) {
  collect *k = ctx;
  if (k->form == SP_Q_ASK) {
    k->boolean = !strcmp(vals[0], "true");
    return 0;
  }
  if (k->limit > 0 && qj_len(k->rows) >= k->limit) {
    k->truncated = 1;
    return 0;
  }
  qj *row = qj_arr(k->a);
  for (int i = 0; i < n; i++) qj_push(row, vals[i] ? qj_str(k->a, vals[i]) : qj_null(k->a));
  qj_push(k->rows, row);
  return 0;
}

qj *quadra_plan_result(quadra_conn *c, const quadra_plan *p, long long limit, quadra_arena *a, quadra_err *e) {
  collect k = {a, qj_arr(a), limit, 0, 0, p->form};
  if (quadra_query_rows(c, p, limit > 0 ? limit + 1 : 0, 5000, collect_row, &k, e)) return 0;
  qj *o = qj_obj(a);
  qj_set(o, "form", qj_str(a, quadra_form_name(p->form)));
  double cost = (double)(long long)(p->cost * 10 + 0.5) / 10;
  if (p->form == SP_Q_ASK) {
    qj_set(o, "boolean", qj_bool(a, k.boolean));
    qj_set(o, "cost", qj_num(a, cost));
    return o;
  }
  if (p->form == SP_Q_SELECT) {
    qj *vs = qj_arr(a);
    for (int i = 0; i < p->nvars; i++) qj_push(vs, qj_str(a, p->vars[i]));
    qj_set(o, "vars", vs);
    qj_set(o, "rows", k.rows);
  } else qj_set(o, "triples", k.rows);
  qj_set(o, "truncated", qj_bool(a, k.truncated));
  qj_set(o, "cost", qj_num(a, cost));
  return o;
}

qj *quadra_query_json(quadra_conn *c, const char *text, size_t n, const quadra_query_opts *o, quadra_arena *a, quadra_err *e) {
  quadra_plan p;
  if (quadra_query_plan(c, text, n, o, a, &p, e)) return 0;
  qj *r = quadra_plan_result(c, &p, o->limit, a, e);
  if (!o->no_txn) abort_txn(c);
  return r;
}

qj *quadra_query_explain(quadra_conn *c, const quadra_plan *p, int analyze, quadra_arena *a, quadra_err *e) {
  qj *rows = quadra_exec(a, c->pg, quadra_printf(a, "%s%s", analyze ? "explain (analyze, buffers) " : "explain ", p->sql), 0, 0, e);
  if (!rows) return 0;
  qj *lines = qj_arr(a), *r;
  QJ_EACH(i, r, rows) qj_push(lines, qj_at(r, 0));
  return lines;
}

#define TEMP_ID 4611686018427387904LL

static int cmp_ll(const void *a, const void *b) {
  long long x = *(const long long *)a, y = *(const long long *)b;
  return x < y ? -1 : x > y;
}

typedef struct {
  long long *ids;
  char **txt;
  long long n;
} id_map;

static int decode_ids(quadra_conn *c, long long *ids, long long n, quadra_arena *a, id_map *m, quadra_err *e) {
  memset(m, 0, sizeof *m);
  if (!n) return 0;
  qsort(ids, (size_t)n, sizeof *ids, cmp_ll);
  long long k = 0;
  for (long long i = 0; i < n; i++)
    if (!k || ids[i] != ids[k - 1]) ids[k++] = ids[i];
  quadra_buf b = {0};
  quadra_buf_put(&b, "{");
  for (long long i = 0; i < k; i++) quadra_buf_printf(&b, "%s%lld", i ? "," : "", ids[i]);
  quadra_buf_put(&b, "}");
  const char *vals[1] = {b.p};
  PGresult *r = PQexecParams(c->pg, spg_decode_ids_sql(), 1, 0, vals, 0, 0, 0);
  quadra_buf_free(&b);
  if (PQresultStatus(r) != PGRES_TUPLES_OK) {
    quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
    PQclear(r);
    return -1;
  }
  int nr = PQntuples(r);
  m->ids = quadra_alloc(a, sizeof *m->ids * (size_t)(nr + 1));
  m->txt = quadra_alloc(a, sizeof *m->txt * (size_t)(nr + 1));
  for (int i = 0; i < nr; i++) {
    m->ids[i] = atoll(PQgetvalue(r, i, 0));
    m->txt[i] = PQgetisnull(r, i, 1) ? 0 : quadra_strdup(a, PQgetvalue(r, i, 1));
  }
  m->n = nr;
  PQclear(r);
  return 0;
}

static const char *map_get(const id_map *m, long long id) {
  long long lo = 0, hi = m->n;
  while (lo < hi) {
    long long mid = (lo + hi) / 2;
    if (m->ids[mid] < id) lo = mid + 1;
    else hi = mid;
  }
  return lo < m->n && m->ids[lo] == id ? m->txt[lo] : 0;
}

void quadra_idrows_free(quadra_idrows *r) {
  if (r->txt)
    for (long long i = 0; i < r->n * r->ncols; i++) free(r->txt[i]);
  free(r->txt);
  free(r->ids);
  for (int i = 0; r->vars && i < r->nvars; i++) free(r->vars[i]);
  free(r->vars);
  memset(r, 0, sizeof *r);
}

int quadra_query_ids(quadra_conn *c, const quadra_plan *p, long long limit, quadra_idrows *out, quadra_err *e) {
  memset(out, 0, sizeof *out);
  out->form = p->form;
  out->ncols = p->ncols;
  out->cost = p->cost;
  out->nvars = p->nvars;
  out->vars = calloc((size_t)p->nvars + 1, sizeof *out->vars);
  if (!out->vars) abort();
  for (int i = 0; i < p->nvars; i++)
    if (!(out->vars[i] = strdup(p->vars[i]))) abort();
  quadra_buf b = {0};
  quadra_buf_put(&b, "declare quadra_rows no scroll cursor for ");
  quadra_buf_put(&b, p->ids_sql);
  if (limit > 0) quadra_buf_printf(&b, " limit %lld", limit + 1);
  PGresult *r = PQexec(c->pg, b.p);
  quadra_buf_free(&b);
  if (PQresultStatus(r) != PGRES_COMMAND_OK) {
    quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
    PQclear(r);
    quadra_idrows_free(out);
    return -1;
  }
  PQclear(r);
  int nc = p->ncols, hastxt = 0;
  for (int j = 0; j < nc; j++) hastxt |= p->decoded[j];
  long long cap = 0, ntemp = 0;
  int rc = 0;
  for (;;) {
    r = PQexec(c->pg, "fetch 5000 from quadra_rows");
    if (PQresultStatus(r) != PGRES_TUPLES_OK) {
      quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
      PQclear(r);
      rc = -1;
      break;
    }
    int nr = PQntuples(r);
    for (int i = 0; i < nr; i++) {
      if (limit > 0 && out->n >= limit) {
        out->truncated = 1;
        break;
      }
      if (out->n == cap) {
        cap = cap ? cap * 2 : 256;
        out->ids = realloc(out->ids, sizeof *out->ids * (size_t)(cap * nc + 1));
        if (!out->ids) abort();
        if (hastxt) {
          out->txt = realloc(out->txt, sizeof *out->txt * (size_t)(cap * nc + 1));
          if (!out->txt) abort();
        }
      }
      long long *row = out->ids + out->n * nc;
      for (int j = 0; j < nc; j++) {
        if (hastxt) out->txt[out->n * nc + j] = 0;
        if (PQgetisnull(r, i, j)) row[j] = QUADRA_ID_NULL;
        else if (p->decoded[j]) {
          row[j] = QUADRA_ID_TEXT;
          if (!(out->txt[out->n * nc + j] = strdup(PQgetvalue(r, i, j)))) abort();
        } else {
          row[j] = atoll(PQgetvalue(r, i, j));
          if (row[j] >= TEMP_ID) ntemp++;
        }
      }
      out->n++;
    }
    PQclear(r);
    if (!nr || out->truncated) break;
  }
  PQclear(PQexec(c->pg, "close quadra_rows"));
  if (!rc && ntemp) {
    quadra_arena t = {0};
    long long *tmp = quadra_alloc(&t, sizeof *tmp * (size_t)ntemp), k = 0, total = out->n * nc;
    for (long long i = 0; i < total; i++)
      if (out->ids[i] >= TEMP_ID) tmp[k++] = out->ids[i];
    id_map m;
    if (decode_ids(c, tmp, k, &t, &m, e)) rc = -1;
    else {
      if (!out->txt) {
        out->txt = calloc((size_t)total + 1, sizeof *out->txt);
        if (!out->txt) abort();
      }
      for (long long i = 0; i < total; i++)
        if (out->ids[i] >= TEMP_ID) {
          const char *v = map_get(&m, out->ids[i]);
          out->ids[i] = v ? QUADRA_ID_TEXT : QUADRA_ID_NULL;
          if (v && !(out->txt[i] = strdup(v))) abort();
        }
    }
    quadra_arena_reset(&t);
  }
  if (rc) quadra_idrows_free(out);
  return rc;
}

void quadra_idrows_slice(quadra_arena *a, const quadra_idrows *r, long long from, long long to, quadra_idrows *out) {
  *out = *r;
  if (from < 0) from = 0;
  if (to > r->n) to = r->n;
  if (from > to) from = to;
  int nc = r->ncols;
  long long n = to - from;
  out->n = n;
  out->total = r->n;
  out->ids = quadra_alloc(a, sizeof *out->ids * (size_t)(n * nc + 1));
  if (n) memcpy(out->ids, r->ids + from * nc, sizeof *out->ids * (size_t)(n * nc));
  out->txt = 0;
  if (r->txt) {
    out->txt = quadra_alloc(a, sizeof *out->txt * (size_t)(n * nc + 1));
    for (long long i = 0; i < n * nc; i++) out->txt[i] = r->txt[from * nc + i] ? quadra_strdup(a, r->txt[from * nc + i]) : 0;
  }
  out->vars = quadra_alloc(a, sizeof *out->vars * (size_t)(r->nvars + 1));
  for (int i = 0; i < r->nvars; i++) out->vars[i] = quadra_strdup(a, r->vars[i]);
}

qj *quadra_idrows_decode(quadra_conn *c, const quadra_idrows *r, quadra_arena *a, quadra_err *e) {
  long long total = r->n * r->ncols, k = 0;
  long long *ids = quadra_alloc(a, sizeof *ids * (size_t)(total + 1));
  for (long long i = 0; i < total; i++)
    if (r->ids[i] != QUADRA_ID_NULL && r->ids[i] != QUADRA_ID_TEXT) ids[k++] = r->ids[i];
  id_map m;
  if (decode_ids(c, ids, k, a, &m, e)) return 0;
  qj *rows = qj_arr(a);
  for (long long i = 0; i < r->n; i++) {
    qj *row = qj_arr(a);
    for (int j = 0; j < r->ncols; j++) {
      long long id = r->ids[i * r->ncols + j];
      const char *v = id == QUADRA_ID_NULL ? 0 : id == QUADRA_ID_TEXT ? r->txt[i * r->ncols + j] : map_get(&m, id);
      qj_push(row, v ? qj_str(a, v) : qj_null(a));
    }
    qj_push(rows, row);
  }
  return rows;
}
