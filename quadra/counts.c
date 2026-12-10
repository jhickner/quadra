#include "counts.h"

#include <string.h>

#include "endpoint.h"
#include "ix.h"

#define W3 "'http://www.w3.org/'"
#define SMALL "'{1,2,3,6,8,9,10}'::smallint[]"
#define PEEKMAX 500

static void *build_loop(void *arg) {
  quadra_app *app = arg;
  quadra_ctx c, *x = &c;
  quadra_ctx_init(x, app);
  jmp_buf jb;
  x->jb = &jb;
  if (setjmp(jb)) quadra_log(QUADRA_WARN, "count tables build failed: %s", x->err.msg);
  else if (!qj_gb(Q10(x, "select ready from cnt_state where id = 1"), "ready")) {
    double t0 = quadra_now_ms();
    quadra_begin(x);
    qj *r = Q10(x, "select cnt_build() as n");
    quadra_commit(x);
    quadra_log(QUADRA_INFO, "count tables built %lld rows %.0fms", qj_gi(r, "n", 0), quadra_now_ms() - t0);
    quadra_qcache_clear(app);
  }
  quadra_ctx_free(x);
  return 0;
}

void quadra_counts_start(quadra_app *app) {
  if (!app->ix.bg || app->cnt.running) return;
  app->cnt.running = 1;
  pthread_create(&app->cnt.th, 0, build_loop, app);
}

void quadra_counts_stop(quadra_app *app) {
  if (!app->cnt.running) return;
  pthread_join(app->cnt.th, 0);
  app->cnt.running = 0;
}

int quadra_counts_ready(quadra_ctx *x) { return qj_gb(Q10(x, "select ready from cnt_state where id = 1"), "ready"); }

typedef struct {
  char s;
  const char *arr;
  int dup;
} vis;

static vis pick_sql(quadra_ctx *x, const char *vs);

static vis pick(quadra_ctx *x, const qj *person) {
  quadra_sync_graphs(x);
  quadra_sync_graph_meta(x);
  const char *vs = quadra_vis_sql(x, person);
  char h[65];
  const char *kt = quadra_printf(A_, "cntvis\x1f%lld\x1f%s", quadra_head(x), vs);
  quadra_sha256_hex(kt, strlen(kt), h);
  const char *key = quadra_printf(A_, "cntvis:%s", h);
  qj *c = quadra_qcache_get(x->app, key, A_);
  if (c) return (vis){qj_gs(c, "s")[0], qj_gs(c, "arr"), qj_gb(c, "dup")};
  vis v = pick_sql(x, vs);
  if (strlen(v.arr) < 65536) {
    c = qj_obj(A_);
    qj_set(c, "s", qj_strf(A_, "%c", v.s));
    qj_set(c, "arr", qj_str(A_, v.arr));
    qj_set(c, "dup", qj_bool(A_, v.dup));
    quadra_qcache_put(x->app, key, c);
  }
  return v;
}

static vis pick_sql(quadra_ctx *x, const char *vs) {
  qj *r = Q10(x, quadra_printf(A_,
                               "select coalesce(array_agg(id) filter (where not v), '{}')::text as inv, (array[0::bigint] || coalesce(array_agg(id) filter (where v), '{}'))::text as vis, "
                               "count(*) filter (where not v) as ni, count(*) as n, exists (select 1 from cnt_dup) as dup from (select g.id, g.id in (%s) as v from graph g where g.retired_in = 9223372036854775807) z",
                               vs));
  long long ni = qj_gi(r, "ni", 0), n = qj_gi(r, "n", 0);
  int dup = qj_gb(r, "dup");
  if (!ni) return (vis){'A', "{}", dup};
  if (ni * 2 <= n) return (vis){'S', quadra_strdup(A_, qj_gs(r, "inv")), dup};
  return (vis){'V', quadra_strdup(A_, qj_gs(r, "vis")), dup};
}

typedef struct {
  char s;
  const char *g, *inv, *vc;
} cvis;

static cvis cpick(quadra_ctx *x, const qj *person) {
  quadra_sync_graphs(x);
  quadra_sync_graph_meta(x);
  const char *vs = quadra_vis_sql(x, person);
  char h[65];
  const char *kt = quadra_printf(A_, "cntcls\x1f%lld\x1f%s", quadra_head(x), vs);
  quadra_sha256_hex(kt, strlen(kt), h);
  const char *key = quadra_printf(A_, "cntcls:%s", h);
  qj *c = quadra_qcache_get(x->app, key, A_);
  if (c) return (cvis){qj_gs(c, "s")[0], qj_gs(c, "g"), qj_gs(c, "inv"), qj_gs(c, "vc")};
  qj *r = Q10(x, quadra_printf(A_,
                               "with gv as materialized (select gc.g, gc.c, gc.n, gc.g in (%s) as v from cnt_gc gc where gc.n > 0), cl as materialized (select c, bool_or(v) as av from gv group by c), "
                               "vc as (select coalesce(array_agg(c order by c), '{}') as a from cl where av), r as materialized (select gv.g, gv.n from gv join cl using (c) where cl.av and not gv.v), "
                               "t as (select (select count(*) from gv where not v) as ni, (select coalesce(sum(n), 0) from r) as nr, (select coalesce(sum(n), 0) from gv where v) as nv) "
                               "select t.ni, t.nr, t.nv, (select a::text from vc) as vc, (select coalesce(array_agg(id order by id), '{}')::text from cnt_cs where not (cs && (select a from vc))) as inv, "
                               "case when t.nr = 0 then '{}' when t.nr <= t.nv then (select array_agg(g order by g)::text from r) else (select array_agg(g order by g)::text from gv where v) end as g from t",
                               vs));
  long long ni = qj_gi(r, "ni", 0), nr = qj_gi(r, "nr", 0), nv = qj_gi(r, "nv", 0);
  cvis v = {!ni ? 'A' : !nr ? 'M' : nr <= nv ? 'C' : 'V', quadra_strdup(A_, qj_gs(r, "g")), quadra_strdup(A_, qj_gs(r, "inv")), quadra_strdup(A_, qj_gs(r, "vc"))};
  if (strlen(v.g) < 65536) {
    c = qj_obj(A_);
    qj_set(c, "s", qj_strf(A_, "%c", v.s));
    qj_set(c, "g", qj_str(A_, v.g));
    qj_set(c, "inv", qj_str(A_, v.inv));
    qj_set(c, "vc", qj_str(A_, v.vc));
    quadra_qcache_put(x->app, key, c);
  }
  return v;
}

#define PV "pv as (select $1::bigint[] as g, $7::integer[] as inv, $8::integer[] as vc, $9::smallint[] as qk, $10::bigint[] as qx, $11::bigint[] as qn), "
#define QR "unnest($9::smallint[], $10::bigint[], $11::bigint[])"

static const char *quads(quadra_ctx *x, const char *k) {
  return quadra_printf(A_,
                       "select ck.k, ck.x, count(*) as n from (select distinct s, p, o from quad_head where g = any($1::bigint[])) z cross join lateral cnt_keys(z.s, z.p, z.o) ck "
                       "where ck.k = any(%s) group by 1, 2",
                       k);
}

static const char *corr(quadra_ctx *x, const char *k) {
  return quadra_printf(A_,
                       "with rq as materialized (select distinct s, p, o from quad_head where g = any($1::bigint[])), "
                       "vq as materialized (select distinct rq.s, rq.p, rq.o from rq join cnt_dup u on u.s = rq.s and u.p = rq.p and u.o = rq.o "
                       "join quad_head h on h.s = rq.s and h.p = rq.p and h.o = rq.o join cnt_gc gc on gc.g = h.g where gc.c = any($2::integer[]) and h.g not in (select unnest($1::bigint[]))), "
                       "z as (select s, p, o from rq except all select s, p, o from vq) "
                       "select ck.k, ck.x, count(*) as n from z cross join lateral cnt_keys(z.s, z.p, z.o) ck where ck.k = any(%s) group by 1, 2",
                       k);
}

static void pre(quadra_ctx *x, cvis v, quadra_params *p) {
  if (v.s != 'C' && v.s != 'V') return;
  char h[65];
  const char *kt = quadra_printf(A_, "cntpre\x1f%lld\x1f%c\x1f%s\x1f%s", quadra_head(x), v.s, v.g, v.vc);
  quadra_sha256_hex(kt, strlen(kt), h);
  const char *key = quadra_printf(A_, "cntpre:%s", h);
  qj *r = quadra_qcache_get(x->app, key, A_);
  if (!r) {
    const char *k = "'{1,2,3,4,5,6,8,9,10}'::smallint[]";
    const char *sql = quadra_printf(A_, "with z as (%s) select coalesce(array_agg(k), '{}')::text as k, coalesce(array_agg(x), '{}')::text as x, coalesce(array_agg(n), '{}')::text as n from z",
                                    v.s == 'C' ? corr(x, k) : quads(x, k));
    r = v.s == 'C' ? Q1(x, sql, v.g, v.vc) : Q1(x, sql, v.g);
    quadra_qcache_put(x->app, key, r);
  }
  p->v[8] = quadra_strdup(A_, qj_gs(r, "k"));
  p->v[9] = quadra_strdup(A_, qj_gs(r, "x"));
  p->v[10] = quadra_strdup(A_, qj_gs(r, "n"));
}

static const char *adj(quadra_ctx *x, cvis v, const char *k) {
  if (v.s == 'A') return quadra_printf(A_, "select k, x, n, kind, lex from cnt_all where k = any(%s)", k);
  if (v.s == 'V') return quadra_printf(A_, "select q.k, q.x, q.n, a.kind, a.lex from " QR " as q(k, x, n) join cnt_all a on a.k = q.k and a.x = q.x where q.k = any(%s)", k);
  return quadra_printf(A_,
                       "select a.k, a.x, a.n - coalesce(s.n, 0) - coalesce(c.n, 0) as n, a.kind, a.lex from cnt_all a left join (select k, x, sum(n) as n from cnt_s where cs = any($7::integer[]) and k = any(%s) "
                       "group by 1, 2) s on s.k = a.k and s.x = a.x left join " QR " as c(k, x, n) on c.k = a.k and c.x = a.x where a.k = any(%s)",
                       k, k);
}

static const char *filt(quadra_ctx *x, const char *lex, const char *kind) {
  return quadra_printf(A_, "($2 = '' or (%s <> 2 and starts_with(%s, $2))) and ($3 = '' or (%s <> 2 and strpos(lower(%s), $3) > 0))", kind, lex, kind, lex);
}

static const char *page_sql(quadra_ctx *x, const char *s, const char *ord) {
  return quadra_printf(A_,
                       "s as (%s), r as (select sec, x, n, row_number() over (partition by sec order by %s) as rn from s) "
                       "select sec, count(*) as total, null::text as nt, null::bigint as n, 0::bigint as rn from s group by sec "
                       "union all select sec, null, sp_ntid(x), n::bigint, rn from r where ($6 = '' and rn <= $4::bigint) or (sec = $6 and rn > $5::bigint and rn <= $5::bigint + $4::bigint) order by 1, 5",
                       s, ord);
}

static qj *small(quadra_ctx *x, cvis v, const quadra_params *p, int unused) {
  const char *f = filt(x, "lex", "mk"), *s;
  if (unused)
    s = quadra_printf(A_,
                      "select 'classes' as sec, x, lex, 0::numeric as n from c where n8 > 0 and n1 <= 0 and %s "
                      "union all select 'properties', x, lex, 0 from c where n9 > 0 and n6 <= 0 and %s "
                      "union all select 'predicates', x, lex, 0 from c where n10 > 0 and n6 <= 0 and %s",
                      f, f, f);
  else
    s = quadra_printf(A_,
                      "select 'classes' as sec, x, lex, n1 as n from c where (n8 > 0 or (n1 > 0 and not starts_with(lex, " W3 "))) and %s "
                      "union all select 'properties', x, lex, n2 from c where n2 > 0 and not starts_with(lex, " W3 ") and %s "
                      "union all select 'predicates', x, lex, n3 from c where n3 > 0 and not starts_with(lex, " W3 ") and %s",
                      f, f, f);
  quadra_buf b = {0};
  quadra_buf_printf(&b, "with " PV "a as (%s), c as materialized (select a.x, a.kind as mk, a.lex", adj(x, v, SMALL));
  static const int ks[] = {1, 2, 3, 6, 8, 9, 10};
  for (int i = 0; i < 7; i++) quadra_buf_printf(&b, ", coalesce(sum(a.n) filter (where a.k = %d), 0) as n%d", ks[i], ks[i]);
  quadra_buf_printf(&b, " from a group by a.x, a.kind, a.lex), %s", page_sql(x, s, unused ? "lex collate \"C\"" : "n desc, lex collate \"C\""));
  return quadra_qp(x, quadra_buf_take(&b, A_), p);
}

static qj *indiv(quadra_ctx *x, cvis v, const quadra_params *p) {
  if (v.s == 'V') {
    const char *s = quadra_printf(A_, "select 'individuals' as sec, c.x, m.lex, c.n4 as n from c join term m on m.id = c.x where c.n5 > 0 and %s", filt(x, "m.lex", "m.kind"));
    return quadra_qp(x,
                     quadra_printf(A_,
                                   "with " PV "a as (%s), c as materialized (select x, coalesce(sum(n) filter (where k = 4), 0) as n4, coalesce(sum(n) filter (where k = 5), 0) as n5 "
                                   "from a group by x), %s",
                                   adj(x, v, "'{4,5}'::smallint[]"), page_sql(x, s, "n desc, lex collate \"C\"")),
                     p);
  }
  const char *dk = "select x, -sum(n) as d from (select x, n from cnt_s where cs = any($7::integer[]) and k = %d union all select x, n from cr where k = %d) z group by x";
  const char *i5 = quadra_printf(A_, dk, 5, 5), *i4 = quadra_printf(A_, dk, 4, 4);
  const char *pr = "exists (select 1 from cnt_all b left join i5 on i5.x = b.x where b.k = 5 and b.x = %s and b.n + coalesce(i5.d, 0) > 0)";
  const char *fa = filt(x, "a.lex", "a.kind");
  return quadra_qp(
      x,
      quadra_printf(A_,
                    "with " PV "cr as materialized (select * from " QR " as c(k, x, n) where k in (4, 5)), i5 as materialized (%s), i4 as materialized (%s), "
                    "ex as (select a.x, a.n + i4.d as n, a.lex from i4 join cnt_all a on a.k = 4 and a.x = i4.x where a.n + i4.d > 0 and %s and %s), "
                    "un as (select a.x, a.n, a.lex from cnt_all a where a.k = 4 and a.n > 0 and not exists (select 1 from i4 where i4.x = a.x) and %s and %s "
                    "order by a.n desc, a.lex collate \"C\" limit (case when $6 = '' or $6 = 'individuals' then $5::bigint + $4::bigint else 0 end)), "
                    "pg as (select x, n from (select * from un union all select * from ex) z order by n desc, lex collate \"C\" offset (case when $6 = '' then 0 else $5::bigint end) "
                    "limit (case when $6 = '' or $6 = 'individuals' then $4::bigint else 0 end)) "
                    "select 'individuals' as sec, (case when $2 = '' and $3 = '' then (select coalesce(sum(n), 0) from cnt_tot where k = 5) else (select count(*) from cnt_all a where a.k = 5 and a.n > 0 and %s) end) - (select count(*) from i5 join cnt_all a on a.k = 5 and a.x = i5.x "
                    "where a.n > 0 and a.n + i5.d <= 0 and %s) as total, null::text as nt, null::bigint as n "
                    "union all select 'individuals', null, sp_ntid(x), n::bigint from pg",
                    i5, i4, quadra_printf(A_, pr, "a.x"), fa, quadra_printf(A_, pr, "a.x"), fa, fa, fa),
      p);
}

static const char *const SECS[] = {"classes", "individuals", "properties", "predicates", 0};

qj *quadra_counts_catalog(quadra_ctx *x, const quadra_cnt_opts *o, const qj *person, long long version) {
  qj *out = qj_obj(A_);
  long long head = quadra_head(x);
  if ((version >= 0 && version != head) || !quadra_counts_ready(x)) {
    qj_set(out, "ready", qj_bool(A_, 0));
    return out;
  }
  double t0 = quadra_now_ms();
  cvis v = cpick(x, person);
  long long size = o->size < 1 ? 1 : o->size > PEEKMAX ? PEEKMAX : o->size, off = o->off < 0 ? 0 : o->off;
  const char *sec = o->section ? o->section : "";
  if (!*sec) off = 0;
  char *q = quadra_strdup(A_, o->q ? o->q : "");
  for (char *s = q; *s; s++)
    if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32);
  quadra_buf k = {0};
  quadra_buf_printf(&k, "cnt%c%lld%c%c%c%s%c%s%c%s%c%s%c%d%c%lld%c%lld", 0, head, 0, v.s, 0, quadra_printf(A_, "%s|%s|%s", v.g, v.inv, v.vc), 0, o->ns ? o->ns : "", 0, q, 0, sec, 0, o->unused, 0, off, 0, size);
  char h[65];
  quadra_sha256_hex(k.p, k.n, h);
  quadra_buf_free(&k);
  const char *key = quadra_printf(A_, "cnt:%s", h);
  qj *hit = quadra_qcache_get(x->app, key, A_);
  if (hit) return hit;
  quadra_params p = {.a = A_};
  quadra_param(&p, v.g);
  quadra_param(&p, o->ns ? o->ns : "");
  quadra_param(&p, q);
  quadra_param(&p, quadra_i(x, size));
  quadra_param(&p, quadra_i(x, off));
  quadra_param(&p, sec);
  quadra_param(&p, v.inv);
  quadra_param(&p, v.vc);
  quadra_param(&p, "{}");
  quadra_param(&p, "{}");
  quadra_param(&p, "{}");
  pre(x, v, &p);
  qj *rows = qj_arr(A_), *r;
  QJ_EACH(i, r, small(x, v, &p, o->unused)) qj_push(rows, r);
  if (!o->unused) QJ_EACH(i, r, indiv(x, v, &p)) qj_push(rows, r);
  qj *iris = qj_arr(A_);
  QJ_EACH(i, r, rows) if (qj_gs(r, "nt") && qj_gs(r, "nt")[0] == '<') qj_push(iris, qj_str(A_, quadra_iri_of(A_, qj_gs(r, "nt"))));
  qj *lab = quadra_labels(x, iris), *counts = qj_obj(A_), *lists = qj_obj(A_);
  for (int i = 0; SECS[i]; i++) {
    qj_set(counts, SECS[i], qj_int(A_, 0));
    qj_set(lists, SECS[i], qj_arr(A_));
  }
  QJ_EACH(i, r, rows) {
    const char *s = qj_gs(r, "sec");
    if (!s || !qj_get(counts, s)) continue;
    if (!qj_gs(r, "nt")) {
      qj_set(counts, s, qj_int(A_, qj_gi(r, "total", 0)));
      continue;
    }
    qj *row = qj_arr(A_), *n = qj_obj(A_);
    qj_push(row, quadra_term_view(x, qj_gs(r, "nt"), lab));
    qj_set(n, "kind", qj_str(A_, "literal"));
    qj_set(n, "value", qj_str(A_, quadra_i(x, qj_gi(r, "n", 0))));
    qj_push(row, n);
    qj_push(qj_get(lists, s), row);
  }
  qj_set(out, "ready", qj_bool(A_, 1));
  qj_set(out, "version", qj_int(A_, head));
  qj_set(out, "counts", counts);
  qj_set(out, "rows", lists);
  qj_set(out, "via", qj_str(A_, v.s == 'A' ? "all" : v.s == 'M' ? "minus" : v.s == 'C' ? "cut" : "sum"));
  qj_set(out, "ms", qj_int(A_, (long long)(quadra_now_ms() - t0 + 0.5)));
  quadra_qcache_put(x->app, key, out);
  return out;
}

qj *quadra_counts_node(quadra_ctx *x, long long t, const qj *person) {
  if (!quadra_counts_ready(x)) return 0;
  vis v = pick(x, person);
  quadra_params p = {.a = A_};
  quadra_param(&p, v.arr);
  quadra_param(&p, quadra_i(x, t));
  const char *gs = v.s == 'A' ? "select p, d, n from nb_all where t = $2::bigint and cardinality($1::bigint[]) >= 0"
                   : v.s == 'S' ? "select a.p, a.d, a.n - coalesce(s.n, 0) as n from nb_all a left join (select p, d, sum(n) as n from nb_g where t = $2::bigint and g = any($1::bigint[]) "
                                  "group by 1, 2) s on s.p = a.p and s.d = a.d where a.t = $2::bigint"
                                : "select p, d, sum(n) as n from nb_g where t = $2::bigint and g = any($1::bigint[]) group by 1, 2";
  const char *vc = v.s == 'A' ? "cardinality($1::bigint[]) >= 0" : v.s == 'S' ? "h.g <> all($1::bigint[])" : "h.g = any($1::bigint[])";
  const char *cr = v.dup ? quadra_printf(A_,
                                         "select e.p, e.d, sum(z.c - 1) as n from (select h.s, h.p, h.o, count(*) as c from cnt_dup u join quad_head h on h.s = u.s and h.p = u.p and h.o = u.o "
                                         "where (u.s = $2::bigint or u.o = $2::bigint) and %s group by 1, 2, 3 having count(*) > 1) z cross join lateral nb_keys(z.s, z.p, z.o) e "
                                         "where e.t = $2::bigint group by 1, 2",
                                         vc)
                         : "select 0::bigint as p, 0::smallint as d, 0::numeric as n where false";
  qj *rows = quadra_qp(x,
                       quadra_printf(A_,
                                     "with r as (%s), c as (%s) select sp_ntid(r.p) as p, case when r.d = 0 then 'out' else 'in' end as d, (r.n - coalesce(c.n, 0))::bigint as n, r.n::bigint as raw "
                                     "from r left join c on c.p = r.p and c.d = r.d where r.n > 0",
                                     gs, cr),
                       &p);
  const char *gv = v.s == 'A' ? "cardinality($1::bigint[]) >= 0" : v.s == 'S' ? "g <> all($1::bigint[])" : "g = any($1::bigint[])";
  qj *graphs = quadra_qp(x,
                         quadra_printf(A_,
                                       "select sp_ntid(z.g) as g, z.n, (select m.key from graph_meta m where m.gid = z.g limit 1) as gk from (select g, sum(n)::bigint as n from nb_g "
                                       "where t = $2::bigint and g <> 0 and %s group by g having sum(n) > 0 order by 2 desc, g limit 2000) z order by z.n desc, z.g",
                                       gv),
                         &p);
  long long raw = 0;
  qj *r;
  QJ_EACH(i, r, rows) raw += qj_gi(r, "raw", 0);
  qj *o = qj_obj(A_);
  qj_set(o, "groups", rows);
  qj_set(o, "graphs", graphs);
  qj_set(o, "raw", qj_int(A_, raw));
  return o;
}
