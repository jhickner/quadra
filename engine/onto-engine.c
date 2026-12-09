#define _POSIX_C_SOURCE 200809L

#include "sparql_pg.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VMAX "9223372036854775807"

static const char *usage =
    "usage: onto-engine --db URL\n"
    "\n"
    "Reads requests on stdin and answers each on stdout.\n"
    "Request: one line of tab-separated fields CMD KEY=VALUE..., then the payload parts named by parts=N,M,...\n"
    "Answer:  'RC LEN' then LEN bytes of JSON. RC 0 ok, 1 error, 3 edit-set hash mismatch.\n"
    "fns maps SPARQL extension function IRIs to SQL functions that take and return rt values.\n"
    "\n"
    "  init    schema= [reset=1] [closures=IRI ...]   install the runtime, create the dataset schema\n"
    "  query   schema= [as_of=N] [acl=IRI ...] [limit=N] [timeout_ms=N] [max_cost=X] [max_patterns=N] [base=IRI] [sql=1] [fns=IRI=SQLFN ...]\n"
    "          part 0: SPARQL query\n"
    "  update  schema= mode=stage|apply [expect=HASH] [action=A] [params=P] [allow_load=PREFIX ...] [base=IRI] [fns=IRI=SQLFN ...]\n"
    "          part 0: SPARQL Update; parts 1..: SPARQL queries run after the update in the same transaction\n";

static PGconn *conn;
static char lib_schema[64];

typedef struct {
  char *k[64], *v[64];
  int n;
  char *part[16];
  size_t partn[16];
  int nparts;
} req;

static const char *arg(req *r, const char *k) {
  for (int i = 0; i < r->n; i++)
    if (!strcmp(r->k[i], k)) return r->v[i];
  return 0;
}

typedef struct {
  char *p;
  size_t n, cap;
} buf;

static void bputn(buf *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) {
    size_t c = b->cap ? b->cap : 256;
    while (c < b->n + n + 1) c *= 2;
    char *q = realloc(b->p, c);
    if (!q) abort();
    b->p = q;
    b->cap = c;
  }
  memcpy(b->p + b->n, s, n);
  b->n += n;
  b->p[b->n] = 0;
}

static void bput(buf *b, const char *s) { bputn(b, s, strlen(s)); }
static void bputc(buf *b, char ch) { bputn(b, &ch, 1); }

static void bvprintf(buf *b, const char *f, va_list ap) {
  va_list a2;
  va_copy(a2, ap);
  int n = vsnprintf(0, 0, f, a2);
  va_end(a2);
  char *t = malloc((size_t)n + 1);
  if (!t) abort();
  vsnprintf(t, (size_t)n + 1, f, ap);
  bputn(b, t, (size_t)n);
  free(t);
}

static void bprintf(buf *b, const char *f, ...) {
  va_list ap;
  va_start(ap, f);
  bvprintf(b, f, ap);
  va_end(ap);
}

static void bfree(buf *b) {
  free(b->p);
  memset(b, 0, sizeof *b);
}

static void bsqlstr(buf *b, const char *s) {
  bputc(b, '\'');
  for (; *s; s++) {
    if (*s == '\'') bputc(b, '\'');
    bputc(b, *s);
  }
  bputc(b, '\'');
}

typedef struct {
  spg *g;
  const char **allow;
  int nallow, allow_on;
  char err[1024];
  void *pool[256];
  int npool;
} ctx;

static void *keep(ctx *c, void *p) {
  if (!p) abort();
  if (c->npool < 256) c->pool[c->npool++] = p;
  return p;
}

static void ctx_reset(ctx *c) {
  for (int i = 0; i < c->npool; i++) free(c->pool[i]);
  c->npool = 0;
  c->err[0] = 0;
  c->allow = 0;
  c->nallow = c->allow_on = 0;
  spg_reset(c->g);
}

static int cerr(ctx *c, const char *f, ...) {
  va_list ap;
  va_start(ap, f);
  vsnprintf(c->err, sizeof c->err, f, ap);
  va_end(ap);
  return 0;
}

static int gerr(ctx *c) {
  const char *m = spg_errmsg(c->g);
  if (m && !c->err[0]) snprintf(c->err, sizeof c->err, "%s", m);
  return 0;
}

static char *pfmt(ctx *c, const char *f, ...) {
  buf b = {0};
  va_list ap;
  va_start(ap, f);
  bvprintf(&b, f, ap);
  va_end(ap);
  return keep(c, b.p);
}

static char *pdup(ctx *c, const char *s) { return keep(c, strdup(s)); }
static char *pbuf(ctx *c, buf *b) { return keep(c, b->p ? b->p : strdup("")); }

static PGresult *dbq(ctx *c, const char *sql) {
  PGresult *r = PQexec(conn, sql);
  ExecStatusType st = PQresultStatus(r);
  if (st != PGRES_TUPLES_OK && st != PGRES_COMMAND_OK) {
    cerr(c, "%s", PQresultErrorMessage(r));
    size_t n = strlen(c->err);
    while (n && c->err[n - 1] == '\n') c->err[--n] = 0;
    PQclear(r);
    return 0;
  }
  return r;
}

static int dbx(ctx *c, const char *sql) {
  PGresult *r = dbq(c, sql);
  if (!r) return 0;
  PQclear(r);
  return 1;
}

static PGresult *dbqp(ctx *c, const char *sql, int n, const char *const *vals) {
  PGresult *r = PQexecParams(conn, sql, n, 0, vals, 0, 0, 0);
  ExecStatusType st = PQresultStatus(r);
  if (st != PGRES_TUPLES_OK && st != PGRES_COMMAND_OK) {
    cerr(c, "%s", PQresultErrorMessage(r));
    PQclear(r);
    return 0;
  }
  return r;
}

static int ok_ident(const char *s) {
  if (!s || !*s || strlen(s) > 60) return 0;
  for (; *s; s++)
    if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_')) return 0;
  return 1;
}

static void jstr(buf *b, const char *s) {
  bputc(b, '"');
  for (; *s; s++) {
    unsigned char ch = (unsigned char)*s;
    if (ch == '"') bput(b, "\\\"");
    else if (ch == '\\') bput(b, "\\\\");
    else if (ch == '\n') bput(b, "\\n");
    else if (ch == '\r') bput(b, "\\r");
    else if (ch == '\t') bput(b, "\\t");
    else if (ch < 0x20) bprintf(b, "\\u%04x", ch);
    else bputc(b, (char)ch);
  }
  bputc(b, '"');
}

static void jval(buf *b, PGresult *r, int i, int j) {
  if (PQgetisnull(r, i, j)) bput(b, "null");
  else jstr(b, PQgetvalue(r, i, j));
}

static int fail(ctx *c, buf *out) {
  gerr(c);
  out->n = 0;
  bput(out, "{\"error\": ");
  jstr(out, c->err[0] ? c->err : "error");
  bput(out, "}");
  if (PQtransactionStatus(conn) != PQTRANS_IDLE) PQclear(PQexec(conn, "rollback"));
  return 1;
}

static int each_word(const char *s, int (*fn)(ctx *, const char *, void *), ctx *c, void *x) {
  if (!s) return 1;
  char *d = pdup(c, s);
  char *save = 0;
  for (char *t = strtok_r(d, " ", &save); t; t = strtok_r(0, " ", &save))
    if (!fn(c, t, x)) return 0;
  return 1;
}

static int reg_closure(ctx *c, const char *iri, void *x) {
  (void)x;
  return spg_register_closure(c->g, iri) || gerr(c);
}

static int reg_fn(ctx *c, const char *pair, void *x) {
  (void)x;
  const char *eq = strrchr(pair, '=');
  if (!eq) return cerr(c, "fns needs IRI=SQL_FUNCTION");
  return spg_register_function(c->g, pfmt(c, "%.*s", (int)(eq - pair), pair), eq + 1, -1) || gerr(c);
}

static int cmd_init(ctx *c, req *r, buf *out) {
  const char *schema = arg(r, "schema");
  int ex = 0;
  if (!spg_store_exists(c->g, schema, &ex)) return fail(c, out);
  if (!ex || (arg(r, "reset") && !strcmp(arg(r, "reset"), "1"))) {
    if (!spg_store_create(c->g, schema)) return fail(c, out);
  }
  if (!spg_store_use(c->g, schema) || !each_word(arg(r, "closures"), reg_closure, c, 0)) return fail(c, out);
  bput(out, "{\"lib\": ");
  jstr(out, lib_schema);
  bput(out, "}");
  return 0;
}

static int add_acl(ctx *c, const char *iri, void *x) {
  (void)x;
  c->allow[c->nallow++] = iri;
  return 1;
}

static int set_acl(ctx *c, req *r) {
  const char *a = arg(r, "acl");
  if (!a) return 1;
  c->allow_on = 1;
  c->allow = keep(c, calloc(strlen(a) / 2 + 2, sizeof *c->allow));
  return each_word(a, add_acl, c, 0);
}

static void opts_for(ctx *c, req *r, spg_opts *o) {
  spg_opts_init(o);
  const char *as_of = arg(r, "as_of");
  o->as_of = as_of ? atoll(as_of) : -1;
  o->fixed_order = 1;
  o->base = arg(r, "base");
  o->union_default = arg(r, "union_default") != 0;
  if (c->allow_on) {
    o->allow = c->allow;
    o->nallow = c->nallow;
  }
}

static int count_pat(const sp_node *n, const sp_node *parent, int depth, void *x) {
  (void)parent, (void)depth;
  if (n->type == SP_N_TRIPLE || n->type == SP_A_PATH) (*(int *)x)++;
  return 0;
}

static int parse_err(buf *out, sp_error *pe, int rc) {
  out->n = 0;
  bput(out, "{\"error\": ");
  jstr(out, rc == SP_NOMEM ? "out of memory" : pe->msg);
  bprintf(out, ", \"line\": %d, \"col\": %d}", pe->line, pe->col);
  return 1;
}

static double plan_cost(ctx *c, const char *sql) {
  PGresult *r = dbq(c, pfmt(c, "explain (format json) %s", sql));
  if (!r) return -1;
  const char *t = strstr(PQgetvalue(r, 0, 0), "\"Total Cost\":");
  double v = t ? atof(t + 13) : 0;
  PQclear(r);
  return v;
}

static int run_select(ctx *c, req *r, const sp_query *q, int in_txn, buf *out) {
  spg_plan p = {0};
  spg_opts o;
  int ok = 0;
  opts_for(c, r, &o);
  long long limit = arg(r, "limit") ? atoll(arg(r, "limit")) : 0;
  double max_cost = arg(r, "max_cost") ? atof(arg(r, "max_cost")) : 0;
  int max_pat = arg(r, "max_patterns") ? atoi(arg(r, "max_patterns")) : 0;
  if (max_pat) {
    int np = 0;
    sp_walk(q->algebra, count_pat, 0, &np);
    if (np > max_pat) {
      cerr(c, "query has %d triple patterns; the limit is %d", np, max_pat);
      goto done;
    }
  }
  if (!spg_compile(c->g, q, &o, &p)) {
    gerr(c);
    goto done;
  }
  if (arg(r, "sql")) {
    bput(out, "{\"sql\": ");
    jstr(out, p.sql);
    bput(out, "}");
    ok = 1;
    goto done;
  }
  if (!in_txn && !dbx(c, "begin")) goto done;
  if (!dbx(c, "set local join_collapse_limit = 1")) goto done;
  if (arg(r, "timeout_ms") && !dbx(c, pfmt(c, "set local statement_timeout = %d", atoi(arg(r, "timeout_ms"))))) goto done;
  double cost = plan_cost(c, p.sql);
  if (cost < 0) goto done;
  if (max_cost > 0 && cost > max_cost) {
    out->n = 0;
    bprintf(out, "{\"error\": \"estimated cost %.0f is over the limit %.0f\", \"cost\": %.1f}", cost, max_cost, cost);
    if (!in_txn) PQclear(PQexec(conn, "rollback"));
    ok = 2;
    goto done;
  }
  char lim[64] = "";
  if (limit > 0) snprintf(lim, sizeof lim, " limit %lld", limit + 1);
  if (p.form == SP_Q_ASK) {
    PGresult *res = dbq(c, p.decode_sql);
    if (!res) goto done;
    bprintf(out, "{\"form\": \"ask\", \"boolean\": %s, \"cost\": %.1f}", PQgetvalue(res, 0, 0)[0] == 't' ? "true" : "false", cost);
    PQclear(res);
  } else {
    PGresult *res = dbq(c, pfmt(c, "%s%s", p.decode_sql, lim));
    if (!res) goto done;
    int rows = PQntuples(res), trunc = limit > 0 && rows > limit;
    if (trunc) rows = (int)limit;
    int sel = p.form == SP_Q_SELECT, nc = sel ? p.nvars : 3;
    if (sel) {
      bput(out, "{\"form\": \"select\", \"vars\": [");
      for (int i = 0; i < p.nvars; i++) {
        if (i) bput(out, ", ");
        jstr(out, p.vars[i]);
      }
      bput(out, "], \"rows\": [");
    } else {
      bprintf(out, "{\"form\": \"%s\", \"triples\": [", p.form == SP_Q_DESCRIBE ? "describe" : "construct");
    }
    for (int i = 0; i < rows; i++) {
      bput(out, i ? ",\n[" : "\n[");
      for (int j = 0; j < nc; j++) {
        if (j) bputc(out, ',');
        jval(out, res, i, j);
      }
      bputc(out, ']');
    }
    bprintf(out, "], \"truncated\": %s, \"cost\": %.1f}", trunc ? "true" : "false", cost);
    PQclear(res);
  }
  if (!in_txn && !dbx(c, "rollback")) goto done;
  ok = 1;
done:
  spg_plan_free(&p);
  return ok;
}

static int cmd_query(ctx *c, req *r, buf *out) {
  if (!spg_store_use(c->g, arg(r, "schema")) || !each_word(arg(r, "fns"), reg_fn, c, 0)) return fail(c, out);
  sp_options so = {0};
  so.base = (char *)arg(r, "base");
  so.accept = SP_ACCEPT_QUERY;
  sp_request *q = 0;
  sp_error pe;
  memset(&pe, 0, sizeof pe);
  int rc = sp_parse(r->nparts ? r->part[0] : "", r->nparts ? (int)r->partn[0] : 0, &so, &q, &pe);
  if (rc != SP_OK) return parse_err(out, &pe, rc);
  int ok = set_acl(c, r) ? run_select(c, r, q->query, 0, out) : 0;
  sp_request_free(q);
  if (ok == 2) return 1;
  return ok ? 0 : fail(c, out);
}

typedef struct {
  const char **pfx;
  int n;
} allow;

static int add_allow(ctx *c, const char *p, void *x) {
  allow *a = x;
  a->pfx[a->n++] = pdup(c, p);
  return 1;
}

static int map_default(ctx *c, const char *pair, void *x) {
  long long v = *(long long *)x;
  const char *eq = strrchr(pair, '=');
  if (!eq) return cerr(c, "graph_map needs PREFIX=GRAPH");
  char *pfx = pfmt(c, "%.*s", (int)(eq - pair), pair);
  long long g = spg_iri_id(c->g, eq + 1, 1);
  if (g < 0) return gerr(c);
  buf b = {0};
  bput(&b, "with m as (select q.id from quad_head q join term t on t.id = q.s where q.g = 0 and q.added_in = ");
  bprintf(&b, "%lld and left(t.lex, %d) = ", v, (int)strlen(pfx));
  bsqlstr(&b, pfx);
  bprintf(&b, "), dup as (select q.id from quad_head q join m on m.id = q.id where exists (select 1 from quad_head x where x.g = %lld "
              "and x.s = q.s and x.p = q.p and x.o = q.o)), "
              "de as (delete from edit e using dup where e.quad = dup.id and e.version = %lld), "
              "dq as (delete from quad_head q using dup where q.id = dup.id), "
              "ue as (update edit e set g = %lld from m where e.quad = m.id and e.version = %lld and e.g = 0 and not exists (select 1 from dup where dup.id = m.id)) "
              "update quad_head q set g = %lld from m where q.id = m.id and not exists (select 1 from dup where dup.id = m.id)",
          g, v, g, v, g);
  if (!dbx(c, pbuf(c, &b))) return 0;
  return dbx(c, pfmt(c, "insert into graph (id, added_in) select %lld, %lld where exists (select 1 from quad_head where g = %lld) "
                        "on conflict (id) do update set retired_in = " VMAX " where graph.retired_in <> " VMAX, g, v, g));
}

static int cmd_update(ctx *c, req *r, buf *out) {
  if (!spg_store_use(c->g, arg(r, "schema")) || !each_word(arg(r, "fns"), reg_fn, c, 0)) return fail(c, out);
  const char *mode = arg(r, "mode") ? arg(r, "mode") : "stage";
  int apply = !strcmp(mode, "apply");
  sp_options so = {0};
  so.base = (char *)arg(r, "base");
  so.accept = SP_ACCEPT_UPDATE;
  sp_request *u = 0;
  sp_error pe;
  memset(&pe, 0, sizeof pe);
  int rc = sp_parse(r->nparts ? r->part[0] : "", r->nparts ? (int)r->partn[0] : 0, &so, &u, &pe);
  if (rc != SP_OK) return parse_err(out, &pe, rc);
  allow al = {0};
  const char *as = arg(r, "allow_load");
  al.pfx = keep(c, calloc(as ? strlen(as) + 1 : 1, sizeof *al.pfx));
  each_word(as, add_allow, c, &al);
  for (int i = 0; i < u->nops; i++) {
    if (u->ops[i].kind != SP_U_LOAD) continue;
    int okp = 0;
    for (int j = 0; j < al.n; j++)
      if (!strncmp(u->ops[i].iri, al.pfx[j], strlen(al.pfx[j]))) okp = 1;
    if (!okp) {
      cerr(c, "LOAD <%s> is not on the LOAD allowlist", u->ops[i].iri);
      sp_request_free(u);
      return fail(c, out);
    }
  }
  long long v = -1;
  PGresult *res = 0;
  int status = 0;
  spg_opts uo;
  if (!dbx(c, "begin") || !set_acl(c, r)) goto bad;
  opts_for(c, r, &uo);
  uo.union_default = 0;
  if (!spg_update(c->g, u, &uo, &v)) {
    gerr(c);
    goto bad;
  }
  res = dbq(c, "select max(id) from version");
  if (!res) goto bad;
  v = atoll(PQgetvalue(res, 0, 0));
  PQclear(res);
  res = 0;
  if (arg(r, "graph_map") && (!each_word(arg(r, "graph_map"), map_default, c, &v) ||
                              !dbx(c, pfmt(c, "select sp_closure_refresh(x.g, x.p, %lld) from (select distinct e.g, e.p from edit e join closure_pred cp "
                                              "on cp.p = e.p where e.version = %lld) x", v, v))))
    goto bad;
  if (arg(r, "action")) {
    const char *vals[3] = {arg(r, "action"), arg(r, "params") ? arg(r, "params") : "", pfmt(c, "%lld", v)};
    PGresult *x = dbqp(c, "update changeset set action = $1, params = $2 where id = $3::bigint", 3, vals);
    if (!x) goto bad;
    PQclear(x);
  }
  if (!dbx(c, pfmt(c,
                   "drop table if exists sp_net; create temp table sp_net on commit drop as "
                   "with n as (select g, s, p, o, min(op) as op from edit where version = %lld group by g, s, p, o having count(distinct op) = 1) "
                   "select n.op, case when n.g = 0 then '' else sp_ntid(n.g) end as g, sp_ntid(n.s) as s, sp_ntid(n.p) as p, sp_ntid(n.o) as o from n",
                   v)))
    goto bad;
  res = dbq(c, "select (select encode(sha256(convert_to(coalesce(string_agg(case op when 1 then '+' else '-' end || ' ' || s || ' ' "
               "|| p || ' ' || o || ' ' || g, E'\\n' order by g, s, p, o, op), ''), 'UTF8')), 'hex') from sp_net), "
               "(select count(*) from sp_net where op = 1), (select count(*) from sp_net where op = 2)");
  if (!res) goto bad;
  char *hash = pdup(c, PQgetvalue(res, 0, 0));
  long long adds = atoll(PQgetvalue(res, 0, 1)), rets = atoll(PQgetvalue(res, 0, 2));
  PQclear(res);
  res = dbq(c, "select op, g, s, p, o from sp_net order by g, s, p, o, op");
  if (!res) goto bad;
  const char *expect = arg(r, "expect");
  int mismatch = apply && expect && *expect && strcmp(expect, hash);
  bprintf(out, "{\"version\": %lld, \"hash\": \"%s\", \"adds\": %lld, \"retires\": %lld, \"edits\": [", v, hash, adds, rets);
  for (int i = 0; i < PQntuples(res); i++) {
    bput(out, i ? ",\n[" : "\n[");
    bput(out, PQgetvalue(res, i, 0)[0] == '1' ? "\"+\"" : "\"-\"");
    for (int j = 1; j < 5; j++) {
      bputc(out, ',');
      jval(out, res, i, j);
    }
    bputc(out, ']');
  }
  PQclear(res);
  res = 0;
  bput(out, "], \"checks\": [");
  for (int i = 1; i < r->nparts; i++) {
    if (i > 1) bput(out, ", ");
    sp_options qo = {0};
    qo.base = (char *)arg(r, "base");
    qo.accept = SP_ACCEPT_QUERY;
    sp_request *q = 0;
    sp_error qe;
    memset(&qe, 0, sizeof qe);
    int qrc = sp_parse(r->part[i], (int)r->partn[i], &qo, &q, &qe);
    if (qrc != SP_OK) {
      bput(out, "{\"error\": ");
      jstr(out, qe.msg);
      bput(out, "}");
      continue;
    }
    if (!dbx(c, "savepoint chk")) {
      sp_request_free(q);
      goto bad;
    }
    buf one = {0};
    c->allow_on = 0;
    int ok = run_select(c, r, q->query, 1, &one);
    sp_request_free(q);
    if (ok == 1) {
      bputn(out, one.p, one.n);
      if (!dbx(c, "release savepoint chk")) goto bad;
    } else {
      bput(out, "{\"error\": ");
      jstr(out, c->err[0] ? c->err : "check failed");
      bput(out, "}");
      c->err[0] = 0;
      if (!dbx(c, "rollback to savepoint chk")) goto bad;
    }
    bfree(&one);
  }
  bprintf(out, "], \"applied\": %s}", apply && !mismatch ? "true" : "false");
  if (!dbx(c, apply && !mismatch ? "commit" : "rollback")) goto bad;
  status = mismatch ? 3 : 0;
  sp_request_free(u);
  return status;
bad:
  if (res) PQclear(res);
  sp_request_free(u);
  return fail(c, out);
}

static int read_req(req *r, char **line, size_t *cap) {
  memset(r, 0, sizeof *r);
  ssize_t n = getline(line, cap, stdin);
  if (n <= 0) return 0;
  while (n && ((*line)[n - 1] == '\n' || (*line)[n - 1] == '\r')) (*line)[--n] = 0;
  char *p = *line;
  for (;;) {
    char *t = strchr(p, '\t');
    if (t) *t = 0;
    if (r->n < 64) {
      char *eq = strchr(p, '=');
      if (eq) {
        *eq = 0;
        r->k[r->n] = p;
        r->v[r->n++] = eq + 1;
      } else {
        r->k[r->n] = "cmd";
        r->v[r->n++] = p;
      }
    }
    if (!t) break;
    p = t + 1;
  }
  const char *parts = arg(r, "parts");
  if (parts && *parts) {
    char *d = strdup(parts);
    for (char *t = strtok(d, ","); t && r->nparts < 16; t = strtok(0, ",")) {
      size_t len = (size_t)atoll(t);
      char *b = malloc(len + 1);
      if (len && fread(b, 1, len, stdin) != len) {
        free(b);
        free(d);
        return 0;
      }
      b[len] = 0;
      r->part[r->nparts] = b;
      r->partn[r->nparts++] = len;
    }
    free(d);
  }
  return 1;
}

int main(int argc, char **argv) {
  const char *db = getenv("ONTO_PG_URL");
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--db") && i + 1 < argc) db = argv[++i];
    else {
      fputs(usage, !strcmp(argv[i], "--help") || !strcmp(argv[i], "-h") ? stdout : stderr);
      return strcmp(argv[i], "--help") && strcmp(argv[i], "-h") ? 2 : 0;
    }
  }
  if (!db) {
    fputs(usage, stderr);
    return 2;
  }
  conn = PQconnectdb(db);
  if (PQstatus(conn) != CONNECTION_OK) {
    fprintf(stderr, "postgres: cannot connect to %s: %s", db, PQerrorMessage(conn));
    return 1;
  }
  PQclear(PQexec(conn, "set client_min_messages = warning"));
  char *line = 0;
  size_t cap = 0;
  req r;
  ctx c;
  memset(&c, 0, sizeof c);
  c.g = spg_open(conn);
  if (!c.g) return 1;
  const char *lib = 0;
  while (read_req(&r, &line, &cap)) {
    buf out = {0};
    int rc;
    const char *cmd = arg(&r, "cmd");
    if (!lib && spg_install(c.g, &lib)) snprintf(lib_schema, sizeof lib_schema, "%s", lib);
    if (!lib) rc = fail(&c, &out);
    else if (!ok_ident(arg(&r, "schema"))) {
      cerr(&c, "schema must be [a-z0-9_]+");
      rc = fail(&c, &out);
    } else if (cmd && !strcmp(cmd, "init")) rc = cmd_init(&c, &r, &out);
    else if (cmd && !strcmp(cmd, "query")) rc = cmd_query(&c, &r, &out);
    else if (cmd && !strcmp(cmd, "update")) rc = cmd_update(&c, &r, &out);
    else {
      cerr(&c, "unknown command %s", cmd ? cmd : "");
      rc = fail(&c, &out);
    }
    if (!out.p) bput(&out, "{}");
    printf("%d %zu\n", rc, out.n);
    fwrite(out.p, 1, out.n, stdout);
    fflush(stdout);
    bfree(&out);
    ctx_reset(&c);
    for (int i = 0; i < r.nparts; i++) free(r.part[i]);
  }
  free(line);
  spg_close(c.g);
  PQfinish(conn);
  return 0;
}
