#define _POSIX_C_SOURCE 200809L

#include "pgc.h"
#include "sparql_pg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const char pgc_schema_sql[];
extern const char pgc_funcs_sql[];

typedef struct {
  char *iri, *sql;
  int nargs;
  char *score;
  char *cfn[4], *col[4];
  int ncol;
} spg_fn;

struct spg {
  pgc c;
  char lib[64];
  spg_fn *fns;
  int nfns;
  spg_fn *knns;
  int nknns;
};

static const char *ext_fn(void *ctx, const char *iri, int nargs) {
  spg *g = ctx;
  for (int i = 0; i < g->nfns; i++)
    if (!strcmp(g->fns[i].iri, iri) && (g->fns[i].nargs < 0 || g->fns[i].nargs == nargs)) return g->fns[i].sql;
  return 0;
}

static const char *knn_fn(void *ctx, const char *iri) {
  spg *g = ctx;
  for (int i = 0; i < g->nknns; i++)
    if (!strcmp(g->knns[i].iri, iri)) return g->knns[i].sql;
  return 0;
}

static const char *knn_score_fn(void *ctx, const char *iri) {
  spg *g = ctx;
  for (int i = 0; i < g->nknns; i++)
    if (!strcmp(g->knns[i].iri, iri)) return g->knns[i].score;
  return 0;
}

static const char *knn_col_fn(void *ctx, const char *iri, int i, const char **col) {
  spg *g = ctx;
  for (int k = 0; k < g->nknns; k++)
    if (!strcmp(g->knns[k].iri, iri)) {
      if (i < 0 || i >= g->knns[k].ncol) return 0;
      *col = g->knns[k].col[i];
      return g->knns[k].cfn[i];
    }
  return 0;
}

static void hook(spg *g) {
  g->c.dh.ext = ext_fn;
  g->c.dh.ectx = g;
  g->c.qh.knn = knn_fn;
  g->c.qh.knn_score = knn_score_fn;
  g->c.qh.knn_col = knn_col_fn;
}

const char *spg_schema_sql(void) { return pgc_schema_sql; }
const char *spg_funcs_sql(void) { return pgc_funcs_sql; }

spg *spg_open(PGconn *db) {
  spg *g = calloc(1, sizeof *g);
  if (g) {
    pgc_init(&g->c, db);
    hook(g);
  }
  return g;
}

void spg_close(spg *g) {
  if (!g) return;
  pgc_reset(&g->c);
  for (int i = 0; i < g->nfns; i++) {
    free(g->fns[i].iri);
    free(g->fns[i].sql);
  }
  free(g->fns);
  for (int i = 0; i < g->nknns; i++) {
    free(g->knns[i].iri);
    free(g->knns[i].sql);
    free(g->knns[i].score);
    for (int k = 0; k < g->knns[i].ncol; k++) free(g->knns[i].cfn[k]), free(g->knns[i].col[k]);
  }
  free(g->knns);
  free(g);
}

void spg_reset(spg *g) {
  PGconn *db = g->c.db;
  pgc_reset(&g->c);
  pgc_init(&g->c, db);
  hook(g);
}

void spg_clear(spg *g) { pgc_clear(&g->c); }

void spg_flush(spg *g) { pgc_flush(&g->c); }

int spg_prime(spg *g) { return pgc_load_stats(&g->c); }

const char *spg_errmsg(const spg *g) { return g->c.err[0] ? g->c.err : 0; }

void spg_opts_init(spg_opts *o) {
  memset(o, 0, sizeof *o);
  o->as_of = -1;
}

static unsigned long long fnv(const char *s) {
  unsigned long long h = 1469598103934665603ull;
  while (*s) h = (h ^ (unsigned char)*s++) * 1099511628211ull;
  return h;
}

static int ident(spg *g, const char *s) {
  if (!s || !*s || strlen(s) > 48) return cerr(&g->c, "schema must be [a-z0-9_]+");
  for (const char *p = s; *p; p++)
    if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) return cerr(&g->c, "schema must be [a-z0-9_]+");
  return 1;
}

int spg_install(spg *g, const char **lib_schema) {
  pgc *c = &g->c;
  if (!g->lib[0]) {
    char name[64];
    snprintf(name, sizeof name, "sp_lib_%012llx", fnv(pgc_funcs_sql) & 0xffffffffffffull);
    PGresult *r = dbq(c, pfmt(c, "select 1 from pg_namespace where nspname = '%s'", name));
    if (!r) return 0;
    int have = PQntuples(r) > 0;
    PQclear(r);
    if (!have) {
      if (!dbx(c, "begin") || !dbx(c, "select pg_advisory_xact_lock(7291001)")) return 0;
      r = dbq(c, pfmt(c, "select 1 from pg_namespace where nspname = '%s'", name));
      if (!r) return 0;
      have = PQntuples(r) > 0;
      PQclear(r);
      if (!have && (!dbx(c, "create extension if not exists pgcrypto with schema public") ||
                    !dbx(c, pfmt(c, "create schema %s; set local search_path = %s, public; set local check_function_bodies = off", name, name)) ||
                    !dbx(c, pgc_funcs_sql))) {
        PQclear(PQexec(c->db, "rollback"));
        return 0;
      }
      if (!dbx(c, "commit")) return 0;
    }
    snprintf(g->lib, sizeof g->lib, "%s", name);
  }
  if (lib_schema) *lib_schema = g->lib;
  return 1;
}

int spg_store_exists(spg *g, const char *schema, int *exists) {
  pgc *c = &g->c;
  if (!ident(g, schema)) return 0;
  PGresult *r = dbq(c, pfmt(c, "select 1 from pg_namespace where nspname = '%s'", schema));
  if (!r) return 0;
  *exists = PQntuples(r) > 0;
  PQclear(r);
  return 1;
}

int spg_store_use(spg *g, const char *schema) {
  pgc *c = &g->c;
  if (!ident(g, schema) || !spg_install(g, 0)) return 0;
  return dbx(c, pfmt(c, "set search_path = %s, %s, public", schema, g->lib));
}

int spg_store_create(spg *g, const char *schema) {
  pgc *c = &g->c;
  if (!ident(g, schema) || !spg_install(g, 0) || !dbx(c, "begin")) return 0;
  int ok = dbx(c, pfmt(c, "drop schema if exists %s cascade; create schema %s", schema, schema)) &&
           dbx(c, pfmt(c, "set search_path = %s, %s, public", schema, g->lib)) && dbx(c, pgc_schema_sql) &&
           dbx(c, pfmt(c, "insert into meta values ('lib', '%s');"
                          "insert into term (id, kind, lex, h) values (0, 0, '', sp_hash(0, '', '', ''));"
                          "insert into graph (id, added_in) values (0, 0);"
                          "insert into version (id, changeset) values (0, 0);"
                          "insert into changeset (id, base_version, action, status) values (0, 0, 'init', 'applied');"
                          "select sp_register_closure('http://www.w3.org/2000/01/rdf-schema#subClassOf')",
                       g->lib)) &&
           dbx(c, "commit");
  if (!ok) PQclear(PQexec(c->db, "rollback"));
  return ok;
}

int spg_register_closure(spg *g, const char *iri) {
  pgc *c = &g->c;
  buf b = {0};
  bput(&b, "select sp_register_closure(");
  bsqlstr(&b, iri);
  bput(&b, ")");
  return dbx(c, pbuf(c, &b));
}

int spg_register_function(spg *g, const char *iri, const char *sql_name, int nargs) {
  if (!iri || !*iri || !sql_name || !*sql_name) return cerr(&g->c, "function IRI and SQL name are required");
  for (const char *p = sql_name; *p; p++)
    if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '.')) return cerr(&g->c, "SQL function name must be [a-z0-9_.]+");
  for (int i = 0; i < g->nfns; i++)
    if (!strcmp(g->fns[i].iri, iri)) {
      char *q = strdup(sql_name);
      if (!q) return cerr(&g->c, "out of memory");
      free(g->fns[i].sql);
      g->fns[i].sql = q;
      g->fns[i].nargs = nargs;
      return 1;
    }
  spg_fn *f = realloc(g->fns, sizeof *f * (size_t)(g->nfns + 1));
  if (!f) return cerr(&g->c, "out of memory");
  g->fns = f;
  f[g->nfns] = (spg_fn){strdup(iri), strdup(sql_name), nargs, 0, {0}, {0}, 0};
  if (!f[g->nfns].iri || !f[g->nfns].sql) return cerr(&g->c, "out of memory");
  g->nfns++;
  return 1;
}

int spg_register_knn(spg *g, const char *iri, const char *sql_template) {
  if (!iri || !*iri || !sql_template || !*sql_template) return cerr(&g->c, "vector search IRI and SQL template are required");
  for (int i = 0; i < g->nknns; i++)
    if (!strcmp(g->knns[i].iri, iri)) {
      char *q = strdup(sql_template);
      if (!q) return cerr(&g->c, "out of memory");
      free(g->knns[i].sql);
      g->knns[i].sql = q;
      return 1;
    }
  spg_fn *f = realloc(g->knns, sizeof *f * (size_t)(g->nknns + 1));
  if (!f) return cerr(&g->c, "out of memory");
  g->knns = f;
  f[g->nknns] = (spg_fn){strdup(iri), strdup(sql_template), 0, 0, {0}, {0}, 0};
  if (!f[g->nknns].iri || !f[g->nknns].sql) return cerr(&g->c, "out of memory");
  g->nknns++;
  return 1;
}

int spg_register_knn_score(spg *g, const char *iri, const char *fn_iri) {
  for (int i = 0; i < g->nknns; i++)
    if (!strcmp(g->knns[i].iri, iri)) {
      char *f = fn_iri && *fn_iri ? strdup(fn_iri) : 0;
      if (fn_iri && *fn_iri && !f) return cerr(&g->c, "out of memory");
      free(g->knns[i].score);
      g->knns[i].score = f;
      return 1;
    }
  return cerr(&g->c, "vector search IRI is not registered");
}

int spg_register_knn_column(spg *g, const char *iri, const char *fn_iri, const char *col) {
  if (!fn_iri || !*fn_iri || !col || !*col) return cerr(&g->c, "vector search column needs a function IRI and a column name");
  for (const char *p = col; *p; p++)
    if (!((*p >= 'a' && *p <= 'z') || *p == '_')) return cerr(&g->c, "vector search column names are lower-case letters and _");
  for (int i = 0; i < g->nknns; i++)
    if (!strcmp(g->knns[i].iri, iri)) {
      spg_fn *k = &g->knns[i];
      int at = k->ncol;
      for (int j = 0; j < k->ncol; j++)
        if (!strcmp(k->cfn[j], fn_iri)) at = j;
      if (at >= 4) return cerr(&g->c, "vector search takes at most 4 columns");
      char *a = strdup(fn_iri), *b = strdup(col);
      if (!a || !b) return free(a), free(b), cerr(&g->c, "out of memory");
      if (at < k->ncol) free(k->cfn[at]), free(k->col[at]);
      else k->ncol++;
      k->cfn[at] = a;
      k->col[at] = b;
      return 1;
    }
  return cerr(&g->c, "vector search IRI is not registered");
}

long long spg_iri_id(spg *g, const char *iri, int intern) { return term_lookup(&g->c, 1, iri, "", "", intern); }

static int set_opts(spg *g, const spg_opts *o) {
  pgc *c = &g->c;
  spg_opts d;
  if (!o) spg_opts_init(&d), o = &d;
  c->q.as_of = o->as_of;
  c->q.fixed_order = o->fixed_order;
  if (o->base) c->base = (char *)o->base;
  spc_free(c->q.acl);
  c->q.acl = 0;
  c->q.nacl = 0;
  c->q.acl_on = o->allow != 0 || o->allow_sql != 0;
  c->q.acl_rel = o->allow_sql != 0;
  c->q.dflt_rel = 0;
  if (o->allow && !o->allow_sql) {
    if (!(c->q.acl = spc_malloc(sizeof *c->q.acl * (size_t)(o->nallow + 1)))) return cerr(c, "out of memory");
    for (int i = 0; i < o->nallow; i++) {
      long long id = !strcmp(o->allow[i], "default") ? 0 : term_lookup(c, 1, o->allow[i], "", "", 0);
      if (id == -2) return 0;
      if (id >= 0) c->q.acl[c->q.nacl++] = id;
    }
  }
  return 1;
}

#define DECODE_OF(c)                                                                                             \
  "coalesce((select case t.kind when 1 then '<' || t.lex || '>' when 2 then '_:' || t.lex "                      \
  "when 3 then '\"' || sp_nt_esc(t.lex) || '\"' || case when t.lang <> '' then '@' || t.lang "                    \
  "when d.lex = '" XSD "string' then '' else '^^<' || d.lex || '>' end end "                                     \
  "from term t left join term d on d.id = t.dt where t.id = " c "), sp_ntid(" c "))"

const char *spg_decode_ids_sql(void) { return "select u.i, " DECODE_OF("u.i") " from unnest($1::bigint[]) u(i)"; }

int spg_compile(spg *g, const sp_query *q, const spg_opts *o, spg_plan *out) {
  pgc *c = &g->c;
  memset(out, 0, sizeof *out);
  if (!set_opts(g, o)) return 0;
  if (q->base) c->base = q->base;
  spc k;
  pgc_spc(c, &k);
  spc_plan p = {0};
  int ok = 0;
  c->q.ds_set = 0;
  if (o && o->union_default && o->allow_sql && !q->from && !q->from_named) {
    spc_free(c->q.dflt);
    spc_free(c->q.named);
    c->q.dflt = c->q.named = 0;
    c->q.ndflt = c->q.nnamed = 0;
    c->q.explicit_ds = 0;
    c->q.dflt_rel = 1;
    c->q.ds_set = 1;
  } else if (o && o->union_default && !q->from && !q->from_named) {
    long long *ids = 0;
    int n = 0;
    if (c->q.acl_on) {
      ids = c->q.acl;
      n = c->q.nacl;
    } else {
      PGresult *gr = dbq(c, "select id from graph where retired_in = " VMAX);
      if (!gr) goto done;
      n = PQntuples(gr);
      ids = pa(c, sizeof *ids * (size_t)(n + 1));
      for (int i = 0; i < n; i++) ids[i] = atoll(PQgetvalue(gr, i, 0));
      PQclear(gr);
    }
    if (!spm_quad_dataset_ids(&c->q, ids, n, 0, 0, 0)) {
      cerr(c, "out of memory");
      goto done;
    }
  }
  if (!term_prefetch(c, q->algebra)) goto done;
  if (spc_plan_query(&k, q, &p)) {
    pgc_spc_err(c, &k);
    goto done;
  }
  out->form = q->form;
  char *base = p.sql;
  buf w = {0};
  if (o && o->allow_sql) {
    bprintf(&w, "with sp_acl as not materialized (%s) select * from (%s) sp_w", o->allow_sql, p.sql);
    base = w.p;
  }
  int vals = 0;
  for (int i = 0; q->form == SP_Q_SELECT && p.forms && i < p.nids; i++) vals |= p.forms[i] != 0;
  if (vals) {
    buf x = {0};
    bput(&x, "select ");
    for (int i = 0; i < p.nids; i++) {
      int f = p.forms[i];
      bprintf(&x, "%s%sz.c%d%s as c%d", i ? ", " : "", f == 1 ? "sp_intern(" : f == 2 ? "sp_intern(sp_int(" : "", i, f == 1 ? ")" : f == 2 ? "))" : "", i);
    }
    bprintf(&x, " from (%s) z", base);
    out->sql = x.p ? spc_strdup(x.p) : 0;
    free(x.p);
  } else {
    out->sql = spc_strdup(base);
  }
  if (!out->sql) {
    free(w.p);
    cerr(c, "out of memory");
    goto done;
  }
  buf b = {0}, d = {0};
  if (q->form == SP_Q_ASK) {
    bput(&b, out->sql);
    bput(&d, out->sql);
  } else {
    static const char *const spo[] = {"s", "p", "o"};
    int sel = q->form == SP_Q_SELECT, n = sel ? p.nids : 3;
    out->ncols = n;
    out->decoded = calloc((size_t)n + 1, 1);
    bput(&b, "select ");
    bput(&d, "select ");
    for (int i = 0; i < n; i++) {
      int f = sel && p.forms ? p.forms[i] : 0;
      char col[24];
      if (sel) snprintf(col, sizeof col, "z.c%d", i);
      else snprintf(col, sizeof col, "z.%s", spo[i]);
      if (i) bput(&b, ", "), bput(&d, ", ");
      if (f == 1) bprintf(&b, "sp_nt(%s)", col), bprintf(&d, "sp_nt(%s)", col);
      else if (f == 2) bprintf(&b, "'\"' || %s || '\"^^<" XSD "integer>'", col), bprintf(&d, "'\"' || %s || '\"^^<" XSD "integer>'", col);
      else {
        bprintf(&b, DECODE_OF("%s"), col, col);
        bput(&d, col);
      }
      if (out->decoded && f) out->decoded[i] = 1;
    }
    if (!n) bput(&b, "1"), bput(&d, "1");
    bprintf(&b, " from (%s) z", sel ? base : out->sql);
    bprintf(&d, " from (%s) z", sel ? base : out->sql);
  }
  free(w.p);
  out->decode_sql = b.p;
  out->ids_sql = d.p;
  out->vars = calloc((size_t)p.nids + 1, sizeof *out->vars);
  if (!out->decode_sql || !out->ids_sql || !out->vars || (out->ncols && !out->decoded)) {
    cerr(c, "out of memory");
    goto done;
  }
  for (int i = 0; i < p.nids; i++)
    if (!(out->vars[out->nvars++] = strdup(k.vn[p.ids[i]] + 1))) {
      cerr(c, "out of memory");
      goto done;
    }
  ok = 1;
done:
  term_prefetch_end(c);
  c->q.ds_set = 0;
  c->q.dflt_rel = 0;
  spc_plan_free(&p);
  spc_clear(&k);
  if (!ok) spg_plan_free(out);
  return ok;
}

void spg_plan_free(spg_plan *p) {
  if (!p) return;
  spc_free(p->sql);
  free(p->decode_sql);
  free(p->ids_sql);
  free(p->decoded);
  for (int i = 0; p->vars && i < p->nvars; i++) free(p->vars[i]);
  free(p->vars);
  memset(p, 0, sizeof *p);
}

long long spg_version_begin(spg *g, const char *action, const char *params) { return begin_version(&g->c, action, params); }

int spg_version_finish(spg *g, long long version) { return finish_version(&g->c, version); }

int spg_load(spg *g, const char *path, const char *base, const char *graph, long long version) {
  long long gid = 0;
  if (graph && (gid = term_lookup(&g->c, 1, graph, "", "", 1)) < 0) return 0;
  return rdf_load(&g->c, path, base, gid, version, 0);
}

int spg_update(spg *g, const sp_request *req, const spg_opts *o, long long *version) {
  pgc *c = &g->c;
  if (o && o->allow_sql) return cerr(c, "allow_sql applies to queries only");
  int own = PQtransactionStatus(c->db) == PQTRANS_IDLE;
  if (own && !dbx(c, "begin")) return 0;
  int ok = set_opts(g, o) && run_update(c, req, version);
  if (own) {
    if (ok) ok = dbx(c, "commit");
    else PQclear(PQexec(c->db, "rollback"));
  }
  return ok;
}
