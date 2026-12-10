#include "ix.h"
#include "endpoint.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#define IX_BUILD_SQL { \
  "drop table if exists ix_bk, ix_bq, ix_bl, ix_bd, ix_bt, ix_bm, ix_bu, ix_bc, ix_bkk, ix_bv, ix_bol, ix_bf, ix_b;\n", \
  "create temp table ix_bk on commit drop as select k.g, k.term, t.lex as iri, min(q.added_in) as since " \
  "from ({KEYS}) k join term t on t.id = k.term and t.kind = 1 join quad_head q on q.s = k.term{GJ} group by k.g, k.term, t.lex;\n", \
  "analyze ix_bk;\n", \
  "create temp table ix_bq on commit drop as select k.g, k.term, q.p, q.g as qg, o.lex, o.lang from ix_bk k join quad_head q on q.s = k.term{GJ} " \
  "join term o on o.id = q.o where q.p = any({LP}) or q.p = any({DP}) or q.p in ({TY}, {ST}, {DE}, {RB});\n", \
  "analyze ix_bq;\n", \
  "create temp table ix_bl on commit drop as select distinct on (b.g, b.term) b.g, b.term, b.lex from ix_bq b left join graph_meta gm on gm.gid = b.qg " \
  "where b.p = any({LP}) order by b.g, b.term, array_position({LP}, b.p), gm.valid_to is not null, gm.valid_to desc, gm.valid_from desc nulls last, b.lang <> 'en', b.lex;\n", \
  "create temp table ix_bd on commit drop as select distinct on (b.g, b.term) b.g, b.term, b.lex from ix_bq b left join graph_meta gm on gm.gid = b.qg " \
  "where b.p = any({DP}) order by b.g, b.term, array_position({DP}, b.p), gm.valid_to is not null, gm.valid_to desc, gm.valid_from desc nulls last, b.lex;\n", \
  "create temp table ix_bt on commit drop as select g, term, array_agg(lex order by lex like 'http://www.w3.org/%', lex) as types " \
  "from (select distinct g, term, lex from ix_bq where p = {TY}) z group by g, term;\n", \
  "create temp table ix_bm on commit drop as select g, term, min(lex) filter (where p = {ST}) as status, " \
  "coalesce(bool_or(lex = 'true') filter (where p = {DE}), false) as dep, min(lex) filter (where p = {RB}) as rby from ix_bq where p in ({ST}, {DE}, {RB}) group by g, term;\n", \
  "create temp table ix_bu on commit drop as select k.g, k.term, k.iri from ix_bk k left join ix_bl l on l.g = k.g and l.term = k.term where coalesce(l.lex, '') = '';\n", \
  "analyze ix_bu;\n", \
  "create temp table ix_bc on commit drop as select distinct on (k.g, k.term) k.g, k.term, ct.id as cid, ct.lex from ix_bu k join quad_head q on q.s = k.term{GJ} " \
  "join term ct on ct.id = q.o where q.p = {TY} and ct.kind = 1 and not starts_with(ct.lex, 'http://www.w3.org/') order by k.g, k.term, ct.lex;\n", \
  "create temp table ix_bkk on commit drop as select distinct on (k.g, k.term) k.g, k.term, o.id as kid, o.lex from ix_bu k join quad_head q on q.s = k.term{GJ} " \
  "join term o on o.id = q.o join term pt on pt.id = q.p where o.kind = 1 and q.p <> {TY} and pt.lex ~* '(kind|type|category|status|severity|role|state)$' " \
  "order by k.g, k.term, pt.lex, o.lex;\n", \
  "create temp table ix_bv on commit drop as select distinct on (k.g, k.term) k.g, k.term, o.lex from ix_bu k join quad_head q on q.s = k.term{GJ} " \
  "join term o on o.id = q.o join term pt on pt.id = q.p where o.kind = 3 and q.p <> all({LP}) and q.p <> all({DP}) and length(o.lex) between 1 and 80 " \
  "and strpos(o.lex, chr(10)) = 0 order by k.g, k.term, pt.lex !~* '(name|title|value|code|key|id|number|summary)$', pt.lex, o.lex;\n", \
  "create temp table ix_bol on commit drop as select distinct on (lq.s) lq.s as id, l.lex from quad_head lq join term l on l.id = lq.o " \
  "where lq.s in (select cid from ix_bc union select kid from ix_bkk) and lq.p = any({LP}) order by lq.s, array_position({LP}, lq.p), l.lang <> 'en', l.lex;\n", \
  "create temp table ix_bf on commit drop as select g, term, nullif(concat_ws(' · ', fc, coalesce(fk || ': ' || fv, fk, fv, " \
  "case when fc is not null then substring(iri from '[#/:]([^#/:]+)$') end)), '') as fl " \
  "from (select k.g, k.term, k.iri, coalesce(cl.lex, substring(c.lex from '[#/:]([^#/:]+)$'), c.lex) as fc, " \
  "coalesce(kl.lex, substring(kk.lex from '[#/:]([^#/:]+)$'), kk.lex) as fk, v.lex as fv from ix_bu k " \
  "left join ix_bc c on c.g = k.g and c.term = k.term left join ix_bol cl on cl.id = c.cid " \
  "left join ix_bkk kk on kk.g = k.g and kk.term = k.term left join ix_bol kl on kl.id = kk.kid " \
  "left join ix_bv v on v.g = k.g and v.term = k.term) z;\n", \
  "create temp table ix_b on commit drop as select y.*, " \
  "setweight(to_tsvector('simple', y.label || ' ' || regexp_replace(y.label, '[_./:-]', ' ', 'g')), 'A') " \
  "|| setweight(to_tsvector('simple', coalesce(y.qname, '') || ' ' || regexp_replace(y.iri, '[_./:#-]', ' ', 'g')), 'B') " \
  "|| setweight(to_tsvector('simple', y.definition), 'C') as search " \
  "from (select k.g, k.term, k.iri, pf.qn as qname, " \
  "coalesce(nullif(l.lex, ''), f.fl, substring(k.iri from '[#/:]([^#/:]+)$'), k.iri) as label, coalesce(d.lex, '') as definition, " \
  "coalesce(ty.types, '{}') as types, coalesce(ns.prefix, '') as prefix, coalesce(ns.gkey, '') as graph, " \
  "case when m.dep then 'deprecated' else coalesce(nullif(m.status, ''), ns.status, 'draft') end as status, " \
  "coalesce(ns.owner, '') as owner, coalesce(ns.marking, '') as marking, m.rby as replaced_by, k.since, l.term is not null as lp " \
  "from ix_bk k left join ix_bl l on l.g = k.g and l.term = k.term left join ix_bd d on d.g = k.g and d.term = k.term " \
  "left join ix_bt ty on ty.g = k.g and ty.term = k.term left join ix_bm m on m.g = k.g and m.term = k.term left join ix_bf f on f.g = k.g and f.term = k.term " \
  "left join lateral (select * from ix_ns n where starts_with(k.iri, n.base) order by length(n.base) desc limit 1) ns on true " \
  "left join lateral (select n.name || ':' || substr(k.iri, length(n.base) + 1) as qn from ix_pfx n " \
  "where starts_with(k.iri, n.base) and length(k.iri) > length(n.base) " \
  "and substr(k.iri, length(n.base) + 1) ~ '^[A-Za-z0-9_][A-Za-z0-9_.:/-]*$' and right(k.iri, 1) <> '.' " \
  "order by length(n.base) desc limit 1) pf on true) y" }

const char *quadra_qsrc(quadra_ctx *x, long long v) {
  if (v < 0) return "(select id, g, s, p, o, added_in from quad_head)";
  return quadra_printf(A_, "(select id, g, s, p, o, added_in from quad_head where added_in <= %lld union all "
                           "select id, g, s, p, o, added_in from quad_hist where added_in <= %lld and retired_in > %lld)", v, v, v);
}

static const char *ids_lit(quadra_ctx *x, const qj *ids) { return quadra_printf(A_, "'%s'::bigint[]", quadra_pg_int_array(A_, ids)); }

#define IX_COLS "term, iri, qname, label, definition, types, prefix, graph, status, owner, marking, replaced_by, since, search"
#define IX_B_HEAD "create temp table ix_b on commit drop as "

static long long build(quadra_ctx *x, const char *keys, const char *gj, const char *into) {
  quadra_config *c = x->app->cfg;
  const char *sub[][2] = {{"{KEYS}", keys},
                          {"{GJ}", gj},
                          {"{LP}", ids_lit(x, quadra_tids_of(x, c->label_preds))},
                          {"{DP}", ids_lit(x, quadra_tids_of(x, c->def_preds))},
                          {"{TY}", quadra_printf(A_, "%lld", quadra_tid(x, Q_RDF_TYPE))},
                          {"{ST}", quadra_printf(A_, "%lld", quadra_tid(x, Q_STATUS))},
                          {"{DE}", quadra_printf(A_, "%lld", quadra_tid(x, Q_DEPRECATED))},
                          {"{RB}", quadra_printf(A_, "%lld", quadra_tid(x, Q_REPLACED_BY))}};
  static const char *const st[] = IX_BUILD_SQL;
  size_t ns = sizeof st / sizeof *st;
  long long n = 0;
  for (size_t j = 0; j < ns; j++) {
    char *s = (char *)st[j];
    for (size_t i = 0; i < sizeof sub / sizeof *sub; i++) s = quadra_replace(A_, s, sub[i][0], sub[i][1]);
    if (j == ns - 1 && into) s = quadra_printf(A_, "insert into %s (" IX_COLS ") select " IX_COLS " from (%s) w", into, s + strlen(IX_B_HEAD));
    n = X0(x, s);
  }
  return n;
}

static long long build_ix(quadra_ctx *x, const char *t) { return build(x, "select 0::bigint as g, term from ix_todo", "", t); }

static void ix_rows(quadra_ctx *x, qj **ns, qj **pf) {
  quadra_config *c = x->app->cfg;
  *ns = qj_arr(A_);
  qj *n;
  QJ_EACH(i, n, c->namespaces) {
    const char *gk = quadra_cfg_graph_key_for(c, A_, qj_gs(n, "iri"));
    qj *g = gk ? quadra_cfg_graph_info(c, A_, gk) : 0;
    qj *r = qj_arr(A_);
    qj_push(r, qj_get(n, "iri"));
    qj_push(r, qj_get(n, "prefix"));
    qj_push(r, qj_str(A_, gk ? gk : ""));
    qj_push(r, qj_str(A_, qj_gs(g, "steward") ? qj_gs(g, "steward") : ""));
    qj_push(r, qj_str(A_, qj_gs(g, "marking") ? qj_gs(g, "marking") : ""));
    qj_push(r, qj_str(A_, quadra_cfg_default_status(c, g)));
    qj_push(*ns, r);
  }
  quadra_reg *rg = quadra_cfg_reg(c);
  qj *by = qj_obj(A_);
  for (int i = 0; i < rg->prefixes.n; i++) qj_set(by, rg->prefixes.v[i].iri, qj_str(A_, rg->prefixes.v[i].name));
  *pf = qj_arr(A_);
  for (int i = 0; i < by->n; i++) {
    qj *r = qj_arr(A_);
    qj_push(r, qj_str(A_, by->k[i]));
    qj_push(r, by->v[i]);
    qj_push(*pf, r);
  }
  for (int i = 1; i < (*pf)->n; i++) {
    qj *t = (*pf)->v[i];
    int j = i - 1;
    while (j >= 0 && strcmp(qj_s(qj_at((*pf)->v[j], 0)), qj_s(qj_at(t, 0))) > 0) {
      (*pf)->v[j + 1] = (*pf)->v[j];
      j--;
    }
    (*pf)->v[j + 1] = t;
  }
}

static const char *ix_hash(quadra_ctx *x) {
  qj *ns, *pf;
  ix_rows(x, &ns, &pf);
  qj *all = qj_arr(A_);
  qj_push(all, ns);
  qj_push(all, pf);
  qj_push(all, x->app->cfg->label_preds);
  qj_push(all, x->app->cfg->def_preds);
  qj_push(all, qj_str(A_, "label2"));
  qj_push(all, qj_str(A_, "current"));
  qj_push(all, qj_str(A_, "ver3"));
  char *t = qj_text(A_, all);
  char h[65];
  quadra_sha256_hex(t, strlen(t), h);
  return quadra_strdup(A_, h);
}

static void todo(quadra_ctx *x, const char *sql) {
  X0(x, "drop table if exists ix_todo");
  X0(x, "create temp table ix_todo (term bigint primary key) on commit drop");
  X0(x, quadra_printf(A_, "insert into ix_todo %s on conflict do nothing", sql));
}

static void build_ver(quadra_ctx *x, const char *sfx) {
  X0(x, quadra_printf(A_, "delete from ix_ver%s v using ix_todo d where v.term = d.term", sfx));
  X0(x, "drop table if exists ix_vtodo");
  X0(x, "create temp table ix_vtodo on commit drop as select distinct q.s as term, q.g from ix_todo d join quad_head q on q.s = d.term "
        "where exists (select 1 from quad_head z join graph_meta m on m.gid = z.g where z.s = d.term "
        "and (m.valid_from is not null or m.valid_to is not null or cardinality(m.keys) > 0))");
  X0(x, quadra_printf(A_, "delete from ix_vtxt%s v using ix_todo d where v.term = d.term", sfx));
  build(x, "select g, term from ix_vtodo", " and q.g = k.g", 0);
  X0(x, "drop table if exists ix_bx");
  X0(x, quadra_printf(A_, "create temp table ix_bx on commit drop as select r.g, r.term, case when i.definition is not distinct from r.definition and i.search is not distinct from r.search then 0::bigint "
                          "else min(r.g) over (partition by r.term, r.definition, r.search) end as tg from ix_b r left join ix%s i on i.term = r.term", sfx));
  X0(x, quadra_printf(A_, "insert into ix_ver%s (g, term, label, types, lp, typed, hasdef, vf, vt, keys, tg) "
                          "select r.g, r.term, r.label, r.types, r.lp, cardinality(r.types) > 0, r.definition <> '', "
                          "m.valid_from, m.valid_to, coalesce(m.keys, '{}'), x.tg from ix_b r join ix_bx x on x.g = r.g and x.term = r.term "
                          "left join graph_meta m on m.gid = r.g", sfx));
  X0(x, quadra_printf(A_, "insert into ix_vtxt%s (g, term, definition, search) select r.g, r.term, r.definition, r.search from ix_b r "
                          "join ix_bx x on x.g = r.g and x.term = r.term where x.tg = r.g", sfx));
  X0(x, quadra_printf(A_, "delete from ix_dated%s v using ix_todo d where v.term = d.term", sfx));
  X0(x, quadra_printf(A_, "insert into ix_dated%s (term, dated, typed) select d.term, v.term is not null, coalesce(v.typed, false) from ix_todo d "
                          "left join (select v.term, bool_or(v.typed) as typed from ix_ver%s v join (select distinct term from ix_vtodo) t on t.term = v.term group by v.term) v "
                          "on v.term = d.term", sfx, sfx));
}

static void reindex_todo(quadra_ctx *x) {
  X0(x, quadra_replace(A_, "insert into ix_todo select distinct q.s from ix_todo d join quad_head q on q.o = d.term "
                           "where not exists (select 1 from quad_head l where l.s = q.s and l.p = any({LP})) on conflict do nothing",
                       "{LP}", ids_lit(x, quadra_tids_of(x, x->app->cfg->label_preds))));
  X0(x, "delete from ix using ix_todo d where ix.term = d.term");
  build_ix(x, "ix");
  build_ver(x, "");
}

static const char *const IX_TABLES[] = {"ix", "ix_ver", "ix_vtxt", "ix_dated"};
#define IX_NT (sizeof IX_TABLES / sizeof *IX_TABLES)

static void fresh_tables(quadra_ctx *x) {
  for (size_t i = 0; i < IX_NT; i++) {
    const char *t = IX_TABLES[i];
    X0(x, quadra_printf(A_, "drop table if exists %s__n; create table %s__n (like %s including all excluding indexes)", t, t, t));
    qj *gs = Q(x, "select format('grant %s on %I.%I to %I', string_agg(privilege_type, ', '), current_schema(), $1::text || '__n', grantee) as sql "
                  "from information_schema.role_table_grants where table_schema = current_schema() and table_name = $1::text "
                  "and grantee <> current_user group by grantee", t);
    qj *r;
    QJ_EACH(k, r, gs) X0(x, qj_gs(r, "sql"));
  }
}

static void fresh_indexes(quadra_ctx *x) {
  for (size_t i = 0; i < IX_NT; i++) {
    const char *t = IX_TABLES[i];
    qj *rows = Q(x, "select i.relname as name, coalesce(c.contype::text, '') as con, "
                    "regexp_replace(pg_get_indexdef(x.indexrelid), '^(CREATE (UNIQUE )?INDEX )(\\S+) ON (ONLY )?\\S+ ', "
                    "'\\1\\3__n ON ' || format('%I.%I', current_schema(), $1::text || '__n') || ' ') as def "
                    "from pg_index x join pg_class i on i.oid = x.indexrelid "
                    "left join pg_constraint c on c.conindid = x.indexrelid and c.conrelid = x.indrelid "
                    "where x.indrelid = to_regclass(format('%I.%I', current_schema(), $1::text)) order by i.relname", t);
    qj *r;
    QJ_EACH(k, r, rows) {
      X0(x, qj_gs(r, "def"));
      const char *con = qj_gs(r, "con");
      if (*con == 'p' || *con == 'u')
        X0(x, quadra_printf(A_, "alter table %s__n add constraint %s__n %s using index %s__n", t, qj_gs(r, "name"), *con == 'p' ? "primary key" : "unique", qj_gs(r, "name")));
    }
    X0(x, quadra_printf(A_, "analyze %s__n", t));
  }
}

static void swap_tables(quadra_ctx *x) {
  quadra_conn *c = quadra_wr(x);
  quadra_err e = {0};
  const char *lk = "lock table ix, ix_ver, ix_vtxt, ix_dated in access exclusive mode";
  int got = 0;
  for (int i = 0; i < 50 && !got; i++) {
    X0(x, "savepoint ix_swap; set local lock_timeout = '200ms'");
    got = !quadra_exec_cmd(c->pg, lk, 0, 0, 0, &e);
    if (!got) {
      X0(x, "rollback to savepoint ix_swap");
      X0(x, "select pg_sleep(0.1)");
    } else X0(x, "release savepoint ix_swap");
  }
  X0(x, "set local lock_timeout = 0");
  if (!got) X0(x, lk);
  for (size_t i = 0; i < IX_NT; i++) {
    const char *t = IX_TABLES[i];
    qj *ixs = Q(x, "select i.relname as name from pg_index x join pg_class i on i.oid = x.indexrelid "
                   "where x.indrelid = to_regclass(format('%I.%I', current_schema(), $1::text || '__n'))", t);
    X0(x, quadra_printf(A_, "drop table %s; alter table %s__n rename to %s", t, t, t));
    qj *r;
    QJ_EACH(k, r, ixs) {
      const char *n = qj_gs(r, "name");
      size_t l = strlen(n);
      if (l > 3 && !strcmp(n + l - 3, "__n")) X0(x, quadra_printf(A_, "alter index %s rename to %.*s", n, (int)(l - 3), n));
    }
  }
}

#define IX_LOCK "hashtext(current_schema() || ':ix')"

static long long rebuild_txn(quadra_ctx *x) {
  long long head = quadra_head(x);
  qj *ns, *pf;
  ix_rows(x, &ns, &pf);
  X0(x, "delete from ix_ns");
  X0(x, "delete from ix_pfx");
  X(x, "insert into ix_ns (base, prefix, gkey, owner, marking, status) select x->>0, x->>1, x->>2, x->>3, x->>4, x->>5 from jsonb_array_elements($1::jsonb) x "
       "on conflict (base) do nothing", qj_text(A_, ns));
  X(x, "insert into ix_pfx (base, name) select x->>0, x->>1 from jsonb_array_elements($1::jsonb) x on conflict (base) do nothing", qj_text(A_, pf));
  X0(x, "set local work_mem = '64MB'; set local maintenance_work_mem = '256MB'");
  fresh_tables(x);
  todo(x, "select distinct s from quad_head");
  long long n = build_ix(x, "ix__n");
  build_ver(x, "__n");
  fresh_indexes(x);
  X(x, "insert into ix_state (id, version, config) values (1, $1, $2) on conflict (id) do update set version = excluded.version, config = excluded.config",
    quadra_i(x, head), ix_hash(x));
  return n;
}

static const char *stale(quadra_ctx *x) {
  qj *st = Q10(x, "select version, config from ix_state where id = 1");
  if (!st) return "new";
  if (strcmp(qj_gs(st, "config") ? qj_gs(st, "config") : "", ix_hash(x))) return "config";
  return 0;
}

static void incremental(quadra_ctx *x) {
  qj *st = Q10(x, "select version from ix_state where id = 1");
  long long head = quadra_head(x), v = qj_gi(st, "version", 0);
  if (head <= v) return;
  todo(x, quadra_printf(A_, "select distinct s from edit_all where version > %lld and version <= %lld", v, head));
  reindex_todo(x);
  X(x, "update ix_state set version = $1 where id = 1", quadra_i(x, head));
}

static void hold_point(quadra_app *app);

static long long full_rebuild(quadra_ctx *x, const char *why, int hold) {
  double t0 = quadra_now_ms();
  long long n = rebuild_txn(x);
  double t1 = quadra_now_ms();
  if (hold) hold_point(x->app);
  double t2 = quadra_now_ms();
  swap_tables(x);
  double t3 = quadra_now_ms();
  quadra_log(QUADRA_INFO, "ix rebuild %s %lld terms %.0fms, swap %.0fms", why, n, (t1 - t0) + (t3 - t2), t3 - t2);
  return n;
}

void quadra_ix_catch_up_txn(quadra_ctx *x) {
  X0(x, "select pg_advisory_xact_lock(" IX_LOCK ")");
  const char *why = stale(x);
  if (why) full_rebuild(x, why, 0);
  else incremental(x);
}

static void ix_bump(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  app->ix.gen++;
  pthread_mutex_unlock(&app->mu);
}

static long long ix_gen(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  long long g = app->ix.gen;
  pthread_mutex_unlock(&app->mu);
  return g;
}

static void ix_signal(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  app->ix.dirty = 1;
  pthread_cond_broadcast(&app->cv);
  pthread_mutex_unlock(&app->mu);
}

void quadra_ix_catch_up(quadra_ctx *x) {
  quadra_app *app = x->app;
  if (!app->ix.bg) {
    quadra_begin(x);
    quadra_ix_catch_up_txn(x);
    quadra_commit(x);
    ix_bump(app);
    return;
  }
  if (!app->ix.running) {
    ix_signal(app);
    return;
  }
  quadra_begin(x);
  if (!Q10(x, "select 1 as ok where pg_try_advisory_xact_lock(" IX_LOCK ")")) {
    if (quadra_ix_rebuilding(app)) {
      quadra_rollback(x);
      ix_signal(app);
      return;
    }
    X0(x, "select pg_advisory_xact_lock(" IX_LOCK ")");
  }
  if (stale(x)) {
    quadra_rollback(x);
    ix_signal(app);
    return;
  }
  incremental(x);
  quadra_commit(x);
  ix_bump(app);
}

void quadra_ix_rebuild(quadra_ctx *x) {
  quadra_begin(x);
  X0(x, "select pg_advisory_xact_lock(" IX_LOCK ")");
  full_rebuild(x, "requested", 0);
  quadra_commit(x);
  ix_bump(x->app);
}

static void set_state(quadra_app *app, int full, const char *why) {
  long long now = quadra_now_us(app);
  pthread_mutex_lock(&app->mu);
  if (full && !app->ix.full) {
    app->ix.full = 1;
    app->ix.failed = 0;
    app->ix.started_us = now;
    snprintf(app->ix.reason, sizeof app->ix.reason, "%s", why ? why : "");
  } else if (!full && app->ix.full) {
    app->ix.full = 0;
    app->ix.finished_us = now;
  }
  app->ev_seq++;
  pthread_cond_broadcast(&app->cv);
  pthread_mutex_unlock(&app->mu);
}

static void hold_point(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  if (app->ix.hold) {
    app->ix.held = 1;
    app->ev_seq++;
    pthread_cond_broadcast(&app->cv);
    while (app->ix.hold && !app->stopping) pthread_cond_wait(&app->cv, &app->mu);
    app->ix.held = 0;
  }
  pthread_mutex_unlock(&app->mu);
}

void quadra_ix_release(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  app->ix.hold = 0;
  pthread_cond_broadcast(&app->cv);
  pthread_mutex_unlock(&app->mu);
}

static void ix_work(quadra_ctx *x) {
  quadra_app *app = x->app;
  const char *why = stale(x);
  if (why) set_state(app, 1, why);
  quadra_begin(x);
  X0(x, "select pg_advisory_xact_lock(" IX_LOCK ")");
  why = stale(x);
  long long n = -1;
  if (why) {
    set_state(app, 1, why);
    n = full_rebuild(x, why, 1);
  } else incremental(x);
  qj *st = Q10(x, "select version from ix_state where id = 1");
  quadra_commit(x);
  ix_bump(app);
  long long v = qj_gi(st, "version", 0);
  pthread_mutex_lock(&app->mu);
  app->ix.version = v;
  if (n >= 0) app->ix.terms = n;
  pthread_mutex_unlock(&app->mu);
  if (quadra_head(x) > v) {
    ix_signal(app);
    return;
  }
  int was = quadra_ix_rebuilding(app);
  pthread_mutex_lock(&app->mu);
  app->ix.passes++;
  pthread_mutex_unlock(&app->mu);
  if (was) {
    set_state(app, 0, 0);
    quadra_head_changed(app);
  } else quadra_notify(app);
}

static void *ix_loop(void *arg) {
  quadra_app *app = arg;
  quadra_ctx x;
  quadra_ctx_init(&x, app);
  for (;;) {
    pthread_mutex_lock(&app->mu);
    while (!app->ix.dirty && !app->stopping) pthread_cond_wait(&app->cv, &app->mu);
    int stop = app->stopping;
    app->ix.dirty = 0;
    pthread_mutex_unlock(&app->mu);
    if (stop) break;
    jmp_buf jb;
    x.jb = &jb;
    if (setjmp(jb)) {
      quadra_log(QUADRA_WARN, "ix rebuild failed: %s", x.err.msg);
      pthread_mutex_lock(&app->mu);
      snprintf(app->ix.error, sizeof app->ix.error, "%.*s", (int)sizeof app->ix.error - 1, x.err.msg);
      app->ix.failed = 1;
      app->ix.full = 0;
      app->ix.passes++;
      app->ev_seq++;
      pthread_cond_broadcast(&app->cv);
      pthread_mutex_unlock(&app->mu);
    } else ix_work(&x);
    quadra_ctx_reset(&x);
  }
  quadra_ctx_free(&x);
  return 0;
}

void quadra_ix_start(quadra_app *app) {
  if (!app->ix.bg || app->ix.running) return;
  app->ix.running = 1;
  pthread_create(&app->ix.th, 0, ix_loop, app);
}

void quadra_ix_stop(quadra_app *app) {
  if (!app->ix.running) return;
  quadra_ix_release(app);
  pthread_join(app->ix.th, 0);
  app->ix.running = 0;
}

int quadra_ix_rebuilding(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  int r = app->ix.full;
  pthread_mutex_unlock(&app->mu);
  return r;
}

qj *quadra_ix_status(quadra_ctx *x) {
  quadra_app *app = x->app;
  qj *o = qj_obj(A_);
  pthread_mutex_lock(&app->mu);
  int full = app->ix.full, held = app->ix.held, failed = app->ix.failed, starting = app->ix.bg && !app->ix.passes;
  long long st = app->ix.started_us, fin = app->ix.finished_us, terms = app->ix.terms;
  char reason[32], err[256];
  memcpy(reason, app->ix.reason, sizeof reason);
  memcpy(err, app->ix.error, sizeof err);
  pthread_mutex_unlock(&app->mu);
  qj_set(o, "state", qj_str(A_, full ? "rebuilding" : failed ? "failed" : starting ? "starting" : "ready"));
  if (full) qj_set(o, "reason", qj_str(A_, reason));
  qj_set(o, "started", st ? qj_str(A_, quadra_iso_us(A_, st)) : qj_null(A_));
  qj_set(o, "finished", fin ? qj_str(A_, quadra_iso_us(A_, fin)) : qj_null(A_));
  qj_set(o, "terms", qj_int(A_, terms));
  if (failed) qj_set(o, "error", qj_str(A_, err));
  if (held) qj_set(o, "held", qj_bool(A_, 1));
  return o;
}

void quadra_ix_reset_end(quadra_ctx *x, long long to) {
  reindex_todo(x);
  X(x, "update ix_state set version = $1 where id = 1", quadra_i(x, to));
}

void quadra_ix_reindex_graphs(quadra_ctx *x, const qj *iris) {
  quadra_begin(x);
  X0(x, "select pg_advisory_xact_lock(" IX_LOCK ")");
  X0(x, "drop table if exists ix_todo");
  X0(x, "create temp table ix_todo (term bigint primary key) on commit drop");
  X(x, "insert into ix_todo select distinct q.s from quad_head q join term g on g.id = q.g where g.kind = 1 and g.lex = any($1::text[]) on conflict do nothing",
    quadra_pg_array(A_, iris));
  reindex_todo(x);
  quadra_commit(x);
  ix_bump(x->app);
}

void quadra_ix_reindex_since(quadra_ctx *x, long long to) {
  todo(x, quadra_printf(A_, "select distinct s from edit_all where version > %lld", to));
}


typedef struct {
  const char *with;
} ix_cut;

static int cut_on(quadra_ctx *x) {
  if (x->vis_bad) quadra_raise(x, x->vis_err.status ? x->vis_err.status : 400, "%s", x->vis_err.msg);
  return x->vis_asof || qj_len(x->vis_hide);
}

static const char *cut_vis(quadra_ctx *x, const char *vf, const char *vt, const char *keys) {
  quadra_buf b = {0};
  quadra_buf_put(&b, "true");
  if (x->vis_asof) {
    quadra_buf_printf(&b, " and (%s is null or %s <= ", vf, vf);
    quadra_buf_sqlstr(&b, x->vis_asof);
    quadra_buf_printf(&b, "::timestamptz) and (%s is null or %s > ", vt, vt);
    quadra_buf_sqlstr(&b, x->vis_asof);
    quadra_buf_put(&b, "::timestamptz)");
  }
  if (qj_len(x->vis_hide)) {
    qj *m;
    quadra_buf_printf(&b, " and not (%s && array[''", keys);
    QJ_EACH(i, m, x->vis_hide) {
      quadra_buf_put(&b, ", ");
      quadra_buf_sqlstr(&b, qj_s(m));
    }
    quadra_buf_put(&b, "]::text[])");
  }
  return quadra_buf_take(&b, A_);
}

#define CUT_ORD "v.vt is not null, v.vt desc, v.vf desc nulls last"
#define CUT_W                                                                                                                                     \
  "select v.term, (array_agg(v.label order by v.lp desc, " CUT_ORD "))[1] as label, (array_agg(v.g order by v.lp desc, " CUT_ORD "))[1] as lg, "     \
  "(array_agg(v.g order by " CUT_ORD ") filter (where v.hasdef))[1] as dg, (array_agg(v.tg order by v.lp desc, " CUT_ORD "))[1] as ltg, "            \
  "(array_agg(v.tg order by " CUT_ORD ") filter (where v.hasdef))[1] as dtg, case when count(*) = 1 then min(v.types) else "                         \
  "array(select z from (select distinct z from unnest(quadra_text_cat(v.types)) z) z order by z like 'http://www.w3.org/%', z) end as types, "        \
  "bool_or(v.typed) as typed from ix_ver v where {VIS}{VT} group by v.term"
#define CUT_IX                                                                                                                                    \
  "select i.term, i.iri, i.qname, i.label, i.definition, i.types, i.prefix, i.graph, i.status, i.owner, i.marking, i.replaced_by, i.since, i.search " \
  "from ix_dated d join ix i on i.term = d.term where not d.dated{T} "                                                                            \
  "union all select i.term, i.iri, i.qname, w.label, coalesce(case when w.dtg = 0 then i.definition else dt.definition end, ''), w.types, "       \
  "i.prefix, i.graph, i.status, i.owner, i.marking, i.replaced_by, i.since, case when w.ltg = 0 then i.search else lt.search end "                 \
  "|| case when w.dg is null or w.dg = w.lg then ''::tsvector when w.dtg = 0 then i.search else dt.search end "                                  \
  "from {W} w join ix_dated d on d.term = w.term join ix i on i.term = w.term "                                                                    \
  "left join ix_vtxt lt on lt.term = w.term and lt.g = w.ltg left join ix_vtxt dt on dt.term = w.term and dt.g = w.dtg where w.typed or not d.typed"

static const char *cut_w(quadra_ctx *x, const char *vt) {
  const char *s = quadra_replace(A_, CUT_W, "{VIS}", cut_vis(x, "v.vf", "v.vt", "v.keys"));
  return quadra_replace(A_, s, "{VT}", vt ? vt : "");
}

static const char *hide_arr(quadra_ctx *x) {
  quadra_buf b = {0};
  qj *m;
  quadra_buf_put(&b, "array[''");
  QJ_EACH(i, m, x->vis_hide) {
    quadra_buf_put(&b, ", ");
    quadra_buf_sqlstr(&b, qj_s(m));
  }
  quadra_buf_put(&b, "]::text[]");
  return quadra_buf_take(&b, A_);
}

static const char *cut_outer(quadra_ctx *x, const char *w, const char *t) {
  const char *s = quadra_replace(A_, CUT_IX, "{W}", w);
  return quadra_replace(A_, s, "{T}", t ? t : "");
}

static const char *cut_ix(quadra_ctx *x, const char *ids) {
  if (!ids) return cut_outer(x, quadra_printf(A_, "(%s)", cut_w(x, 0)), 0);
  return cut_outer(x, quadra_printf(A_, "(%s)", cut_w(x, quadra_printf(A_, " and v.term = any(%s)", ids))), quadra_printf(A_, " and d.term = any(%s)", ids));
}

static const char *cut_delta(quadra_ctx *x, const char *in) {
  const char *rin = in ? quadra_printf(A_, " and v.term in (select term from %s)", in) : "";
  int hide = qj_len(x->vis_hide) > 0;
  quadra_buf ca = {0};
  if (hide) {
    X0(x, "drop table if exists pg_temp.ix_ch");
    X0(x, quadra_printf(A_, "create temp table ix_ch on commit drop as select v.term, v.g from ix_ver v where v.keys && %s%s", hide_arr(x), rin));
    X0(x, "alter table pg_temp.ix_ch add primary key (term, g)");
    quadra_buf_put(&ca, "select term from pg_temp.ix_ch");
  }
  if (x->vis_asof) {
    if (hide) quadra_buf_put(&ca, " union ");
    quadra_buf_put(&ca, "select v.term from ix_ver v where (v.vf > ");
    quadra_buf_sqlstr(&ca, x->vis_asof);
    quadra_buf_put(&ca, "::timestamptz or v.vt <= ");
    quadra_buf_sqlstr(&ca, x->vis_asof);
    quadra_buf_printf(&ca, "::timestamptz)%s", rin);
  }
  X0(x, "drop table if exists pg_temp.ix_ca");
  X0(x, quadra_printf(A_, "create temp table ix_ca on commit drop as select distinct term from (%s) z", quadra_buf_take(&ca, A_)));
  X0(x, "alter table pg_temp.ix_ca add primary key (term)");
  quadra_buf vis = {0};
  quadra_buf_put(&vis, "true");
  if (x->vis_asof) {
    quadra_buf_put(&vis, " and (v.vf is null or v.vf <= ");
    quadra_buf_sqlstr(&vis, x->vis_asof);
    quadra_buf_put(&vis, "::timestamptz) and (v.vt is null or v.vt > ");
    quadra_buf_sqlstr(&vis, x->vis_asof);
    quadra_buf_put(&vis, "::timestamptz)");
  }
  if (hide) quadra_buf_put(&vis, " and not exists (select 1 from pg_temp.ix_ch h where h.term = v.term and h.g = v.g)");
  const char *w = quadra_replace(A_, CUT_W, "{VIS}", quadra_buf_take(&vis, A_));
  w = quadra_replace(A_, w, "{VT}", " and v.term = any(array(select term from pg_temp.ix_ca))");
  X0(x, "drop table if exists pg_temp.ix_cw");
  X0(x, quadra_printf(A_, "create temp table ix_cw on commit drop as %s", w));
  X0(x, "alter table pg_temp.ix_cw add primary key (term)");
  const char *dated = strstr(CUT_IX, "union all ") + strlen("union all ");
  return quadra_printf(A_, "select " IX_COLS " from ix where not exists (select 1 from pg_temp.ix_ca a where a.term = ix.term)%s union all %s",
                       in ? quadra_printf(A_, " and ix.term in (select term from %s)", in) : "", quadra_replace(A_, dated, "{W}", "pg_temp.ix_cw"));
}

static void cut_tmp(quadra_ctx *x, ix_cut *c, const qj *f, const qj *person) {
  if (!c->with) return;
  quadra_params cp = {.a = A_}, *p = &cp;
  const char *q = quadra_trim(A_, qj_gs(f, "q"));
  if (*q) {
    char *like = quadra_printf(A_, "%%%s%%", quadra_replace(A_, quadra_lower(A_, q), "%", ""));
    const char *pq = quadra_param(p, q), *pl = quadra_param(p, like);
    const char *cand = quadra_printf(A_, "select term from ix_vtxt where search @@ plainto_tsquery('simple', %s) union select term from ix_ver where lower(label) like %s "
                                         "union select term from ix where search @@ plainto_tsquery('simple', %s) or lower(label) like %s or lower(iri) like %s or lower(qname) like %s",
                                     pq, pl, pq, pl, pl, pl);
    X0(x, "drop table if exists pg_temp.ix_cq");
    quadra_x(x, quadra_printf(A_, "create temp table ix_cq on commit drop as %s", cand), p->n, p->v);
    X0(x, "alter table pg_temp.ix_cq add primary key (term)");
    const char *ix = cut_delta(x, "pg_temp.ix_cq");
    p = &(quadra_params){.a = A_};
    pq = quadra_param(p, q), pl = quadra_param(p, like);
    const char *pred = quadra_printf(A_, "(search @@ plainto_tsquery('simple', %s) or lower(label) like %s or lower(iri) like %s or lower(qname) like %s)", pq, pl, pl, pl);
    int narrow = 1;
    static const char *dims[] = {"prefix", "status", "owner", "graph", "type", 0};
    for (int i = 0; dims[i]; i++) if (qj_len(qj_get(f, dims[i]))) narrow = 0;
    const char *lim = "";
    if (narrow) {
      const char *ms = quadra_param(p, quadra_pg_array(A_, quadra_cfg_readable_markings(x->app->cfg, A_, person)));
      pred = quadra_printf(A_, "%s and marking = any(%s::text[])", pred, ms);
      lim = quadra_printf(A_, " limit %lld", QCAP(x) + 1);
    }
    X0(x, "drop table if exists pg_temp.ix_cx");
    quadra_x(x, quadra_printf(A_, "create temp table ix_cx on commit drop as select * from (%s) z where %s%s", ix, pred, lim), p->n, p->v);
    if (narrow) {
      quadra_params ep = {.a = A_};
      const char *ql = quadra_param(&ep, quadra_lower(A_, q));
      const char *ms = quadra_param(&ep, quadra_pg_array(A_, quadra_cfg_readable_markings(x->app->cfg, A_, person)));
      quadra_x(x, quadra_printf(A_, "insert into pg_temp.ix_cx select * from (%s) z where lower(label) = %s and marking = any(%s::text[]) "
                                    "and not exists (select 1 from pg_temp.ix_cx e where e.term = z.term)", ix, ql, ms),
               ep.n, ep.v);
    }
    c->with = "ix as not materialized (select * from pg_temp.ix_cx)";
    return;
  }
  c->with = quadra_printf(A_, "ix as not materialized (%s)", cut_delta(x, 0));
}

static ix_cut cut_of(quadra_ctx *x) {
  ix_cut c = {0};
  if (!cut_on(x)) return c;
  c.with = quadra_printf(A_, "ix as not materialized (%s)", cut_ix(x, 0));
  return c;
}

static qj *cut_rows(quadra_ctx *x, const qj *ids) {
  qj *v = qj_arr(A_), *i;
  QJ_EACH(k, i, ids) if (i->t == QJ_INT && i->i >= 0) qj_push(v, i);
  if (!cut_on(x) || !v->n) return 0;
  const char *t = quadra_printf(A_, "'%s'::bigint[]", quadra_pg_int_array(A_, v));
  qj *rows = quadra_q(x, quadra_printf(A_, "with cx as (%s) select k.term as cut_term, r.* from ix k left join cx r on r.term = k.term where k.term = any(%s)",
                                       cut_ix(x, t), t), 0, 0);
  qj *out = qj_obj(A_), *r;
  QJ_EACH(k, r, rows) qj_set(out, quadra_i(x, qj_gi(r, "cut_term", -1)), qj_get(r, "term") && qj_get(r, "term")->t != QJ_NULL ? r : qj_null(A_));
  return out;
}

int quadra_cut_hidden(quadra_ctx *x, long long t) {
  if (t < 0 || !cut_on(x)) return 0;
  qj *one = qj_arr(A_);
  qj_push(one, qj_int(A_, t));
  qj *cr = cut_rows(x, one);
  qj *v = cr ? qj_get(cr, quadra_i(x, t)) : 0;
  return v && v->t == QJ_NULL;
}

static const char *cut_wrap(quadra_ctx *x, const ix_cut *c, const char *sql) {
  if (!c->with) return sql;
  while (*sql == ' ' || *sql == '\n') sql++;
  if (!strncmp(sql, "with ", 5)) return quadra_printf(A_, "with %s, %s", c->with, sql + 5);
  return quadra_printf(A_, "with %s %s", c->with, sql);
}

static qj *labels_cut(quadra_ctx *x, const qj *iris, const ix_cut *c) {
  qj *out = qj_obj(A_), *u = qj_arr(A_), *i;
  QJ_EACH(k, i, iris) if (qj_s(i) && *qj_s(i) && !qj_has_str(u, qj_s(i))) qj_push(u, i);
  if (!u->n) return out;
  qj *rows = Q(x, cut_wrap(x, c, "select term, iri, label from ix where iri = any($1::text[])"), quadra_pg_array(A_, u)), *r;
  QJ_EACH(k, r, rows) qj_set(out, qj_gs(r, "iri"), qj_get(r, "label"));
  if (!c->with && cut_on(x)) {
    qj *ids = qj_arr(A_);
    QJ_EACH(k, r, rows) qj_push(ids, qj_get(r, "term"));
    qj *cr = cut_rows(x, ids);
    if (cr) QJ_EACH(k, r, rows) {
        qj *v = qj_get(cr, quadra_i(x, qj_gi(r, "term", -1)));
        if (!v) continue;
        if (v->t == QJ_NULL) qj_del(out, qj_gs(r, "iri"));
        else qj_set(out, qj_gs(r, "iri"), qj_get(v, "label"));
      }
  }
  return out;
}

qj *quadra_readable_gids(quadra_ctx *x, const qj *person) {
  qj *ids = qj_arr(A_), *i;
  const char *who = qj_text(A_, quadra_cfg_readable_markings(x->app->cfg, A_, person));
  if (x->gids && x->gids_who && !strcmp(x->gids_who, who)) return x->gids;
  if (person) {
    quadra_sync_graph_meta(x);
    const char *s = quadra_vis_ids(x, person);
    for (const char *p = s + 1; *p && *p != '}';) {
      char *e;
      long long v = strtoll(p, &e, 10);
      if (e == p) break;
      qj_push(ids, qj_int(A_, v));
      p = *e == ',' ? e + 1 : e;
    }
    x->gids = ids;
    x->gids_who = who;
    return ids;
  }
  qj_push(ids, qj_int(A_, 0));
  QJ_EACH(k, i, quadra_cfg_readable_graphs(x->app->cfg, A_, person)) {
    long long t = quadra_tid(x, qj_s(i));
    if (t >= 0) qj_push(ids, qj_int(A_, t));
  }
  return ids;
}

const char *quadra_vis_in(quadra_ctx *x, const qj *person) {
  if (!person) return quadra_printf(A_, "(select unnest('%s'::bigint[]))", quadra_pg_int_array(A_, quadra_readable_gids(x, 0)));
  const char *who = qj_text(A_, quadra_cfg_readable_markings(x->app->cfg, A_, person));
  if (x->vis_in && x->vis_in_who && !strcmp(x->vis_in_who, who)) return x->vis_in;
  quadra_sync_graphs(x);
  quadra_sync_graph_meta(x);
  x->vis_in = quadra_printf(A_, "(%s)", quadra_vis_sql(x, person, quadra_wr(x), 0));
  x->vis_in_who = who;
  return x->vis_in;
}

qj *quadra_labels(quadra_ctx *x, const qj *iris) {
  ix_cut c = {0};
  return labels_cut(x, iris, &c);
}

const char *quadra_action_label(quadra_ctx *x, const char *key) {
  qj *a = qj_get(x->app->cfg->actions, key);
  if (a) return qj_gs(a, "label") ? qj_gs(a, "label") : key;
  static const char *m[][2] = {{"importRdf", "Import"}, {"bulkLoad", "Bulk load"}, {"sparqlUpdate", "SPARQL update"}, {"setValue", "Change value"},
                               {"addValue", "Add value"}, {"removeValue", "Remove value"}, {"createTerm", "Add term"}, {"deprecate", "Deprecate"},
                               {"setStatus", "Change status"}, {"attachSource", "Add citation"}, {"map", "Add mapping"}, {"promote", "Promote"},
                               {"revert", "Revert"}, {"migration", "Import"}, {"workspace", "Workspace"}, {0, 0}};
  for (int i = 0; key && m[i][0]; i++)
    if (!strcmp(m[i][0], key)) return m[i][1];
  return key;
}

qj *quadra_item(quadra_ctx *x, const qj *r, const qj *tl) {
  quadra_config *c = x->app->cfg;
  qj *o = qj_obj(A_), *types = qj_arr(A_), *t;
  qj_set(o, "iri", qj_get(r, "iri"));
  qj_set(o, "qname", qj_get(r, "qname"));
  qj_set(o, "label", qj_get(r, "label"));
  qj_set(o, "definition", qj_get(r, "definition"));
  QJ_EACH(i, t, qj_get(r, "types")) {
    qj *ty = qj_obj(A_);
    qj_set(ty, "iri", t);
    const char *l = qj_gs(tl, qj_s(t));
    qj_set(ty, "label", qj_str(A_, l ? l : quadra_local_name(A_, qj_s(t))));
    qj_push(types, ty);
  }
  qj_set(o, "types", types);
  qj_set(o, "prefix", qj_get(r, "prefix"));
  qj_set(o, "graph", qj_get(r, "graph"));
  qj_set(o, "status", qj_get(r, "status"));
  qj_set(o, "status_label", qj_str(A_, quadra_cfg_status_label(c, A_, qj_gs(r, "status"))));
  qj_set(o, "owner", qj_get(r, "owner"));
  qj_set(o, "owner_label", qj_str(A_, quadra_cfg_group_label(c, qj_gs(r, "owner"))));
  qj_set(o, "marking", qj_get(r, "marking"));
  qj_set(o, "replaced_by", qj_get(r, "replaced_by"));
  qj_set(o, "since", qj_get(r, "since"));
  return o;
}

qj *quadra_term_view(quadra_ctx *x, const char *nt, const qj *lab) {
  qj *t = quadra_term_parse(A_, nt);
  if (!t) return qj_null(A_);
  const char *ty = qj_gs(t, "type"), *v = qj_gs(t, "value");
  qj *o = qj_obj(A_);
  if (!strcmp(ty, "uri")) {
    qj_set(o, "kind", qj_str(A_, "iri"));
    qj_set(o, "iri", qj_str(A_, v));
    const char *q = quadra_cfg_qname(x->app->cfg, A_, v);
    qj_set(o, "qname", q ? qj_str(A_, q) : qj_null(A_));
    qj *l = qj_get(lab, v);
    qj_set(o, "label", l ? l : qj_null(A_));
    qj_set(o, "nt", qj_str(A_, nt));
    return o;
  }
  if (!strcmp(ty, "literal")) {
    const char *dt = qj_gs(t, "datatype");
    qj_set(o, "kind", qj_str(A_, "literal"));
    qj_set(o, "value", qj_str(A_, v));
    qj_set(o, "datatype", dt ? qj_str(A_, dt) : qj_null(A_));
    const char *q = dt ? quadra_cfg_qname(x->app->cfg, A_, dt) : 0;
    qj_set(o, "dt_short", q ? qj_str(A_, q) : qj_null(A_));
    qj_set(o, "lang", qj_get(t, "xml:lang") ? qj_get(t, "xml:lang") : qj_null(A_));
    qj_set(o, "nt", qj_str(A_, nt));
    return o;
  }
  qj_set(o, "kind", qj_str(A_, "bnode"));
  qj_set(o, "value", qj_str(A_, v));
  qj_set(o, "nt", qj_str(A_, nt));
  return o;
}

qj *quadra_count_cap(quadra_ctx *x, const char *sql, int n, const char *const *params, long long cap) {
  if (cap <= 0) cap = QCAP(x);
  qj *r = quadra_q1(x, quadra_printf(A_, "select count(*) as n from (%s limit %lld) z", sql, cap + 1), n, params);
  long long v = qj_gi(r, "n", 0);
  qj *o = qj_arr(A_);
  qj_push(o, qj_int(A_, v < cap ? v : cap));
  qj_push(o, qj_bool(A_, v > cap));
  return o;
}

static const char *filters(quadra_ctx *x, const qj *f, const qj *person, const char *skip, quadra_params *p) {
  quadra_buf b = {0};
  qj *ms = quadra_cfg_readable_markings(x->app->cfg, A_, person);
  quadra_buf_printf(&b, "marking = any(%s::text[])", quadra_param(p, quadra_pg_array(A_, ms)));
  static const char *dims[] = {"prefix", "status", "owner", "graph", 0};
  for (int i = 0; dims[i]; i++) {
    qj *vals = qj_get(f, dims[i]);
    if (qj_len(vals) && (!skip || strcmp(skip, dims[i]))) quadra_buf_printf(&b, " and %s = any(%s::text[])", dims[i], quadra_param(p, quadra_pg_array(A_, vals)));
  }
  if (qj_len(qj_get(f, "type")) && (!skip || strcmp(skip, "type")))
    quadra_buf_printf(&b, " and types && %s::text[]", quadra_param(p, quadra_pg_array(A_, qj_get(f, "type"))));
  const char *q = quadra_trim(A_, qj_gs(f, "q"));
  if (*q) {
    char *like = quadra_printf(A_, "%%%s%%", quadra_replace(A_, quadra_lower(A_, q), "%", ""));
    const char *pq = quadra_param(p, q), *pl = quadra_param(p, like);
    quadra_buf_printf(&b, " and (search @@ plainto_tsquery('simple', %s) or lower(label) like %s or lower(iri) like %s or lower(qname) like %s)", pq, pl, pl, pl);
  }
  return quadra_buf_take(&b, A_);
}

static int ci_cmp(const char *a, const char *b) {
  for (;; a++, b++) {
    unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
    if (ca >= 'A' && ca <= 'Z') ca += 32;
    if (cb >= 'A' && cb <= 'Z') cb += 32;
    if (ca != cb || !ca) return ca - cb;
  }
}

static int facet_cmp(const void *pa, const void *pb) {
  const qj *a = *(qj *const *)pa, *b = *(qj *const *)pb;
  const char *la = qj_gs(a, "label"), *lb = qj_gs(b, "label"), *va = qj_gs(a, "value"), *vb = qj_gs(b, "value");
  int c = ci_cmp(la ? la : "", lb ? lb : "");
  return c ? c : strcmp(va ? va : "", vb ? vb : "");
}

static qj *facet(quadra_ctx *x, const char *dim, const qj *f, const qj *person, const ix_cut *cut) {
  quadra_params p = {.a = A_};
  const char *w = filters(x, f, person, dim, &p);
  long long cap = QCAP(x);
  const char *sql =
      !strcmp(dim, "type")
          ? quadra_printf(A_, "with s as (select types from ix where %s limit %lld), c as (select k, count(*) as n from s, unnest(s.types) k group by k) "
                              "select c.k, c.n, (select count(*) from s) > %lld as capped from c left join ix l on l.iri = c.k "
                              "order by lower(coalesce(l.label, substring(c.k from '[#/:]([^#/:]+)$'), c.k)) collate \"C\", c.k collate \"C\" limit 500", w, cap + 1, cap)
          : quadra_printf(A_, "with s as (select %s as k from ix where %s limit %lld) select k, count(*) as n, (select count(*) from s) > %lld as capped "
                              "from s group by k", dim, w, cap + 1, cap);
  return quadra_qp(x, cut_wrap(x, cut, sql), &p);
}

static int dim_on(const qj *f, const char *dim) { return qj_len(qj_get(f, dim)) > 0; }

static qj *facets_merged(quadra_ctx *x, const qj *f, const qj *person, const ix_cut *cut, const char *const *dims, qj *facets, qj **tc) {
  quadra_params p = {.a = A_};
  const char *w = filters(x, f, person, 0, &p);
  long long cap = QCAP(x);
  quadra_buf b = {0};
  quadra_buf_printf(&b, "with s as materialized (select prefix, status, owner, types from ix where %s limit %lld) select 'n'::text as d, null::text as k, count(*) as n from s",
                    w, cap + 1);
  for (int i = 0; dims[i]; i++) {
    if (dim_on(f, dims[i])) continue;
    if (!strcmp(dims[i], "type"))
      quadra_buf_put(&b, " union all (select 'type', c.k, c.n from (select k, count(*) as n from s, unnest(s.types) k group by k) c left join ix l on l.iri = c.k "
                         "order by lower(coalesce(l.label, substring(c.k from '[#/:]([^#/:]+)$'), c.k)) collate \"C\", c.k collate \"C\" limit 500)");
    else quadra_buf_printf(&b, " union all (select '%s', s.%s, count(*) from s group by s.%s)", dims[i], dims[i], dims[i]);
  }
  qj *rows = quadra_qp(x, cut_wrap(x, cut, quadra_buf_take(&b, A_)), &p), *r;
  long long n = 0;
  QJ_EACH(i, r, rows) if (!strcmp(qj_gs(r, "d"), "n")) n = qj_gi(r, "n", 0);
  for (int i = 0; dims[i]; i++)
    if (!dim_on(f, dims[i])) qj_set(facets, dims[i], qj_arr(A_));
  QJ_EACH(i, r, rows) {
    const char *d = qj_gs(r, "d");
    if (!strcmp(d, "n")) continue;
    qj *e = qj_obj(A_);
    qj_set(e, "k", qj_get(r, "k"));
    qj_set(e, "n", qj_get(r, "n"));
    qj_set(e, "capped", qj_bool(A_, n > cap));
    qj_push(qj_get(facets, d), e);
  }
  *tc = qj_arr(A_);
  qj_push(*tc, qj_int(A_, n < cap ? n : cap));
  qj_push(*tc, qj_bool(A_, n > cap));
  return facets;
}

static void labels_inst(quadra_ctx *x, const qj *iris, const qj *ids, const qj *person, const ix_cut *c, qj **lab, qj **hi) {
  *lab = qj_obj(A_);
  *hi = qj_obj(A_);
  qj *u = qj_arr(A_), *v = qj_arr(A_), *i;
  QJ_EACH(k, i, iris) if (qj_s(i) && *qj_s(i) && !qj_has_str(u, qj_s(i))) qj_push(u, i);
  QJ_EACH(k, i, ids) if (i->t == QJ_INT && i->i >= 0) qj_push(v, i);
  long long ty = quadra_tid(x, Q_RDF_TYPE);
  if (ty < 0) v->n = 0;
  if (!u->n && !v->n) return;
  const char *inst = cut_on(x) ? quadra_printf(A_, "exists (select 1 from quad_head q left join graph_meta m on m.gid = q.g where q.p = $3 and q.o = t and q.g in %s "
                                                   "and (m.gid is null or (%s)))", quadra_vis_in(x, person), cut_vis(x, "m.valid_from", "m.valid_to", "m.keys"))
                               : quadra_printf(A_, "exists (select 1 from quad_head q where q.p = $3 and q.o = t and q.g in %s)", quadra_vis_in(x, person));
  qj *rows = Q(x, cut_wrap(x, c, quadra_printf(A_, "select 'l'::text as k, iri, label, null::bigint as t from ix where iri = any($1::text[]) "
                                                   "union all select 'i', null, null, t from unnest($2::bigint[]) t where %s", inst)),
               quadra_pg_array(A_, u), quadra_pg_int_array(A_, v), quadra_i(x, ty < 0 ? -1 : ty));
  QJ_EACH(k, i, rows) {
    if (!strcmp(qj_gs(i, "k"), "l")) qj_set(*lab, qj_gs(i, "iri"), qj_get(i, "label"));
    else qj_set(*hi, quadra_i(x, qj_gi(i, "t", -1)), qj_bool(A_, 1));
  }
}

static const char *search_key(quadra_ctx *x, const qj *f, const qj *person, long long page, long long size, const char *sort) {
  quadra_buf k = {0};
  quadra_buf_printf(&k, "%lld%c%lld%c%s%c%lld%c%lld%c%s%c%s%c%s%c%s%c%s", ix_gen(x->app), 0, quadra_head(x), 0, qj_text(A_, f), 0, page, 0, size, 0, sort, 0,
                    qj_text(A_, quadra_cfg_readable_markings(x->app->cfg, A_, person)), 0, quadra_vis_in(x, person), 0, x->vis_asof ? x->vis_asof : "", 0,
                    qj_text(A_, x->vis_hide));
  char h[65];
  quadra_sha256_hex(k.p, k.n, h);
  quadra_buf_free(&k);
  return quadra_printf(A_, "ix:%s", h);
}

qj *quadra_ix_search(quadra_ctx *x, const qj *f, const qj *person, long long page, long long size, const char *sort) {
  quadra_config *c = x->app->cfg;
  long long cap = QCAP(x);
  ix_cut cut = cut_of(x);
  const char *q = quadra_trim(A_, qj_gs(f, "q"));
  long long maxp = cap / size > 1 ? cap / size : 1;
  if (page > maxp) page = maxp;
  if (page < 1) page = 1;
  const char *ck = search_key(x, f, person, page, size, sort);
  qj *hit = quadra_qcache_get(x->app, ck, A_);
  if (hit) return hit;
  quadra_params p = {.a = A_};
  const char *w = filters(x, f, person, 0, &p);
  int own = cut.with && PQtransactionStatus(quadra_wr(x)->pg) == PQTRANS_IDLE;
  if (own) quadra_begin(x);
  cut_tmp(x, &cut, f, person);
  static const char *dims[] = {"prefix", "status", "owner", "type", 0};
  qj *facets = qj_obj(A_), *tc = 0;
  facets_merged(x, f, person, &cut, dims, facets, &tc);
  for (int i = 0; dims[i]; i++)
    if (dim_on(f, dims[i])) qj_set(facets, dims[i], facet(x, dims[i], f, person, &cut));
  qj *rows;
  if (!strcmp(sort, "relevance") && *q) {
    const char *ql = quadra_param(&p, quadra_lower(A_, q)), *qq = quadra_param(&p, q);
    const char *lim = quadra_param(&p, quadra_i(x, size)), *off = quadra_param(&p, quadra_i(x, (page - 1) * size));
    rows = quadra_qp(x, cut_wrap(x, &cut, quadra_printf(A_, "select ix.* from ix join (select term from ix where %s and lower(label) = %s "
                                                           "union select term from (select term from ix where %s limit %lld) c) z using (term) "
                                                           "order by ts_rank(search, plainto_tsquery('simple', %s)) desc, (lower(label) = %s) desc, "
                                                           "similarity(lower(label), %s) desc, label limit %s offset %s", w, ql, w, cap, qq, ql, ql, lim, off)), &p);
  } else {
    const char *order = !strcmp(sort, "recent") ? "since desc nulls last, label" : "label";
    const char *lim = quadra_param(&p, quadra_i(x, size)), *off = quadra_param(&p, quadra_i(x, (page - 1) * size));
    if (!cut.with) rows = quadra_qp(x, quadra_printf(A_, "select * from ix where %s order by %s limit %s offset %s", w, order, lim, off), &p);
    else {
      qj *ks = quadra_qp(x, cut_wrap(x, &cut, quadra_printf(A_, "select term from ix where %s order by %s limit %s offset %s", w, order, lim, off)), &p), *k;
      qj *ids = qj_arr(A_);
      QJ_EACH(i, k, ks) qj_push(ids, qj_get(k, "term"));
      qj *got = Q(x, cut_wrap(x, &cut, "select * from ix where term = any($1::bigint[])"), quadra_pg_int_array(A_, ids)), *g;
      qj *by = qj_obj(A_);
      QJ_EACH(i, g, got) qj_set(by, quadra_i(x, qj_gi(g, "term", -1)), g);
      rows = qj_arr(A_);
      QJ_EACH(i, k, ks) {
        qj *r = qj_get(by, quadra_i(x, qj_gi(k, "term", -1)));
        if (r) qj_push(rows, r);
      }
    }
  }
  qj *tk = qj_arr(A_), *r, *t;
  QJ_EACH(i, r, qj_get(facets, "type")) qj_push(tk, qj_get(r, "k"));
  QJ_EACH(i, r, rows) QJ_EACH(k, t, qj_get(r, "types")) qj_push(tk, t);
  qj *ids = qj_arr(A_);
  QJ_EACH(i, r, rows) qj_push(ids, qj_get(r, "term"));
  qj *tl, *hi;
  labels_inst(x, tk, ids, person, &cut, &tl, &hi);
  qj *out = qj_obj(A_);
  qj_set(out, "total", qj_at(tc, 0));
  qj_set(out, "total_capped", qj_at(tc, 1));
  qj_set(out, "cap", qj_int(A_, cap));
  qj_set(out, "page", qj_int(A_, page));
  qj_set(out, "size", qj_int(A_, size));
  qj *items = qj_arr(A_);
  QJ_EACH(i, r, rows) {
    qj *it = quadra_item(x, r, tl);
    qj_set(it, "has_instances", qj_bool(A_, qj_get(hi, quadra_i(x, qj_gi(r, "term", -1))) != 0));
    qj_push(items, it);
  }
  qj_set(out, "items", items);
  qj *fo = qj_obj(A_);
  for (int i = 0; dims[i]; i++) {
    qj *lst = qj_arr(A_);
    QJ_EACH(k, r, qj_get(facets, dims[i])) {
      const char *v = qj_gs(r, "k");
      if (!v) v = "";
      const char *lab;
      if (!strcmp(dims[i], "prefix")) lab = *v ? quadra_printf(A_, "%s:", v) : "(none)";
      else if (!strcmp(dims[i], "type")) lab = qj_gs(tl, v) ? qj_gs(tl, v) : quadra_local_name(A_, v);
      else if (!strcmp(dims[i], "status")) lab = quadra_cfg_status_label(c, A_, v);
      else lab = quadra_cfg_group_label(c, v);
      qj *e = qj_obj(A_);
      qj_set(e, "value", qj_get(r, "k"));
      qj_set(e, "label", qj_str(A_, lab));
      qj_set(e, "n", qj_get(r, "n"));
      qj_set(e, "capped", qj_get(r, "capped"));
      qj_push(lst, e);
    }
    if (lst->n > 1) qsort(lst->v, (size_t)lst->n, sizeof *lst->v, facet_cmp);
    qj_set(fo, dims[i], lst);
  }
  qj_set(out, "facets", fo);
  if (own) quadra_commit(x);
  quadra_qcache_put(x->app, ck, out);
  return out;
}

qj *quadra_with_instances(quadra_ctx *x, const qj *ids, const qj *person) {
  qj *out = qj_obj(A_), *v = qj_arr(A_), *i;
  QJ_EACH(k, i, ids) if (i->t == QJ_INT && i->i >= 0) qj_push(v, i);
  long long ty = quadra_tid(x, Q_RDF_TYPE);
  if (!v->n || ty < 0) return out;
  qj *rows = Q(x, quadra_printf(A_, "select t from unnest($1::bigint[]) t where exists (select 1 from quad_head q where q.p = $2 and q.o = t and q.g in %s)",
                                quadra_vis_in(x, person)),
               quadra_pg_int_array(A_, v), quadra_i(x, ty));
  QJ_EACH(k, i, rows) qj_set(out, quadra_i(x, qj_gi(i, "t", -1)), qj_bool(A_, 1));
  return out;
}

qj *quadra_ix_similar(quadra_ctx *x, const char *text, const qj *person, long long limit) {
  qj *ms = quadra_cfg_readable_markings(x->app->cfg, A_, person);
  ix_cut cut = cut_of(x);
  qj *rows = Q(x, cut_wrap(x, &cut, "select *, greatest(similarity(lower(label), lower($1)), similarity(lower(definition), lower($1))) as score "
                                    "from ix where marking = any($2::text[]) and (lower(label) % lower($1) or lower(definition) % lower($1)) order by score desc limit $3"),
               text, quadra_pg_array(A_, ms), quadra_i(x, limit));
  qj *out = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) {
    qj *it = quadra_item(x, r, 0);
    qj_set(it, "score", qj_num(A_, (double)(long long)(qj_d(qj_get(r, "score")) * 1000 + 0.5) / 1000));
    qj_push(out, it);
  }
  return out;
}

qj *quadra_resolve(quadra_ctx *x, const char *iri, long long version) {
  qj *seen = qj_arr(A_);
  qj_push(seen, qj_str(A_, iri));
  const char *cur = iri;
  long long rb = quadra_tid(x, Q_REPLACED_BY);
  for (int i = 0; i < 8; i++) {
    long long t = quadra_tid(x, cur);
    if (t < 0 || rb < 0) break;
    qj *r = Q1(x, quadra_printf(A_, "select o.lex from %s q join term o on o.id = q.o where q.s = $1 and q.p = $2 limit 1", quadra_qsrc(x, version)),
               quadra_i(x, t), quadra_i(x, rb));
    if (!r || qj_has_str(seen, qj_gs(r, "lex"))) break;
    cur = qj_gs(r, "lex");
    qj_push(seen, qj_str(A_, cur));
  }
  qj *o = qj_obj(A_);
  qj_set(o, "iri", qj_str(A_, cur));
  qj_set(o, "chain", seen);
  return o;
}

qj *quadra_skos_match(quadra_ctx *x) {
  qj *o = qj_arr(A_);
  static const char *m[] = {"exactMatch", "closeMatch", "broadMatch", "narrowMatch", "relatedMatch", 0};
  for (int i = 0; m[i]; i++) qj_push(o, qj_strf(A_, Q_SKOS "%s", m[i]));
  return o;
}

static int cursor3(const char *s, long long out[3]) {
  if (!s || !*s) return 0;
  int n = 0;
  const char *p = s;
  while (*p && n < 4) {
    char *e;
    long long v = strtoll(p, &e, 10);
    if (e == p) return 0;
    if (n < 3) out[n] = v;
    n++;
    if (*e == '.') e++;
    else if (*e) return 0;
    p = e;
  }
  return n;
}

qj *quadra_facts(quadra_ctx *x, const char *iri, const qj *person, long long version, const char *dir, const qj *preds, const char *after, long long size,
                 const qj *skip) {
  long long t = quadra_tid(x, iri);
  qj *out = qj_obj(A_);
  if (t < 0) {
    qj_set(out, "items", qj_arr(A_));
    qj_set(out, "next", qj_null(A_));
    return out;
  }
  if (quadra_cut_hidden(x, t)) {
    qj_set(out, "items", qj_arr(A_));
    qj_set(out, "next", qj_null(A_));
    return out;
  }
  int outd = !dir || strcmp(dir, "in");
  const char *col = outd ? "s" : "o", *other = outd ? "o" : "s";
  const char *k0 = outd ? "p" : "s", *k1 = outd ? "o" : "p", *k2 = "g";
  quadra_params p = {.a = A_};
  quadra_buf w = {0};
  quadra_buf_printf(&w, "q.%s = %s and q.g in %s", col, quadra_param(&p, quadra_i(x, t)), quadra_vis_in(x, person));
  if (preds) {
    qj *pids = qj_arr(A_), *i;
    QJ_EACH(k, i, quadra_tids_of(x, preds)) if (qj_i(i) >= 0) qj_push(pids, i);
    if (!pids->n) qj_push(pids, qj_int(A_, -1));
    quadra_buf_printf(&w, " and q.p = any(%s::bigint[])", quadra_param(&p, quadra_pg_int_array(A_, pids)));
  }
  if (skip) {
    qj *sids = qj_arr(A_), *i;
    QJ_EACH(k, i, quadra_tids_of(x, skip)) if (qj_i(i) >= 0) qj_push(sids, i);
    if (sids->n) quadra_buf_printf(&w, " and q.p <> all(%s::bigint[])", quadra_param(&p, quadra_pg_int_array(A_, sids)));
  }
  long long cur[3];
  if (cursor3(after, cur) == 3)
    quadra_buf_printf(&w, " and (q.%s, q.%s, q.%s) > (%lld, %lld, %lld)", k0, k1, k2, cur[0], cur[1], cur[2]);
  const char *kl = quadra_printf(A_, "q.%s, q.%s, q.%s", k0, k1, k2);
  qj *rows = quadra_qp(x, quadra_printf(A_, "select z.id, sp_ntid(z.p) as p, sp_ntid(z.x) as x, sp_ntid(z.g) as g, z.added_in, z.k, "
                                            "(select string_agg(sp_ntid(qs.source), ' ') from quad_source qs where qs.quad = z.id) as src, "
                                            "(select m.cs from vmeta m where m.version = z.added_in) as cs "
                                            "from (select q.id, q.p, q.%s as x, q.g, q.added_in, array[%s] as k from %s q where %s order by %s limit %lld) z order by z.k",
                                        other, kl, quadra_qsrc(x, version), quadra_buf_take(&w, A_), kl, size + 1), &p);
  qj *next = qj_null(A_);
  if (qj_len(rows) > size) {
    rows = qj_slice(A_, rows, 0, (int)size);
    qj *k = qj_get(rows->v[rows->n - 1], "k");
    next = qj_strf(A_, "%lld.%lld.%lld", qj_i(qj_at(k, 0)), qj_i(qj_at(k, 1)), qj_i(qj_at(k, 2)));
  }
  qj *iris = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) {
    const char *ks[] = {"p", "x"};
    for (int j = 0; j < 2; j++) {
      const char *v = qj_gs(r, ks[j]);
      if (v && v[0] == '<') qj_push(iris, qj_str(A_, quadra_iri_of(A_, v)));
    }
  }
  qj *lab = quadra_labels(x, iris), *items = qj_arr(A_);
  QJ_EACH(i, r, rows) {
    qj *it = qj_obj(A_);
    qj_set(it, "p", quadra_term_view(x, qj_gs(r, "p"), lab));
    qj_set(it, "value", quadra_term_view(x, qj_gs(r, "x"), lab));
    const char *g = qj_gs(r, "g");
    qj_set(it, "graph", qj_str(A_, g && g[0] == '<' ? quadra_iri_of(A_, g) : ""));
    qj_set(it, "since", qj_get(r, "added_in"));
    qj_set(it, "cs", qj_get(r, "cs"));
    qj *src = qj_arr(A_);
    const char *s = qj_gs(r, "src");
    if (s) {
      char *d = quadra_strdup(A_, s), *save = 0;
      for (char *tk = strtok_r(d, " ", &save); tk; tk = strtok_r(0, " ", &save)) qj_push(src, quadra_term_view(x, tk, lab));
    }
    qj_set(it, "source", src);
    qj_push(items, it);
  }
  qj_set(out, "items", items);
  qj_set(out, "next", next);
  return out;
}

static qj *head_row(quadra_ctx *x, const char *iri, const qj *person, long long *tid, qj **row) {
  quadra_config *c = x->app->cfg;
  qj *r = Q1(x, "select * from ix where iri = $1", iri);
  long long t = quadra_tid(x, iri);
  *tid = t;
  if (!r && t < 0) {
    *row = r;
    return 0;
  }
  if (t >= 0 && cut_on(x)) {
    qj *one = qj_arr(A_);
    qj_push(one, qj_int(A_, t));
    qj *cr = cut_rows(x, one);
    qj *v = cr ? qj_get(cr, quadra_i(x, t)) : 0;
    if (v && v->t == QJ_NULL) {
      *row = 0;
      return 0;
    }
    if (v) r = v;
  }
  *row = r;
  if (r && !qj_has_str(quadra_cfg_readable_markings(c, A_, person), qj_gs(r, "marking"))) {
    qj *f = qj_obj(A_);
    qj_set(f, "iri", qj_str(A_, iri));
    qj_set(f, "forbidden", qj_bool(A_, 1));
    return f;
  }
  qj *base;
  if (r) base = quadra_item(x, r, quadra_labels(x, qj_get(r, "types")));
  else {
    base = qj_obj(A_);
    qj_set(base, "iri", qj_str(A_, iri));
    const char *q = quadra_cfg_qname(c, A_, iri);
    qj_set(base, "qname", q ? qj_str(A_, q) : qj_null(A_));
    qj_set(base, "label", qj_str(A_, quadra_local_name(A_, iri)));
    qj_set(base, "types", qj_arr(A_));
    const char *ks[] = {"status", "status_label", "owner", "owner_label", "marking", "definition", 0};
    for (int i = 0; ks[i]; i++) qj_set(base, ks[i], qj_str(A_, ""));
  }
  int hi = 0;
  if (t >= 0) {
    qj *ids = qj_arr(A_);
    qj_push(ids, qj_int(A_, t));
    hi = qj_len(quadra_with_instances(x, ids, person)) > 0;
  }
  qj_set(base, "has_instances", qj_bool(A_, hi));
  return base;
}

qj *quadra_term(quadra_ctx *x, const char *iri, const qj *person, long long version, long long size) {
  quadra_config *c = x->app->cfg;
  long long t;
  qj *r;
  qj *base = head_row(x, iri, person, &t, &r);
  if (!base || qj_gb(base, "forbidden")) return base;
  const char *gk = quadra_cfg_graph_key_for(c, A_, iri);
  qj *g = gk ? quadra_cfg_graph(c, gk) : 0;
  long long rb = quadra_tid(x, Q_REPLACED_BY);
  qj *redirects = qj_arr(A_);
  int more = 0;
  if (rb >= 0 && t >= 0) {
    qj *rows = Q(x, "select s.lex, z.added_in from (select q.s, q.added_in from quad_head q where q.p = $1 and q.o = $2 order by q.s limit 21) z "
                    "join term s on s.id = z.s order by z.s", quadra_i(x, rb), quadra_i(x, t));
    more = qj_len(rows) > 20;
    qj *row;
    QJ_EACH(i, row, rows) {
      if (i >= 20) break;
      qj *o = qj_obj(A_);
      qj_set(o, "iri", qj_get(row, "lex"));
      const char *q = quadra_cfg_qname(c, A_, qj_gs(row, "lex"));
      qj_set(o, "qname", q ? qj_str(A_, q) : qj_null(A_));
      qj_set(o, "since", qj_get(row, "added_in"));
      qj_push(redirects, o);
    }
  }
  long long since = r && qj_gi(r, "since", 0) ? qj_gi(r, "since", 0) : 9223372036854775807LL;
  qj *rel = Q1(x, "select name from release where version >= $1 order by version limit 1", quadra_i(x, since));
  qj *ns = quadra_cfg_ns_for(c, iri);
  qj_set(base, "facts", quadra_facts(x, iri, person, version, "out", 0, 0, size, 0));
  qj_set(base, "redirects_in", redirects);
  qj_set(base, "redirects_more", qj_bool(A_, more));
  qj_set(base, "namespace", qj_str(A_, ns ? quadra_printf(A_, "%s:", qj_gs(ns, "prefix")) : ""));
  qj_set(base, "module", g ? qj_get(g, "module") : qj_null(A_));
  qj_set(base, "graph_iri", g ? qj_get(g, "iri") : qj_null(A_));
  qj_set(base, "read_only", qj_bool(A_, (g && qj_gb(g, "read_only")) || quadra_cfg_in_ontology(c, iri)));
  const char *ml = qj_gs(qj_get(c->markings, qj_gs(base, "marking") ? qj_gs(base, "marking") : ""), "label");
  qj_set(base, "marking_label", qj_str(A_, ml ? ml : ""));
  qj_set(base, "release", rel ? qj_get(rel, "name") : qj_null(A_));
  qj_set(base, "version", version >= 0 ? qj_int(A_, version) : qj_null(A_));
  return base;
}

qj *quadra_term_preview(quadra_ctx *x, const char *iri, const qj *person, long long version) {
  long long t;
  qj *r;
  qj *base = head_row(x, iri, person, &t, &r);
  if (!base || qj_gb(base, "forbidden")) return base;
  qj *skip = qj_arr(A_);
  qj_push(skip, qj_str(A_, Q_RDF_TYPE));
  qj_push(skip, qj_str(A_, Q_RDFS "label"));
  qj_set(base, "facts", qj_get(quadra_facts(x, iri, person, version, "out", 0, 0, 6, skip), "items"));
  return base;
}

qj *quadra_tab_count(quadra_ctx *x, const char *iri, const qj *person, const char *tab, long long version, const qj *preds) {
  long long t = quadra_tid(x, iri);
  if (!strcmp(tab, "changesets")) return quadra_count_cap(x, "select 1 from cs where subjects @> array[$1]::text[]", 1, (const char *[]){iri}, 0);
  if (!strcmp(tab, "comments")) return quadra_count_cap(x, "select 1 from comment where target = $1", 1, (const char *[]){iri}, 0);
  if (t < 0 || quadra_cut_hidden(x, t)) {
    qj *o = qj_arr(A_);
    qj_push(o, qj_int(A_, 0));
    qj_push(o, qj_bool(A_, 0));
    return o;
  }
  if (!strcmp(tab, "history"))
    return quadra_count_cap(x,
                            "with recursive v(version) as ((select e.version from edit_all e where e.s = $1 order by e.version desc limit 1) union all "
                            "select (select e.version from edit_all e where e.s = $1 and e.version < v.version order by e.version desc limit 1) from v where v.version is not null) "
                            "select version from v where version is not null", 1, (const char *[]){quadra_i(x, t)}, 0);
  quadra_params p = {.a = A_};
  const char *col = !strcmp(tab, "links") ? "o" : "s";
  quadra_buf w = {0};
  quadra_buf_printf(&w, "q.%s = %s and q.g in %s", col, quadra_param(&p, quadra_i(x, t)), quadra_vis_in(x, person));
  if (preds) {
    qj *pids = qj_arr(A_), *i;
    QJ_EACH(k, i, quadra_tids_of(x, preds)) if (qj_i(i) >= 0) qj_push(pids, i);
    if (!pids->n) qj_push(pids, qj_int(A_, -1));
    quadra_buf_printf(&w, " and q.p = any(%s::bigint[])", quadra_param(&p, quadra_pg_int_array(A_, pids)));
  }
  return quadra_count_cap(x, quadra_printf(A_, "select 1 from %s q where %s", quadra_qsrc(x, version), quadra_buf_take(&w, A_)), p.n, p.v, 0);
}

qj *quadra_history(quadra_ctx *x, const char *iri, const char *before, long long limit) {
  long long t = quadra_tid(x, iri);
  qj *out = qj_obj(A_);
  if (t < 0) {
    qj_set(out, "items", qj_arr(A_));
    qj_set(out, "next", qj_null(A_));
    return out;
  }
  const char *b = before && *before ? before : QUADRA_VMAX;
  qj *rows = Q(x,
               "with recursive v(version) as ((select e.version from edit_all e where e.s = $1 and e.version < $2::bigint order by e.version desc limit 1) union all "
               "select (select e.version from edit_all e where e.s = $1 and e.version < v.version order by e.version desc limit 1) from v where v.version is not null) "
               "select z.version, c.adds, c.retires, c.n > 1000 as capped, m.title, m.cs, m.author, m.at, m.action "
               "from (select version from v where version is not null limit $3) z left join vmeta m on m.version = z.version "
               "cross join lateral (select count(*) filter (where y.op = 1) as adds, count(*) filter (where y.op = 2) as retires, count(*) as n "
               "from (select e.op from edit_all e where e.s = $1 and e.version = z.version limit 1001) y) c order by z.version desc",
               quadra_i(x, t), b, quadra_i(x, limit + 1));
  qj *next = qj_null(A_);
  if (qj_len(rows) > limit) {
    rows = qj_slice(A_, rows, 0, (int)limit);
    next = qj_get(rows->v[rows->n - 1], "version");
  }
  qj_set(out, "items", rows);
  qj_set(out, "next", next);
  return out;
}

qj *quadra_versions(quadra_ctx *x, long long page, long long size, int releases, const char *prefix, int breaking) {
  quadra_config *c = x->app->cfg;
  quadra_params p = {.a = A_};
  quadra_buf w = {0};
  quadra_buf_put(&w, "v.id > 0");
  if (releases) quadra_buf_put(&w, " and exists (select 1 from release r where r.version = v.id)");
  if (prefix && *prefix) {
    qj *g = qj_arr(A_), *n;
    quadra_reg *rg = quadra_cfg_reg(c);
    for (int i = 0; i < rg->graphs->n; i++) {
      QJ_EACH(k, n, c->namespaces) {
        const char *gk = quadra_cfg_graph_key_for(c, A_, qj_gs(n, "iri"));
        if (!strcmp(qj_gs(n, "prefix"), prefix) && gk && !strcmp(gk, rg->graphs->k[i])) {
          qj_push(g, qj_str(A_, rg->graphs->k[i]));
          break;
        }
      }
    }
    if (!g->n) qj_push(g, qj_str(A_, "-"));
    quadra_buf_printf(&w, " and m.graphs && %s::text[]", quadra_param(&p, quadra_pg_array(A_, g)));
  }
  if (breaking) quadra_buf_put(&w, " and exists (select 1 from cs where cs.id = m.cs and cs.class = 'breaking')");
  const char *wh = quadra_buf_take(&w, A_);
  long long total = qj_gi(qj_at(quadra_qp(x, quadra_printf(A_, "select count(*) as n from version v left join vmeta m on m.version = v.id where %s", wh), &p), 0), "n", 0);
  long long nrel = qj_gi(Q10(x, "select count(*) as n from release"), "n", 0);
  const char *lim = quadra_param(&p, quadra_i(x, size)), *off = quadra_param(&p, quadra_i(x, (page - 1) * size));
  qj *rows = quadra_qp(x, quadra_printf(A_, "select v.id, coalesce(m.adds, v.adds) as adds, coalesce(m.retires, v.retires) as retires, coalesce(m.at, v.at) as at, m.title, m.cs, m.author, m.action, m.kind, m.graphs, "
                                            "(select array_agg(name order by name) from release r where r.version = v.id) as rels "
                                            "from version v left join vmeta m on m.version = v.id where %s order by v.id desc limit %s offset %s", wh, lim, off), &p);
  long long head = quadra_head(x);
  qj *items = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) {
    qj *o = qj_obj(A_);
    qj_set(o, "version", qj_get(r, "id"));
    qj_set(o, "adds", qj_get(r, "adds"));
    qj_set(o, "retires", qj_get(r, "retires"));
    qj_set(o, "at", qj_get(r, "at"));
    qj_set(o, "title", qj_str(A_, qj_gs(r, "title") ? qj_gs(r, "title") : ""));
    qj_set(o, "cs", qj_get(r, "cs"));
    qj_set(o, "author", qj_get(r, "author"));
    qj_set(o, "action", qj_get(r, "action"));
    qj_set(o, "kind", qj_get(r, "kind"));
    qj_set(o, "graphs", qj_is(qj_get(r, "graphs"), QJ_ARR) ? qj_get(r, "graphs") : qj_arr(A_));
    qj_set(o, "releases", qj_is(qj_get(r, "rels"), QJ_ARR) ? qj_get(r, "rels") : qj_arr(A_));
    qj_set(o, "latest", qj_bool(A_, qj_gi(r, "id", 0) == head));
    qj_push(items, o);
  }
  qj *out = qj_obj(A_);
  qj_set(out, "total", qj_int(A_, total));
  qj_set(out, "releases", qj_int(A_, nrel));
  qj_set(out, "head", qj_int(A_, head));
  qj_set(out, "items", items);
  return out;
}

typedef struct {
  long long v, seq, op, g, s, p, o;
} erow;

static int key_cmp(const erow *a, const erow *b) {
  if (a->s != b->s) return a->s < b->s ? -1 : 1;
  if (a->p != b->p) return a->p < b->p ? -1 : 1;
  if (a->o != b->o) return a->o < b->o ? -1 : 1;
  if (a->g != b->g) return a->g < b->g ? -1 : 1;
  return 0;
}

static int full_cmp(const void *x, const void *y) {
  const erow *a = x, *b = y;
  int k = key_cmp(a, b);
  if (k) return k;
  if (a->v != b->v) return a->v < b->v ? -1 : 1;
  return a->seq < b->seq ? -1 : a->seq > b->seq;
}

static erow *to_rows(quadra_ctx *x, qj *rows, int *n) {
  *n = qj_len(rows);
  erow *e = quadra_zalloc(A_, ((size_t)*n + 1) * sizeof *e);
  for (int i = 0; i < *n; i++) {
    qj *r = rows->v[i];
    e[i] = (erow){qj_gi(r, "version", 0), qj_gi(r, "seq", 0), qj_gi(r, "op", 0), qj_gi(r, "g", 0), qj_gi(r, "s", 0), qj_gi(r, "p", 0), qj_gi(r, "o", 0)};
  }
  return e;
}

static erow *diff_rows(quadra_ctx *x, long long lo, long long hi, const char *gids, int haskey, erow key, long long n, int *cnt, int *more, erow *edge_out) {
  erow k0 = haskey ? key : (erow){0, 0, 0, -1, -1, -1, -1};
  const char *cols = "e.version, e.seq, e.op, e.g, e.s, e.p, e.o";
  qj *rows;
  int nr;
  erow *e;
  erow edge = {0};
  int has_edge = 0;
  if (hi - lo <= 64) {
    rows = Q(x, quadra_printf(A_, "select %s from version vs cross join lateral (select %s from edit_all e where e.version = vs.id and e.g = any($3::bigint[]) "
                                  "and (e.s, e.p, e.o, e.g) > ($4, $5, $6, $7) order by e.s, e.p, e.o, e.g, e.seq limit $8) e where vs.id > $1 and vs.id <= $2", cols, cols),
             quadra_i(x, lo), quadra_i(x, hi), gids, quadra_i(x, k0.s), quadra_i(x, k0.p), quadra_i(x, k0.o), quadra_i(x, k0.g), quadra_i(x, n));
    e = to_rows(x, rows, &nr);
    for (int i = 0; i < nr;) {
      int j = i, c = 0;
      erow mx = e[i];
      while (j < nr && e[j].v == e[i].v) {
        if (key_cmp(&e[j], &mx) > 0) mx = e[j];
        j++;
        c++;
      }
      if (c >= n && (!has_edge || key_cmp(&mx, &edge) < 0)) edge = mx, has_edge = 1;
      i = j;
    }
  } else {
    rows = Q(x, quadra_printf(A_, "select %s from edit_all e where (e.s, e.p, e.o, e.g) > ($4, $5, $6, $7) and e.version > $1 and e.version <= $2 "
                                  "and e.g = any($3::bigint[]) order by e.s, e.p, e.o, e.g, e.version, e.seq limit $8", cols),
             quadra_i(x, lo), quadra_i(x, hi), gids, quadra_i(x, k0.s), quadra_i(x, k0.p), quadra_i(x, k0.o), quadra_i(x, k0.g), quadra_i(x, n));
    e = to_rows(x, rows, &nr);
    if (nr >= n) edge = e[nr - 1], has_edge = 1;
  }
  if (!has_edge) {
    *cnt = nr;
    *more = 0;
    return e;
  }
  int kept = 0;
  erow mx = {0};
  for (int i = 0; i < nr; i++)
    if (key_cmp(&e[i], &edge) < 0) {
      if (!kept || key_cmp(&e[i], &mx) > 0) mx = e[i];
      e[kept++] = e[i];
    }
  *more = 1;
  if (kept) {
    *cnt = kept;
    *edge_out = mx;
    return e;
  }
  rows = Q(x, quadra_printf(A_, "select %s from edit_all e where e.s = $1 and e.p = $2 and e.o = $3 and e.g = $4 and e.version > $5 and e.version <= $6", cols),
           quadra_i(x, edge.s), quadra_i(x, edge.p), quadra_i(x, edge.o), quadra_i(x, edge.g), quadra_i(x, lo), quadra_i(x, hi));
  e = to_rows(x, rows, cnt);
  *edge_out = edge;
  return e;
}

typedef struct {
  erow k;
  long long op, v;
} fact;

static int net(quadra_ctx *x, erow *e, int n, fact **out, int *nout, int *cap) {
  qsort(e, (size_t)n, sizeof *e, full_cmp);
  for (int i = 0; i < n;) {
    int j = i;
    while (j < n && !key_cmp(&e[j], &e[i])) j++;
    if (e[i].op == e[j - 1].op) {
      if (*nout == *cap) {
        int nc = *cap ? *cap * 2 : 256;
        fact *nw = quadra_alloc(A_, sizeof *nw * (size_t)nc);
        if (*nout) memcpy(nw, *out, sizeof *nw * (size_t)*nout);
        *out = nw;
        *cap = nc;
      }
      (*out)[(*nout)++] = (fact){e[i], e[j - 1].op, e[j - 1].v};
    }
    i = j;
  }
  return 0;
}

qj *quadra_diff(quadra_ctx *x, long long a, long long b, const qj *person, const char *after, long long size) {
  long long lo = a < b ? a : b, hi = a < b ? b : a;
  const char *gids = quadra_pg_int_array(A_, quadra_readable_gids(x, person));
  erow key = {0};
  int haskey = 0;
  if (after && *after) {
    long long v[4];
    if (sscanf(after, "%lld.%lld.%lld.%lld", &v[0], &v[1], &v[2], &v[3]) == 4) {
      key.s = v[0], key.p = v[1], key.o = v[2], key.g = v[3];
      haskey = 1;
    }
  }
  if (size < 1) size = 1;
  if (size > 1000) size = 1000;
  fact *facts = 0;
  int nf = 0, cap = 0;
  long long scanned = 0;
  for (;;) {
    int cnt, more;
    erow edge;
    erow *e = diff_rows(x, lo, hi, gids, haskey, key, size, &cnt, &more, &edge);
    net(x, e, cnt, &facts, &nf, &cap);
    scanned += cnt;
    haskey = more;
    if (more) key = edge;
    if (!more || nf >= size || scanned >= 20000) break;
  }
  if (nf > size) {
    nf = (int)size;
    key = facts[nf - 1].k;
    haskey = 1;
  }
  qj *ids = qj_arr(A_);
  for (int i = 0; i < nf; i++) {
    qj_push(ids, qj_int(A_, facts[i].k.s));
    qj_push(ids, qj_int(A_, facts[i].k.p));
    qj_push(ids, qj_int(A_, facts[i].k.o));
  }
  qj *nt = qj_obj(A_), *r;
  if (nf) QJ_EACH(i, r, Q(x, "select u as id, sp_ntid(u) as nt from unnest($1::bigint[]) u", quadra_pg_int_array(A_, ids))) qj_set(nt, quadra_i(x, qj_gi(r, "id", 0)), qj_get(r, "nt"));
  qj *items = qj_arr(A_);
  for (int i = 0; i < nf; i++) {
    const char *s = qj_gs(nt, quadra_i(x, facts[i].k.s)), *p = qj_gs(nt, quadra_i(x, facts[i].k.p)), *o = qj_gs(nt, quadra_i(x, facts[i].k.o));
    qj *it = qj_obj(A_);
    qj_set(it, "op", qj_str(A_, facts[i].op == 1 ? "+" : "-"));
    qj_set(it, "s", qj_str(A_, quadra_cfg_short(x->app->cfg, A_, s)));
    qj_set(it, "p", qj_str(A_, quadra_cfg_short(x->app->cfg, A_, p)));
    qj_set(it, "o", qj_str(A_, quadra_cfg_short(x->app->cfg, A_, o)));
    qj_set(it, "s_iri", qj_str(A_, s && s[0] == '<' ? quadra_iri_of(A_, s) : s));
    qj_set(it, "version", qj_int(A_, facts[i].v));
    qj_push(items, it);
  }
  qj *out = qj_obj(A_);
  qj_set(out, "from", qj_int(A_, lo));
  qj_set(out, "to", qj_int(A_, hi));
  qj_set(out, "items", items);
  qj_set(out, "next", haskey ? qj_strf(A_, "%lld.%lld.%lld.%lld", key.s, key.p, key.o, key.g) : qj_null(A_));
  return out;
}

qj *quadra_diff_count(quadra_ctx *x, long long a, long long b, const qj *person) {
  long long lo = a < b ? a : b, hi = a < b ? b : a, adds = 0, rets = 0, scanned = 0, cap = 10000;
  const char *gids = quadra_pg_int_array(A_, quadra_readable_gids(x, person));
  erow key = {0};
  int haskey = 0;
  for (;;) {
    int cnt, more;
    erow edge;
    erow *e = diff_rows(x, lo, hi, gids, haskey, key, 5000, &cnt, &more, &edge);
    fact *f = 0;
    int nf = 0, fc = 0;
    net(x, e, cnt, &f, &nf, &fc);
    for (int i = 0; i < nf; i++) {
      if (f[i].op == 1) adds++;
      else rets++;
    }
    scanned += cnt;
    haskey = more;
    if (more) key = edge;
    if (!more || adds + rets > cap || scanned >= 200000) break;
  }
  qj *out = qj_obj(A_);
  qj_set(out, "from", qj_int(A_, lo));
  qj_set(out, "to", qj_int(A_, hi));
  qj_set(out, "adds", qj_int(A_, adds));
  qj_set(out, "retires", qj_int(A_, rets));
  qj_set(out, "capped", qj_bool(A_, haskey));
  qj_set(out, "cap", qj_int(A_, cap));
  return out;
}
