#include "update.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "query.h"

static int px(quadra_conn *c, const char *sql, quadra_err *e) { return quadra_exec_cmd(c->pg, sql, 0, 0, 0, e); }

static int map_default(quadra_conn *c, quadra_arena *a, const char *pair, long long v, quadra_err *e) {
  const char *eq = strrchr(pair, '=');
  if (!eq) return quadra_fail(e, 400, "graph_map needs PREFIX=GRAPH");
  char *pfx = quadra_strndup(a, pair, (size_t)(eq - pair));
  long long g = spg_iri_id(c->g, eq + 1, 1);
  if (g < 0) return quadra_conn_fail(c, e);
  quadra_buf b = {0};
  quadra_buf_printf(&b, "with m as (select q.id from quad_head q join term t on t.id = q.s where q.g = 0 and q.added_in = %lld and left(t.lex, %d) = ", v,
                    (int)strlen(pfx));
  quadra_buf_sqlstr(&b, pfx);
  quadra_buf_printf(&b,
                    "), dup as (select q.id from quad_head q join m on m.id = q.id where exists (select 1 from quad_head x where x.g = %lld "
                    "and x.s = q.s and x.p = q.p and x.o = q.o)), "
                    "de as (delete from edit e using dup where e.quad = dup.id and e.version = %lld), "
                    "dq as (delete from quad_head q using dup where q.id = dup.id), "
                    "ue as (update edit e set g = %lld from m where e.quad = m.id and e.version = %lld and e.g = 0 and not exists (select 1 from dup where dup.id = m.id)) "
                    "update quad_head q set g = %lld from m where q.id = m.id and not exists (select 1 from dup where dup.id = m.id)",
                    g, v, g, v, g);
  int r = px(c, b.p, e);
  quadra_buf_free(&b);
  if (r) return -1;
  return px(c, quadra_printf(a, "insert into graph (id, added_in) select %lld, %lld where exists (select 1 from quad_head where g = %lld) "
                                "on conflict (id) do update set retired_in = " QUADRA_VMAX " where graph.retired_in <> " QUADRA_VMAX, g, v, g), e);
}

static qj *rows_json(quadra_arena *a, PGresult *r) {
  qj *rows = qj_arr(a);
  for (int y = 0; y < PQntuples(r); y++) {
    qj *row = qj_arr(a);
    for (int x = 0; x < PQnfields(r); x++) qj_push(row, PQgetisnull(r, y, x) ? qj_null(a) : qj_str(a, PQgetvalue(r, y, x)));
    qj_push(rows, row);
  }
  return rows;
}

static qj *err_obj(quadra_arena *a, const char *m) {
  qj *o = qj_obj(a);
  qj_set(o, "error", qj_str(a, m));
  return o;
}

qj *quadra_update(quadra_conn *c, const char *text, const quadra_update_opts *o, quadra_arena *a, quadra_err *e) {
  spg_reset(c->g);
  sp_options so = {0};
  so.base = o->base && *o->base ? (char *)o->base : 0;
  so.accept = SP_ACCEPT_UPDATE;
  sp_request *u = 0;
  sp_error pe;
  memset(&pe, 0, sizeof pe);
  int rc = sp_parse(text, (int)strlen(text), &so, &u, &pe);
  if (rc != SP_OK) {
    quadra_fail(e, 400, "%s", rc == SP_NOMEM ? "out of memory" : pe.msg);
    e->extra = qj_obj(a);
    qj_set(e->extra, "line", qj_int(a, pe.line));
    qj_set(e->extra, "col", qj_int(a, pe.col));
    return 0;
  }
  for (int i = 0; i < u->nops; i++) {
    if (u->ops[i].kind != SP_U_LOAD) continue;
    int ok = 0;
    for (int j = 0; j < o->nallow; j++)
      if (!strncmp(u->ops[i].iri, o->allow_load[j], strlen(o->allow_load[j]))) ok = 1;
    if (!ok) {
      quadra_fail(e, 400, "LOAD <%s> is not on the LOAD allowlist", u->ops[i].iri);
      sp_request_free(u);
      return 0;
    }
  }
  qj *out = 0;
  long long v = -1;
  spg_opts uo;
  spg_opts_init(&uo);
  uo.fixed_order = 1;
  uo.base = so.base;
  if (px(c, "begin", e)) goto bad;
  if (!spg_update(c->g, u, &uo, &v)) {
    quadra_conn_fail(c, e);
    goto bad;
  }
  qj *mv = quadra_exec(a, c->pg, "select max(id) as v from version", 0, 0, e);
  if (!mv) goto bad;
  v = qj_gi(qj_at(mv, 0), "v", 0);
  if (o->graph_map && *o->graph_map) {
    char *gm = quadra_strdup(a, o->graph_map), *save = 0;
    for (char *t = strtok_r(gm, " ", &save); t; t = strtok_r(0, " ", &save))
      if (map_default(c, a, t, v, e)) goto bad;
    if (px(c, quadra_printf(a, "select sp_closure_refresh(x.g, x.p, %lld) from (select distinct e.g, e.p from edit e join closure_pred cp "
                               "on cp.p = e.p where e.version = %lld) x", v, v), e))
      goto bad;
  }
  if (o->action) {
    const char *vals[3] = {o->action, o->params ? o->params : "", quadra_printf(a, "%lld", v)};
    if (quadra_exec_cmd(c->pg, "update changeset set action = $1, params = $2 where id = $3::bigint", 3, vals, 0, e)) goto bad;
  }
  if (px(c, quadra_printf(a, "drop table if exists sp_net; create temp table sp_net on commit drop as "
                             "with n as (select g, s, p, o, min(op) as op from edit where version = %lld group by g, s, p, o having count(distinct op) = 1) "
                             "select n.op, case when n.g = 0 then '' else sp_ntid(n.g) end as g, sp_ntid(n.s) as s, sp_ntid(n.p) as p, sp_ntid(n.o) as o from n", v), e))
    goto bad;
  PGresult *r = PQexec(c->pg, "select (select encode(sha256(convert_to(coalesce(string_agg(case op when 1 then '+' else '-' end || ' ' || s || ' ' "
                              "|| p || ' ' || o || ' ' || g, E'\\n' order by g, s, p, o, op), ''), 'UTF8')), 'hex') from sp_net), "
                              "(select count(*) from sp_net where op = 1), (select count(*) from sp_net where op = 2)");
  if (PQresultStatus(r) != PGRES_TUPLES_OK) {
    quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
    PQclear(r);
    goto bad;
  }
  char *hash = quadra_strdup(a, PQgetvalue(r, 0, 0));
  long long adds = atoll(PQgetvalue(r, 0, 1)), rets = atoll(PQgetvalue(r, 0, 2));
  PQclear(r);
  r = PQexec(c->pg, "select case when op = 1 then '+' else '-' end, g, s, p, o from sp_net order by g, s, p, o, op");
  if (PQresultStatus(r) != PGRES_TUPLES_OK) {
    quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
    PQclear(r);
    goto bad;
  }
  qj *edits = rows_json(a, r);
  PQclear(r);
  int mismatch = o->apply && o->expect && *o->expect && strcmp(o->expect, hash);
  qj *checks = qj_arr(a);
  for (int i = 0; i < o->nchecks; i++) {
    if (px(c, "savepoint chk", e)) goto bad;
    quadra_query_opts qo;
    quadra_query_opts_init(&qo);
    qo.base = o->base;
    qo.union_default = o->union_default;
    qo.no_txn = 1;
    quadra_err ce = {0};
    qj *res = quadra_query_json(c, o->checks[i], strlen(o->checks[i]), &qo, a, &ce);
    if (res) {
      qj_push(checks, res);
      if (px(c, "release savepoint chk", e)) goto bad;
    } else {
      qj_push(checks, err_obj(a, ce.msg[0] ? ce.msg : "check failed"));
      if (px(c, "rollback to savepoint chk", e)) goto bad;
    }
  }
  qj *hook = 0;
  if (o->hook) {
    if (px(c, "savepoint chk", e)) goto bad;
    quadra_err he = {0};
    if (o->hook(o->hook_ctx, c->pg, a, &hook, &he)) {
      hook = err_obj(a, he.msg);
      if (px(c, "rollback to savepoint chk", e)) goto bad;
    } else if (px(c, "release savepoint chk", e)) goto bad;
  }
  int ok = o->apply && !mismatch;
  if (px(c, ok ? "commit" : "rollback", e)) goto bad;
  out = qj_obj(a);
  qj_set(out, "version", qj_int(a, v));
  qj_set(out, "hash", qj_str(a, hash));
  qj_set(out, "adds", qj_int(a, adds));
  qj_set(out, "retires", qj_int(a, rets));
  qj_set(out, "edits", edits);
  qj_set(out, "checks", checks);
  qj_set(out, "applied", qj_bool(a, ok));
  if (hook) qj_set(out, "hook", hook);
  qj_set(out, "_rc", qj_int(a, mismatch ? 3 : 0));
  sp_request_free(u);
  return out;
bad:
  if (PQtransactionStatus(c->pg) != PQTRANS_IDLE) PQclear(PQexec(c->pg, "rollback"));
  spg_reset(c->g);
  sp_request_free(u);
  return 0;
}
