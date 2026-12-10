#include "pgc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

long long begin_version(pgc *c, const char *action, const char *params) {
  const char *v[2] = {action, params ? params : ""};
  PGresult *r = dbqp(c, "select sp_begin($1, $2)", 2, v);
  if (!r) return -1;
  long long id = atoll(PQgetvalue(r, 0, 0));
  PQclear(r);
  return id;
}

int finish_version(pgc *c, long long v) { return dbx(c, pfmt(c, "select sp_finish(%lld)", v)); }

static char *retire_sql(pgc *c, long long v, const char *cond) {
  return pfmt(c,
              "with d as (delete from quad_head q where %s returning q.*), "
              "h as (insert into quad_hist (id, g, s, p, o, added_in, retired_in) select id, g, s, p, o, added_in, %lld from d) "
              "insert into edit (changeset, version, op, quad, g, s, p, o) select %lld, %lld, 2, id, g, s, p, o from d",
              cond, v, v, v);
}

static char *retire_src_sql(pgc *c, long long v, const char *src) {
  return pfmt(c,
              "with x as (select distinct g, s, p, o from (%s) z where g is not null and s is not null and p is not null and o is not null), "
              "d as (delete from quad_head q using x where q.g = x.g and q.s = x.s and q.p = x.p and q.o = x.o returning q.*), "
              "h as (insert into quad_hist (id, g, s, p, o, added_in, retired_in) select id, g, s, p, o, added_in, %lld from d) "
              "insert into edit (changeset, version, op, quad, g, s, p, o) select %lld, %lld, 2, id, g, s, p, o from d",
              src, v, v, v);
}

static char *add_src_sql(pgc *c, long long v, const char *src, int check) {
  const char *chk = check ? " join term ts on ts.id = z.s join term tp on tp.id = z.p where ts.kind in (1, 2) and tp.kind = 1 "
                            "and (z.g = 0 or exists (select 1 from term tg where tg.id = z.g and tg.kind = 1))"
                          : "";
  return pfmt(c,
              "with x as (select distinct y.g, y.s, y.p, y.o from (select z.* from (%s) z%s) y where y.g is not null and y.s is not null "
              "and y.p is not null and y.o is not null), "
              "gr as (insert into graph (id, added_in) select distinct g, %lld from x where g <> 0 on conflict (id) do update "
              "set retired_in = " VMAX ", added_in = excluded.added_in where graph.retired_in <> " VMAX "), "
              "ins as (insert into quad_head (id, g, s, p, o, added_in) select nextval('quad_seq'), g, s, p, o, %lld from x "
              "on conflict do nothing returning id, g, s, p, o) "
              "insert into edit (changeset, version, op, quad, g, s, p, o) select %lld, %lld, 1, id, g, s, p, o from ins",
              src, chk, v, v, v, v);
}

static int add_src(pgc *c, long long v, const char *src, int check) {
  if (!dbx(c, pfmt(c, "drop table if exists sp_tq; create temp table sp_tq on commit drop as %s", src))) return 0;
  return dbx(c, add_src_sql(c, v, "select * from sp_tq", check));
}

static int graph_exists(pgc *c, long long id, int *ex) {
  if (id < 0) {
    *ex = 0;
    return 1;
  }
  PGresult *r = dbq(c, pfmt(c, "select exists (select 1 from graph where id = %lld and retired_in = " VMAX ") or exists "
                               "(select 1 from quad_head where g = %lld)", id, id));
  if (!r) return 0;
  *ex = PQgetvalue(r, 0, 0)[0] == 't';
  PQclear(r);
  return 1;
}

static long long gref_id(pgc *c, const sp_graphref *g, int intern) {
  if (g->kind == SP_G_DEFAULT || g->kind == SP_G_NONE) return 0;
  return term_lookup(c, 1, g->iri, "", "", intern);
}

static char *gref_cond(pgc *c, const sp_graphref *g, const char *col) {
  switch (g->kind) {
  case SP_G_NAMED: return pfmt(c, "%s <> 0", col);
  case SP_G_ALL: return "true";
  case SP_G_IRI: {
    long long id = gref_id(c, g, 0);
    return id < 0 ? "false" : pfmt(c, "%s = %lld", col, id);
  }
  default: return pfmt(c, "%s = 0", col);
  }
}

static char *uri_path(pgc *c, const char *iri) {
  if (strncmp(iri, "file://", 7)) return 0;
  const char *p = iri + 7;
  if (strncmp(p, "localhost/", 10) == 0) p += 9;
  buf b = {0};
  for (; *p && *p != '#' && *p != '?'; p++) {
    if (*p == '%' && p[1] && p[2]) {
      char h[3] = {p[1], p[2], 0};
      bputc(&b, (char)strtol(h, 0, 16));
      p += 2;
    } else {
      bputc(&b, *p);
    }
  }
  return pbuf(c, &b);
}

static int clear_graphs(pgc *c, long long v, const sp_graphref *g, int drop) {
  if (!dbx(c, retire_sql(c, v, gref_cond(c, g, "q.g")))) return 0;
  if (!drop) return 1;
  if (g->kind == SP_G_DEFAULT) return 1;
  return dbx(c, pfmt(c, "update graph set retired_in = %lld where id <> 0 and retired_in = " VMAX " and %s", v,
                     gref_cond(c, g, "id")));
}

static int apply_tpl(pgc *c, long long v, spc *k, const sp_node *q, const sp_node *g, const spc_rel *sol, const char *solsrc, int ins,
                     int opn) {
  char pfx[64];
  snprintf(pfx, sizeof pfx, "u%lldx%dx", v, opn);
  char *s = spc_template_sql(k, q, g, sol, solsrc, pfx);
  if (k->rc) return pgc_spc_err(c, k);
  if (!s) return 1;
  int ok = ins ? add_src(c, v, s, 1) : dbx(c, retire_src_sql(c, v, s));
  spc_free(s);
  return ok;
}

static int op_modify(pgc *c, long long v, const sp_op *op, int opn) {
  spc k;
  pgc_spc(c, &k);
  long long wg = op->with ? term_lookup(c, 1, op->with, "", "", 0) : 0;
  if (wg == -2) return 0;
  if (op->using_default || op->using_named) {
    if (!spm_quad_dataset(&k, &c->q, op->using_default, op->using_named)) return pgc_spc_err(c, &k);
  } else if (!spm_quad_dataset_ids(&c->q, &wg, 1, 0, 0, 0)) {
    return cerr(c, "out of memory");
  }
  spc_rel *r = spc_rel_ids(&k, spc_compile(&k, op->algebra, 0), 0);
  int ok = 0;
  if (!r) {
    pgc_spc_err(c, &k);
    goto out;
  }
  buf b = {0};
  bput(&b, "drop table if exists sp_sol; create temp table sp_sol on commit drop as select row_number() over () as _rn");
  for (int i = 0; i < r->nv; i++) bprintf(&b, ", z.v%d", r->v[i]);
  bprintf(&b, " from (%s) z", r->sql);
  if (!dbx(c, pbuf(c, &b))) goto out;
  sp_node gn = {0};
  if (op->with) gn.type = SP_N_IRI, gn.s = op->with, gn.sn = (int)strlen(op->with);
  ok = (!op->del || apply_tpl(c, v, &k, op->del, op->with ? &gn : 0, r, "sp_sol", 0, opn)) &&
       (!op->ins || apply_tpl(c, v, &k, op->ins, op->with ? &gn : 0, r, "sp_sol", 1, opn));
out:
  spc_rel_free(r);
  spc_clear(&k);
  c->q.ds_set = 0;
  return ok;
}

static int op_data(pgc *c, long long v, const sp_op *op, int opn) {
  int ins = op->kind == SP_U_INSERT_DATA;
  const sp_node *q = ins ? op->ins : op->del;
  if (!q) return 1;
  spc k;
  pgc_spc(c, &k);
  int ok = apply_tpl(c, v, &k, q, 0, 0, 0, ins, opn);
  spc_clear(&k);
  return ok;
}

static int op_load(pgc *c, long long v, const sp_op *op) {
  char *path = uri_path(c, op->iri);
  if (!path) return cerr(c, "unsupported: LOAD of <%s>; only file: IRIs load", op->iri);
  long long g = 0;
  if (op->target.kind == SP_G_IRI) {
    g = term_lookup(c, 1, op->target.iri, "", "", 1);
    if (g < 0) return 0;
  }
  return rdf_load(c, path, op->iri, g, v, 0);
}

static int op_transfer(pgc *c, long long v, const sp_op *op) {
  long long s = gref_id(c, &op->source, 0), d = gref_id(c, &op->target, 1);
  if (s == -2 || d < 0) return 0;
  if (op->source.kind == SP_G_IRI) {
    int ex;
    if (!graph_exists(c, s, &ex)) return 0;
    if (!ex) {
      if (op->silent) return 1;
      return cerr(c, "graph <%s> does not exist", op->source.iri);
    }
  }
  if (s == d) return 1;
  if (op->kind != SP_U_ADD && !dbx(c, retire_sql(c, v, pfmt(c, "q.g = %lld", d)))) return 0;
  if (d != 0 && !dbx(c, pfmt(c, "insert into graph (id, added_in) values (%lld, %lld) on conflict (id) do update set retired_in = " VMAX
                                ", added_in = excluded.added_in where graph.retired_in <> " VMAX, d, v)))
    return 0;
  if (!dbx(c, add_src_sql(c, v, pfmt(c, "select %lld::bigint as g, s, p, o from quad_head where g = %lld", d, s), 0))) return 0;
  if (op->kind == SP_U_MOVE) {
    if (!dbx(c, retire_sql(c, v, pfmt(c, "q.g = %lld", s)))) return 0;
    if (s != 0 && !dbx(c, pfmt(c, "update graph set retired_in = %lld where id = %lld and retired_in = " VMAX, v, s))) return 0;
  }
  return 1;
}

static int op_graph(pgc *c, long long v, const sp_op *op) {
  const sp_graphref *g = &op->target;
  if (op->kind == SP_U_CREATE) {
    long long id = gref_id(c, g, 1);
    if (id < 0) return 0;
    int ex;
    if (!graph_exists(c, id, &ex)) return 0;
    if (ex) return op->silent ? 1 : cerr(c, "graph <%s> already exists", g->iri);
    return dbx(c, pfmt(c, "insert into graph (id, added_in) values (%lld, %lld) on conflict (id) do update set retired_in = " VMAX
                          ", added_in = excluded.added_in",
                       id, v));
  }
  if (g->kind == SP_G_IRI) {
    long long id = gref_id(c, g, 0);
    if (id == -2) return 0;
    int ex;
    if (!graph_exists(c, id, &ex)) return 0;
    if (!ex) return op->silent ? 1 : cerr(c, "graph <%s> does not exist", g->iri);
  }
  return clear_graphs(c, v, g, op->kind == SP_U_DROP);
}

int run_update(pgc *c, const sp_request *req, long long *version) {
  long long v = begin_version(c, "sparqlUpdate", 0);
  if (v < 0) return 0;
  for (int i = 0; i < req->nops; i++) {
    const sp_op *op = &req->ops[i];
    if (op->base) c->base = (char *)op->base;
    if (!dbx(c, "savepoint sp_op")) return 0;
    int ok;
    switch (op->kind) {
    case SP_U_INSERT_DATA:
    case SP_U_DELETE_DATA: ok = op_data(c, v, op, i); break;
    case SP_U_DELETE_WHERE:
    case SP_U_MODIFY: ok = op_modify(c, v, op, i); break;
    case SP_U_LOAD: ok = op_load(c, v, op); break;
    case SP_U_CLEAR:
    case SP_U_DROP:
    case SP_U_CREATE: ok = op_graph(c, v, op); break;
    case SP_U_ADD:
    case SP_U_MOVE:
    case SP_U_COPY: ok = op_transfer(c, v, op); break;
    default: ok = cerr(c, "unsupported: update operation %d", op->kind);
    }
    if (!ok && op->silent) {
      c->err[0] = 0;
      if (!dbx(c, "rollback to savepoint sp_op")) return 0;
      continue;
    }
    if (!ok) return 0;
    if (!dbx(c, "release savepoint sp_op")) return 0;
  }
  if (!finish_version(c, v)) return 0;
  if (version) *version = v;
  return 1;
}
