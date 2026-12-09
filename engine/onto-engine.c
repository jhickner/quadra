#define _POSIX_C_SOURCE 200809L

#include "sparql_pg.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "serd/serd.h"

#define VMAX "9223372036854775807"

static const char *usage =
    "usage: onto-engine --db URL [--read-only]\n"
    "\n"
    "Reads requests on stdin and answers each on stdout.\n"
    "Request: one line of tab-separated fields CMD KEY=VALUE..., then the payload parts named by parts=N,M,...\n"
    "Answer:  'RC LEN' then LEN bytes of JSON. RC 0 ok, 1 error, 3 edit-set hash mismatch.\n"
    "fns maps SPARQL extension function IRIs to SQL functions that take and return rt values.\n"
    "--read-only answers only query; values a query computes get session-local term ids instead of rows in term,\n"
    "and plan=1 lists them as qterms for the connection that runs the SQL.\n"
    "\n"
    "  init    schema= [reset=1] [closures=IRI ...]   install the runtime, create the dataset schema\n"
    "  whoami  schema=                                 the database user and whether the session is read-only\n"
    "  query   schema= [as_of=N] [acl=IRI ...] [vis=1 [markings=M ...] [graph_prefixes=PREFIX ...] [asof=TIME] [hide=KEY ...]] [limit=N] [timeout_ms=N] [max_cost=X] [max_patterns=N] [base=IRI] [sql=1] [plan=1] [fns=IRI=SQLFN ...]\n"
    "          [knn=IRI knn_sql=TEMPLATE] [settings=K]\n"
    "          vis=1: graph_meta rows with a readable marking, valid at asof and without a hidden key, graphs under graph_prefixes\n"
    "          without a graph_meta row, plus the default graph\n"
    "          part 0: SPARQL query; plan=1 answers the decoding SQL, vars and cost without running it;\n"
    "          settings=K: parts 1..2K are name and value pairs set with set_config for the query's transaction;\n"
    "          knn: triple patterns ?x <IRI> (\"text\"|<node> k \"exact\" \"model=ID\") run TEMPLATE as a subquery with column s,\n"
    "          filling {arg} {kind} {k} {exact} {model} and {vis(EXPR)}, which tests EXPR against the query's dataset and graph access\n"
    "  update  schema= mode=stage|apply [expect=HASH] [action=A] [params=P] [allow_load=PREFIX ...] [base=IRI] [sqlcheck=1] [fns=IRI=SQLFN ...]\n"
    "          part 0: SPARQL Update; parts 1..: SPARQL queries run after the update in the same transaction;\n"
    "          sqlcheck=1 runs the last part as SQL instead\n"
    "  load    schema= [files=N] [graph=IRI] [graphs=IRI ...] [graph_prefixes=PREFIX ...] [syntax=ttl|nt|nq|trig] [base=IRI] [replace=1] [action=A] [params=P] [check=1] [post=K]\n"
    "          parts 0..N-1: RDF file paths, streamed through COPY into staging and inserted set-based as one version;\n"
    "          check=1: next part is SQL over ld_focus(id) whose rows reject the load; post=K: next part is SQL run before\n"
    "          commit with $1 version, $2 adds, $3 retires, $4 hash, $5 statements and K more parts as $6..\n";

static PGconn *conn;
static char lib_schema[64];
static int read_only, ro_ready;

typedef struct {
  char *k[64], *v[64];
  int n;
  char *part[64];
  size_t partn[64];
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
  const char *allow_sql;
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
  c->allow_sql = 0;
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

static int reg_knn(ctx *c, req *r) {
  const char *iri = arg(r, "knn"), *tpl = arg(r, "knn_sql");
  if (!iri) return 1;
  return spg_register_knn(c->g, iri, tpl) || gerr(c);
}

static int apply_settings(ctx *c, req *r) {
  int n = arg(r, "settings") ? atoi(arg(r, "settings")) : 0;
  if (n < 0 || 1 + 2 * n > r->nparts) return cerr(c, "settings=K needs K name and value parts after the query");
  for (int i = 0; i < n; i++) {
    const char *vals[2] = {r->part[1 + 2 * i], r->part[2 + 2 * i]};
    PGresult *res = dbqp(c, "select set_config($1, $2, true)", 2, vals);
    if (!res) return 0;
    PQclear(res);
  }
  return 1;
}

static int cmd_whoami(ctx *c, req *r, buf *out) {
  if (!spg_store_use(c->g, arg(r, "schema"))) return fail(c, out);
  PGresult *res = dbq(c, "select current_user, current_setting('transaction_read_only'), coalesce(current_setting('sp.ro', true), '')");
  if (!res) return fail(c, out);
  bput(out, "{\"user\": ");
  jstr(out, PQgetvalue(res, 0, 0));
  bprintf(out, ", \"read_only\": %s, \"engine_read_only\": %s}", !strcmp(PQgetvalue(res, 0, 1), "on") ? "true" : "false", read_only ? "true" : "false");
  PQclear(res);
  return 0;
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

static int vis_word(ctx *c, const char *w, void *x) {
  (void)c;
  bput(x, ", ");
  bsqlstr(x, w);
  return 1;
}

static int vis_prefix(ctx *c, const char *w, void *x) {
  (void)c;
  bput(x, " or starts_with(t.lex, ");
  bsqlstr(x, w);
  bput(x, ")");
  return 1;
}

static int set_vis(ctx *c, req *r) {
  if (!arg(r, "vis")) return 1;
  buf b = {0};
  bput(&b, "select 0::bigint as id union all select m.gid from graph_meta m where m.marking in (''");
  each_word(arg(r, "markings"), vis_word, c, &b);
  bput(&b, ")");
  const char *t = arg(r, "asof");
  if (t && *t) {
    bput(&b, " and (m.valid_from is null or m.valid_from <= ");
    bsqlstr(&b, t);
    bput(&b, "::timestamptz) and (m.valid_to is null or m.valid_to > ");
    bsqlstr(&b, t);
    bput(&b, "::timestamptz)");
  }
  const char *h = arg(r, "hide");
  if (h && *h) {
    bput(&b, " and not (m.keys && array[''");
    each_word(h, vis_word, c, &b);
    bput(&b, "]::text[])");
  }
  const char *pre = arg(r, "graph_prefixes");
  if (pre && *pre) {
    bput(&b, " union all select gr.id from graph gr join term t on t.id = gr.id where t.kind = 1 and (false");
    each_word(pre, vis_prefix, c, &b);
    bput(&b, ") and not exists (select 1 from graph_meta m where m.gid = gr.id)");
  }
  c->allow_sql = pbuf(c, &b);
  return 1;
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
  o->allow_sql = c->allow_sql;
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
  if (!in_txn && !apply_settings(c, r)) goto done;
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
  if (arg(r, "plan")) {
    bprintf(out, "{\"form\": \"%s\", \"vars\": [",
            p.form == SP_Q_ASK ? "ask" : p.form == SP_Q_SELECT ? "select" : p.form == SP_Q_DESCRIBE ? "describe" : "construct");
    for (int i = 0; p.form == SP_Q_SELECT && i < p.nvars; i++) {
      if (i) bput(out, ", ");
      jstr(out, p.vars[i]);
    }
    bput(out, "], \"sql\": ");
    jstr(out, p.decode_sql);
    if (read_only) {
      PGresult *qt = dbq(c, "select id::text, kind::text, lex, dt, lang from pg_temp.sp_qterm order by id");
      if (!qt) goto done;
      bput(out, ", \"qterms\": [");
      for (int y = 0; y < PQntuples(qt); y++) {
        bput(out, y ? ", [" : "[");
        for (int x = 0; x < 5; x++) {
          if (x) bputc(out, ',');
          jstr(out, PQgetvalue(qt, y, x));
        }
        bputc(out, ']');
      }
      bputc(out, ']');
      PQclear(qt);
    }
    bprintf(out, ", \"cost\": %.1f}", cost);
    if (!in_txn && !dbx(c, "rollback")) goto done;
    ok = 1;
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
  if (!spg_store_use(c->g, arg(r, "schema")) || !each_word(arg(r, "fns"), reg_fn, c, 0) || !reg_knn(c, r)) return fail(c, out);
  if (read_only && ((!ro_ready && !dbx(c, "begin read write; select sp_ro_session(); commit")) || !dbx(c, "delete from pg_temp.sp_qterm"))) return fail(c, out);
  ro_ready = 1;
  sp_options so = {0};
  so.base = (char *)arg(r, "base");
  so.accept = SP_ACCEPT_QUERY;
  sp_request *q = 0;
  sp_error pe;
  memset(&pe, 0, sizeof pe);
  int rc = sp_parse(r->nparts ? r->part[0] : "", r->nparts ? (int)r->partn[0] : 0, &so, &q, &pe);
  if (rc != SP_OK) return parse_err(out, &pe, rc);
  int ok = set_acl(c, r) && set_vis(c, r) ? run_select(c, r, q->query, 0, out) : 0;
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
  if (!spg_store_use(c->g, arg(r, "schema")) || !each_word(arg(r, "fns"), reg_fn, c, 0) || !reg_knn(c, r)) return fail(c, out);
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
  int sqlchk = arg(r, "sqlcheck") && r->nparts > 1;
  for (int i = 1; i < r->nparts; i++) {
    if (i > 1) bput(out, ", ");
    if (sqlchk && i == r->nparts - 1) {
      if (!dbx(c, "savepoint chk")) goto bad;
      PGresult *cr = dbq(c, r->part[i]);
      if (!cr) {
        bput(out, "{\"error\": ");
        jstr(out, c->err);
        bput(out, "}");
        c->err[0] = 0;
        if (!dbx(c, "rollback to savepoint chk")) goto bad;
        continue;
      }
      bput(out, "{\"rows\": [");
      for (int y = 0; y < PQntuples(cr); y++) {
        bput(out, y ? ",\n[" : "\n[");
        for (int x = 0; x < PQnfields(cr); x++) {
          if (x) bputc(out, ',');
          jval(out, cr, y, x);
        }
        bputc(out, ']');
      }
      bput(out, "]}");
      PQclear(cr);
      if (!dbx(c, "release savepoint chk")) goto bad;
      continue;
    }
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

typedef struct {
  uint32_t h[8];
  uint64_t len;
  unsigned char b[64];
  size_t n;
} sha256;

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
    0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
    0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
    0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, k) (((x) >> (k)) | ((x) << (32 - (k))))

static void sha_block(sha256 *s, const unsigned char *p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++)
    w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | (uint32_t)p[4 * i + 3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
  for (int i = 0; i < 64; i++) {
    uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
    uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  s->h[0] += a;
  s->h[1] += b;
  s->h[2] += c;
  s->h[3] += d;
  s->h[4] += e;
  s->h[5] += f;
  s->h[6] += g;
  s->h[7] += h;
}

static void sha_init(sha256 *s) {
  static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  memcpy(s->h, iv, sizeof iv);
  s->len = 0;
  s->n = 0;
}

static void sha_add(sha256 *s, const void *d, size_t n) {
  const unsigned char *p = d;
  s->len += n;
  while (n) {
    size_t k = 64 - s->n;
    if (k > n) k = n;
    memcpy(s->b + s->n, p, k);
    s->n += k;
    p += k;
    n -= k;
    if (s->n == 64) {
      sha_block(s, s->b);
      s->n = 0;
    }
  }
}

static void sha_end(sha256 *s, unsigned char out[32]) {
  uint64_t bits = s->len * 8;
  unsigned char pad[72] = {0x80};
  size_t padn = s->n < 56 ? 56 - s->n : 120 - s->n;
  sha_add(s, pad, padn);
  unsigned char L[8];
  for (int i = 0; i < 8; i++) L[i] = (unsigned char)(bits >> (56 - 8 * i));
  sha_add(s, L, 8);
  for (int i = 0; i < 8; i++) {
    out[4 * i] = (unsigned char)(s->h[i] >> 24);
    out[4 * i + 1] = (unsigned char)(s->h[i] >> 16);
    out[4 * i + 2] = (unsigned char)(s->h[i] >> 8);
    out[4 * i + 3] = (unsigned char)s->h[i];
  }
}

static size_t u8len(const char *s, size_t n) {
  size_t c = 0;
  for (size_t i = 0; i < n; i++)
    if (((unsigned char)s[i] & 0xC0) != 0x80) c++;
  return c;
}

static void term_hash(int k, const char *v, size_t vn, const char *dt, const char *lang, unsigned char out[32]) {
  sha256 s;
  char t[64];
  sha_init(&s);
  int n = snprintf(t, sizeof t, "%d:%zu:", k, u8len(v, vn));
  sha_add(&s, t, (size_t)n);
  sha_add(&s, v, vn);
  size_t dn = strlen(dt);
  n = snprintf(t, sizeof t, "%zu:", u8len(dt, dn));
  sha_add(&s, t, (size_t)n);
  sha_add(&s, dt, dn);
  sha_add(&s, "@", 1);
  for (const char *p = lang; *p; p++) {
    char ch = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
    sha_add(&s, &ch, 1);
  }
  sha_end(&s, out);
}

#define BL_CACHE (1 << 16)
#define BL_FLUSH (1 << 20)
#define XSD_STRING "http://www.w3.org/2001/XMLSchema#string"
#define RDF_LANGSTRING "http://www.w3.org/1999/02/22-rdf-syntax-ns#langString"

typedef struct {
  SerdEnv *env;
  buf out, tmp;
  sha256 all;
  long long load_id, nst;
  int file;
  unsigned char (*cache)[32];
  char err[1024];
} bl;

static void bl_hex(buf *b, const unsigned char *h) {
  static const char *x = "0123456789abcdef";
  char s[67];
  s[0] = '\\';
  s[1] = '\\';
  s[2] = 'x';
  for (int i = 0; i < 32; i++) {
    s[3 + 2 * i] = x[h[i] >> 4];
    s[4 + 2 * i] = x[h[i] & 15];
  }
  bputn(b, s, sizeof s);
}

static void bl_esc(buf *b, const char *s, size_t n) {
  size_t from = 0;
  for (size_t i = 0; i < n; i++) {
    const char *rep = s[i] == '\\' ? "\\\\" : s[i] == '\t' ? "\\t" : s[i] == '\n' ? "\\n" : s[i] == '\r' ? "\\r" : 0;
    if (!rep) continue;
    bputn(b, s + from, i - from);
    bput(b, rep);
    from = i + 1;
  }
  bputn(b, s + from, n - from);
}

static void bl_term(bl *l, int k, const char *v, size_t vn, const char *dt, const char *lang, unsigned char h[32]) {
  term_hash(k, v, vn, dt, lang, h);
  uint32_t slot = ((uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16) & (BL_CACHE - 1);
  if (!memcmp(l->cache[slot], h, 32)) return;
  memcpy(l->cache[slot], h, 32);
  bput(&l->out, "1\t");
  bl_hex(&l->out, h);
  bprintf(&l->out, "\t\\N\t\\N\t\\N\t%d\t", k);
  bl_esc(&l->out, v, vn);
  bputc(&l->out, '\t');
  bl_esc(&l->out, dt, strlen(dt));
  bputc(&l->out, '\t');
  bl_esc(&l->out, lang, strlen(lang));
  bputc(&l->out, '\n');
}

static int bl_absolute(const char *s) {
  if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return 0;
  for (s++; *s; s++) {
    if (*s == ':') return 1;
    if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '+' || *s == '-' || *s == '.')) return 0;
  }
  return 0;
}

static int bl_node(bl *l, const SerdNode *nd, unsigned char h[32]) {
  if (nd->type == SERD_BLANK) {
    l->tmp.n = 0;
    bprintf(&l->tmp, "b%lldx%dx", l->load_id, l->file);
    bputn(&l->tmp, (const char *)nd->buf, nd->n_bytes);
    bl_term(l, 2, l->tmp.p, l->tmp.n, "", "", h);
    return 1;
  }
  if (nd->type == SERD_URI && bl_absolute((const char *)nd->buf)) {
    bl_term(l, 1, (const char *)nd->buf, nd->n_bytes, "", "", h);
    return 1;
  }
  SerdNode e = serd_env_expand_node(l->env, nd);
  if (!e.buf) {
    snprintf(l->err, sizeof l->err, "cannot expand <%s>", (const char *)nd->buf);
    return 0;
  }
  bl_term(l, 1, (const char *)e.buf, e.n_bytes, "", "", h);
  serd_node_free(&e);
  return 1;
}

static SerdStatus bl_base(void *hd, const SerdNode *uri) { return serd_env_set_base_uri(((bl *)hd)->env, uri); }

static SerdStatus bl_prefix(void *hd, const SerdNode *name, const SerdNode *uri) { return serd_env_set_prefix(((bl *)hd)->env, name, uri); }

static SerdStatus bl_error(void *hd, const SerdError *e) {
  bl *l = hd;
  if (l->err[0]) return SERD_SUCCESS;
  char m[512];
  va_list ap;
  va_copy(ap, *e->args);
  vsnprintf(m, sizeof m, e->fmt, ap);
  va_end(ap);
  size_t n = strlen(m);
  while (n && (m[n - 1] == '\n' || m[n - 1] == '\r')) m[--n] = 0;
  snprintf(l->err, sizeof l->err, "%s:%u:%u: %s", e->filename ? (const char *)e->filename : "", e->line, e->col, m);
  return SERD_SUCCESS;
}

static SerdStatus bl_stmt(void *hd, SerdStatementFlags fl, const SerdNode *g, const SerdNode *s, const SerdNode *p, const SerdNode *o,
                          const SerdNode *dt, const SerdNode *lang) {
  (void)fl;
  bl *l = hd;
  static const unsigned char zero[32];
  unsigned char hg[32], hs[32], hp[32], ho[32];
  if (g && !g->buf) g = 0;
  if (!bl_node(l, s, hs) || !bl_node(l, p, hp) || (g && !bl_node(l, g, hg))) return SERD_ERR_UNKNOWN;
  if (o->type == SERD_LITERAL) {
    if (lang && lang->buf) {
      bl_term(l, 3, (const char *)o->buf, o->n_bytes, RDF_LANGSTRING, (const char *)lang->buf, ho);
    } else if (dt && dt->buf) {
      SerdNode e = serd_env_expand_node(l->env, dt);
      if (!e.buf) {
        snprintf(l->err, sizeof l->err, "cannot expand datatype %s", (const char *)dt->buf);
        return SERD_ERR_UNKNOWN;
      }
      bl_term(l, 3, (const char *)o->buf, o->n_bytes, (const char *)e.buf, "", ho);
      serd_node_free(&e);
    } else {
      bl_term(l, 3, (const char *)o->buf, o->n_bytes, XSD_STRING, "", ho);
    }
  } else if (!bl_node(l, o, ho)) {
    return SERD_ERR_UNKNOWN;
  }
  bput(&l->out, "2\t");
  if (g) bl_hex(&l->out, hg);
  else bput(&l->out, "\\N");
  bputc(&l->out, '\t');
  bl_hex(&l->out, hs);
  bputc(&l->out, '\t');
  bl_hex(&l->out, hp);
  bputc(&l->out, '\t');
  bl_hex(&l->out, ho);
  bput(&l->out, "\t\\N\t\\N\t\\N\t\\N\n");
  sha_add(&l->all, g ? hg : zero, 32);
  sha_add(&l->all, hs, 32);
  sha_add(&l->all, hp, 32);
  sha_add(&l->all, ho, 32);
  l->nst++;
  if (l->out.n >= BL_FLUSH) {
    if (PQputCopyData(conn, l->out.p, (int)l->out.n) != 1) {
      snprintf(l->err, sizeof l->err, "postgres: %s", PQerrorMessage(conn));
      return SERD_ERR_UNKNOWN;
    }
    l->out.n = 0;
  }
  return SERD_SUCCESS;
}

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

static SerdSyntax bl_syntax(const char *hint, const char *path) {
  const char *x = hint && *hint ? hint : strrchr(path, '.') ? strrchr(path, '.') + 1 : "";
  if (!strcmp(x, "nt")) return SERD_NTRIPLES;
  if (!strcmp(x, "nq")) return SERD_NQUADS;
  if (!strcmp(x, "trig")) return SERD_TRIG;
  return SERD_TURTLE;
}

static int bl_file(ctx *c, bl *l, const char *path, const char *base, const char *hint) {
  FILE *f = fopen(path, "rb");
  if (!f) return cerr(c, "cannot open %s", path);
  PGresult *r = PQexec(conn, "copy ld_in (t, h1, h2, h3, h4, k, lex, dt, lang) from stdin");
  if (PQresultStatus(r) != PGRES_COPY_IN) {
    cerr(c, "postgres: %s", PQresultErrorMessage(r));
    PQclear(r);
    fclose(f);
    return 0;
  }
  PQclear(r);
  char *fu = 0;
  if (!base) {
    buf u = {0};
    char cwd[4096];
    bput(&u, "file://");
    if (path[0] != '/' && getcwd(cwd, sizeof cwd)) {
      bput(&u, cwd);
      bputc(&u, '/');
    }
    bput(&u, path);
    fu = u.p;
  }
  SerdNode bn = serd_node_from_string(SERD_URI, (const uint8_t *)(base ? base : fu));
  l->env = serd_env_new(&bn);
  SerdReader *rd = serd_reader_new(bl_syntax(hint, path), l, 0, bl_base, bl_prefix, bl_stmt, 0);
  serd_reader_set_strict(rd, 1);
  serd_reader_set_error_sink(rd, bl_error, l);
  SerdStatus st = serd_reader_read_file_handle(rd, f, (const uint8_t *)path);
  serd_reader_free(rd);
  serd_env_free(l->env);
  l->env = 0;
  fclose(f);
  free(fu);
  int bad = l->err[0] || st > SERD_FAILURE;
  if (bad) cerr(c, "syntax error loading %s: %s", path, l->err[0] ? l->err : (const char *)serd_strerror(st));
  if (!bad && l->out.n && PQputCopyData(conn, l->out.p, (int)l->out.n) != 1) bad = cerr(c, "postgres: %s", PQerrorMessage(conn)) + 1;
  l->out.n = 0;
  PQputCopyEnd(conn, bad ? "load aborted" : 0);
  int ok = !bad;
  while ((r = PQgetResult(conn))) {
    if (PQresultStatus(r) != PGRES_COMMAND_OK && ok) {
      cerr(c, "postgres: %s", PQresultErrorMessage(r));
      ok = 0;
    }
    PQclear(r);
  }
  return ok;
}

static long long bl_count(ctx *c, const char *sql) {
  PGresult *r = dbq(c, sql);
  if (!r) return -1;
  long long n = atoll(PQcmdTuples(r));
  PQclear(r);
  return n;
}

static int add_graph_iri(ctx *c, const char *iri, void *x) {
  buf *b = x;
  if (b->n) bputc(b, ',');
  bput(b, "sp_hash(1, ");
  bsqlstr(b, iri);
  bput(b, ", '', '')");
  (void)c;
  return 1;
}

static int add_graph_prefix(ctx *c, const char *pre, void *x) {
  buf *b = x;
  bput(b, " or starts_with(t.lex, ");
  bsqlstr(b, pre);
  bput(b, ")");
  (void)c;
  return 1;
}

static const char *bl_terms_sql =
    "insert into term (id, kind, lex, dt, lang, h) select nextval('term_seq'), 1, x.dt, null, '', x.dh from "
    "(select distinct dt, sp_hash(1, dt, '', '') dh from ld_t where k = 3) x "
    "where not exists (select 1 from term t where t.h = x.dh) on conflict (h) do nothing";

static const char *bl_terms2_sql =
    "insert into term (id, kind, lex, dt, lang, h, num, dbl, ts) select nextval('term_seq'), l.k, l.lex, d.id, l.lang, l.h, "
    "case when sp_ntype(l.r) in (1, 2) then l.lex::numeric end, "
    "case when sp_ntype(l.r) in (1, 2) then l.lex::numeric::float8 when sp_ntype(l.r) > 2 then sp_dbl(l.r) end, "
    "case when l.k = 3 then sp_ts(l.r) end "
    "from (select *, row(k, lex, dt, lang)::rt r from ld_t) l "
    "left join term d on l.k = 3 and d.h = sp_hash(1, l.dt, '', '') "
    "where not exists (select 1 from term t where t.h = l.h) on conflict (h) do nothing";

static int cmd_load(ctx *c, req *r, buf *out) {
  if (!spg_store_use(c->g, arg(r, "schema"))) return fail(c, out);
  int nfiles = arg(r, "files") ? atoi(arg(r, "files")) : 1;
  int chk = arg(r, "check") && !strcmp(arg(r, "check"), "1");
  int npost = arg(r, "post") ? atoi(arg(r, "post")) : -1;
  if (nfiles < 1 || npost > 8 || nfiles + chk + (npost >= 0 ? npost + 1 : 0) != r->nparts) {
    cerr(c, "load needs files=N file parts, then the check part when check=1, then the post part and its K values when post=K");
    return fail(c, out);
  }
  const char *graph = arg(r, "graph"), *base = arg(r, "base"), *hint = arg(r, "syntax"), *allowed = arg(r, "graphs");
  int replace = arg(r, "replace") && !strcmp(arg(r, "replace"), "1");
  double t0 = now_ms(), t1 = t0, t2 = t0, t3 = t0;
  bl l;
  memset(&l, 0, sizeof l);
  l.cache = calloc(BL_CACHE, 32);
  if (!l.cache) abort();
  sha_init(&l.all);
  int applied = 0, ok = 0;
  long long v = -1, adds = 0, rets = 0, nterms = 0;
  char hex[65] = "";
  buf chkout = {0};
  if (!dbx(c, "begin") ||
      !dbx(c, "create temp table ld_in (t int2, h1 bytea, h2 bytea, h3 bytea, h4 bytea, k int2, lex text, dt text, lang text) on commit drop"))
    goto bad;
  PGresult *res = dbq(c, "select nextval('load_seq')");
  if (!res) goto bad;
  l.load_id = atoll(PQgetvalue(res, 0, 0));
  PQclear(res);
  for (int i = 0; i < nfiles; i++) {
    l.file = i;
    if (!bl_file(c, &l, r->part[i], base, hint)) goto bad;
  }
  unsigned char dg[32];
  sha_end(&l.all, dg);
  for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", dg[i]);
  t1 = now_ms();
  long long G = 0;
  if (graph && *graph && (G = spg_iri_id(c->g, graph, 1)) < 0) {
    gerr(c);
    goto bad;
  }
  if (!dbx(c, "analyze ld_in") ||
      !dbx(c, "create temp table ld_t on commit drop as select distinct on (h1) h1 as h, k, lex, dt, lang from ld_in where t = 1"))
    goto bad;
  long long n1 = bl_count(c, bl_terms_sql), n2 = n1 < 0 ? -1 : bl_count(c, bl_terms2_sql);
  if (n2 < 0) goto bad;
  nterms = n1 + n2;
  if (!dbx(c, pfmt(c, "create temp table ld_q on commit drop as select distinct coalesce(tg.id, %lld) as g, ts.id as s, tp.id as p, tob.id as o "
                      "from ld_in q join term ts on ts.h = q.h2 join term tp on tp.h = q.h3 join term tob on tob.h = q.h4 "
                      "left join term tg on tg.h = q.h1 where q.t = 2", G)) ||
      !dbx(c, "analyze ld_q"))
    goto bad;
  const char *prefixes = arg(r, "graph_prefixes");
  if (allowed || prefixes) {
    buf a = {0}, pf = {0};
    each_word(allowed, add_graph_iri, c, &a);
    bput(&pf, "false");
    each_word(prefixes, add_graph_prefix, c, &pf);
    res = dbq(c, pfmt(c, "select coalesce(string_agg(case when x.g = 0 then 'the default graph' else sp_ntid(x.g) end, ', '), '') "
                         "from (select distinct g from ld_q) x where x.g not in (select id from term where h in (%s)) "
                         "and not exists (select 1 from term t where t.id = x.g and t.kind = 1 and (%s))", a.n ? a.p : "null", pf.p));
    bfree(&a);
    bfree(&pf);
    if (!res) goto bad;
    if (*PQgetvalue(res, 0, 0)) {
      cerr(c, "load writes outside its target graphs: %s", PQgetvalue(res, 0, 0));
      PQclear(res);
      goto bad;
    }
    PQclear(res);
  }
  v = spg_version_begin(c->g, arg(r, "action") ? arg(r, "action") : "bulkLoad", arg(r, "params"));
  if (v < 0) {
    gerr(c);
    goto bad;
  }
  if (!dbx(c, pfmt(c, "insert into graph (id, added_in) select distinct g, %lld from ld_q where g <> 0 on conflict (id) do update "
                      "set retired_in = " VMAX ", added_in = excluded.added_in where graph.retired_in <> " VMAX, v)))
    goto bad;
  if (!dbx(c, "create temp table ld_focus (id bigint primary key) on commit drop; insert into ld_focus select distinct s from ld_q"))
    goto bad;
  if (replace) {
    rets = bl_count(c, pfmt(c, "with d as (delete from quad_head q where q.g in (select distinct g from ld_q) and not exists "
                               "(select 1 from ld_q x where x.g = q.g and x.s = q.s and x.p = q.p and x.o = q.o) returning q.*), "
                               "h as (insert into quad_hist (id, g, s, p, o, added_in, retired_in) select id, g, s, p, o, added_in, %lld from d), "
                               "f as (insert into ld_focus select distinct s from d on conflict do nothing) "
                               "insert into edit (changeset, version, op, quad, g, s, p, o) select %lld, %lld, 2, id, g, s, p, o from d",
                            v, v, v));
    if (rets < 0) goto bad;
  }
  adds = bl_count(c, pfmt(c, "with ins as (insert into quad_head (id, g, s, p, o, added_in) select nextval('quad_seq'), g, s, p, o, %lld from ld_q "
                             "on conflict do nothing returning id, g, s, p, o) "
                             "insert into edit (changeset, version, op, quad, g, s, p, o) select %lld, %lld, 1, id, g, s, p, o from ins",
                          v, v, v));
  if (adds < 0) goto bad;
  if (!dbx(c, "analyze ld_focus")) goto bad;
  t2 = now_ms();
  int pass = 1;
  if (chk) {
    PGresult *cr = dbq(c, r->part[nfiles]);
    if (!cr) {
      bput(&chkout, "{\"error\": ");
      jstr(&chkout, c->err);
      bput(&chkout, "}");
      pass = 0;
    } else {
      bput(&chkout, "{\"rows\": [");
      for (int y = 0; y < PQntuples(cr); y++) {
        bput(&chkout, y ? ",\n[" : "\n[");
        for (int x = 0; x < PQnfields(cr); x++) {
          if (x) bputc(&chkout, ',');
          jval(&chkout, cr, y, x);
        }
        bputc(&chkout, ']');
      }
      bput(&chkout, "]}");
      pass = PQntuples(cr) == 0;
      PQclear(cr);
    }
  }
  t3 = now_ms();
  if (pass) {
    if (!dbx(c, pfmt(c, "select sp_closure_refresh(x.g, x.p, %lld) from (select distinct e.g, e.p from edit e join closure_pred cp on cp.p = e.p "
                        "where e.version = %lld) x", v, v)) ||
        !dbx(c, pfmt(c, "create temp table ld_p on commit drop as select distinct p from edit where version = %lld; "
                        "insert into pred_stats (p, part_group, n, ns, no) select q.p, 0, count(*), count(distinct q.s), count(distinct q.o) "
                        "from quad_head q where q.p in (select p from ld_p) group by q.p "
                        "on conflict (p, part_group) do update set n = excluded.n, ns = excluded.ns, no = excluded.no; "
                        "delete from pred_stats ps where ps.p in (select p from ld_p) and not exists (select 1 from quad_head q where q.p = ps.p)", v)) ||
        !dbx(c, pfmt(c, "update version set adds = %lld, retires = %lld where id = %lld", adds, rets, v)) ||
        !dbx(c, pfmt(c, "update changeset set edit_hash = decode('%s', 'hex') where id = %lld", hex, v)) ||
        !dbx(c, pfmt(c, "insert into feed (version, first_seq, last_seq) select %lld, min(seq), max(seq) from edit where version = %lld", v, v)))
      goto bad;
    if (npost >= 0) {
      const char *vals[13];
      vals[0] = pfmt(c, "%lld", v);
      vals[1] = pfmt(c, "%lld", adds);
      vals[2] = pfmt(c, "%lld", rets);
      vals[3] = hex;
      vals[4] = pfmt(c, "%lld", l.nst);
      for (int i = 0; i < npost; i++) vals[5 + i] = r->part[nfiles + chk + 1 + i];
      PGresult *pr = dbqp(c, r->part[nfiles + chk], 5 + npost, vals);
      if (!pr) goto bad;
      PQclear(pr);
    }
    if (!dbx(c, "commit")) goto bad;
    applied = 1;
    PGresult *st = dbq(c, pfmt(c, "select %lld > 50 + 0.1 * greatest(reltuples, 0) from pg_class where oid = 'quad_head'::regclass", adds + rets));
    int stale = st && PQntuples(st) == 1 && PQgetvalue(st, 0, 0)[0] == 't';
    if (st) PQclear(st);
    if (stale && !dbx(c, "analyze quad_head; analyze term")) goto bad;
  } else if (!dbx(c, "rollback")) {
    goto bad;
  }
  bprintf(out, "{\"version\": %lld, \"hash\": \"%s\", \"statements\": %lld, \"adds\": %lld, \"retires\": %lld, \"terms\": %lld, \"applied\": %s, ",
          applied ? v : -1, hex, l.nst, adds, rets, nterms, applied ? "true" : "false");
  bprintf(out, "\"check\": %s, \"ms\": {\"parse\": %.0f, \"write\": %.0f, \"check\": %.0f, \"total\": %.0f}}", chkout.p ? chkout.p : "null",
          t1 - t0, t2 - t1, t3 - t2, now_ms() - t0);
  ok = 1;
bad:
  bfree(&chkout);
  bfree(&l.out);
  bfree(&l.tmp);
  free(l.cache);
  return ok ? 0 : fail(c, out);
}

static long long read_line(char **line, size_t *cap, FILE *f) {
  size_t n = 0;
  int ch;
  while ((ch = getc(f)) != EOF) {
    if (n + 2 > *cap) {
      size_t m = *cap ? *cap * 2 : 4096;
      char *p = realloc(*line, m);
      if (!p) abort();
      *line = p;
      *cap = m;
    }
    (*line)[n++] = (char)ch;
    if (ch == '\n') break;
  }
  if (!n) return -1;
  (*line)[n] = 0;
  return (long long)n;
}

static int read_req(req *r, char **line, size_t *cap) {
  memset(r, 0, sizeof *r);
  long long n = read_line(line, cap, stdin);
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
    for (char *t = strtok(d, ","); t && r->nparts < 64; t = strtok(0, ",")) {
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
    else if (!strcmp(argv[i], "--read-only")) read_only = 1;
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
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif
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
    } else if (cmd && !strcmp(cmd, "whoami")) rc = cmd_whoami(&c, &r, &out);
    else if (read_only && (!cmd || strcmp(cmd, "query"))) {
      cerr(&c, "this engine is read-only; it answers only query");
      rc = fail(&c, &out);
    } else if (cmd && !strcmp(cmd, "init")) rc = cmd_init(&c, &r, &out);
    else if (cmd && !strcmp(cmd, "query")) rc = cmd_query(&c, &r, &out);
    else if (cmd && !strcmp(cmd, "update")) rc = cmd_update(&c, &r, &out);
    else if (cmd && !strcmp(cmd, "load")) rc = cmd_load(&c, &r, &out);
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
