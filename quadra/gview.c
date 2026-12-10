#include "gview.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "counts.h"
#include "endpoint.h"
#include "ix.h"
#include "store.h"
#include "terms.h"

#define CFG (x->app->cfg)
#define GV_RAW 200000
#define GV_DEGCAP 2000
#define GV_LIST 20000
#define GV_DEG 10000
#define GV_FRONT 20000
#define GV_RRAW 50000
#define GV_RFRONT 5000
#define GV_UCAP 1000000
#define GV_TYPE "http://www.w3.org/1999/02/22-rdf-syntax-ns#type"
#define GV_LABEL "http://www.w3.org/2000/01/rdf-schema#label"

static const char *S_(const char *s) { return s ? s : ""; }

static const char *vis_gids(quadra_ctx *x, const qj *person) { return quadra_vis_in(x, person); }

static const char *id_array(quadra_ctx *x, const qj *iris) {
  qj *ids = qj_arr(A_), *i;
  if (qj_len(iris)) QJ_EACH(k, i, quadra_tids_of(x, iris)) if (qj_i(i) >= 0) qj_push(ids, i);
  return quadra_pg_int_array(A_, ids);
}

static const char *edges(quadra_ctx *x, const char *src, const char *at, const char *g, const char *ty, const char *dir, const char *pred) {
  int out = !dir || strcmp(dir, "in"), in = !dir || strcmp(dir, "out");
  const char *pf = pred ? quadra_printf(A_, " and q.p = %s", pred) : "";
  quadra_buf b = {0};
  if (out)
    quadra_buf_printf(&b, "(select q.p, 'out'::text as d, q.o as x, q.g from %s q join term k on k.id = q.o where q.s %s and q.g in %s and q.p <> %s and k.kind = 1%s)",
                      src, at, g, ty, pf);
  if (out && in) quadra_buf_put(&b, " union all ");
  if (in) quadra_buf_printf(&b, "(select q.p, 'in'::text as d, q.s as x, q.g from %s q where q.o %s and q.g in %s%s)", src, at, g, pf);
  return quadra_buf_take(&b, A_);
}

static const char *ckey(quadra_ctx *x, const char *kind, const char *g, long long v, const char *args) {
  quadra_buf k = {0};
  quadra_buf_printf(&k, "gv:%s%c%s%c%lld%c%lld%c%s", kind, 0, g, 0, v, 0, quadra_head(x), 0, args);
  char h[65];
  quadra_sha256_hex(k.p, k.n, h);
  quadra_buf_free(&k);
  return quadra_printf(A_, "gv:%s", h);
}

static const char *join_list(quadra_ctx *x, const qj *l) {
  quadra_buf b = {0};
  qj *i;
  QJ_EACH(k, i, l) quadra_buf_printf(&b, "%s\x1f", qj_s(i) ? qj_s(i) : "");
  return b.n ? quadra_buf_take(&b, A_) : "";
}

static void push_iri(quadra_ctx *x, qj *iris, const char *nt) {
  if (nt && nt[0] == '<') qj_push(iris, qj_str(A_, quadra_iri_of(A_, nt)));
}

typedef struct {
  const char *p, *d, *cls;
  long long n, cn;
} grp;

static int grp_cmp(const void *a, const void *b) {
  const grp *x = a, *y = b;
  if (x->n != y->n) return x->n > y->n ? -1 : 1;
  int c = strcmp(x->p, y->p);
  return c ? c : strcmp(x->d, y->d);
}

typedef struct {
  const char *k;
  const char *gk;
  long long n;
} cnt;

static int cnt_cmp(const void *a, const void *b) {
  const cnt *x = a, *y = b;
  if (x->n != y->n) return x->n > y->n ? -1 : 1;
  return strcmp(x->k, y->k);
}

static qj *empty_node(quadra_ctx *x, const char *iri) {
  qj *o = qj_obj(A_);
  qj_set(o, "iri", iri ? qj_str(A_, iri) : qj_null(A_));
  qj_set(o, "label", qj_null(A_));
  qj_set(o, "qname", iri ? qj_str(A_, quadra_cfg_qname(CFG, A_, iri) ? quadra_cfg_qname(CFG, A_, iri) : iri) : qj_null(A_));
  qj_set(o, "props", qj_arr(A_));
  qj_set(o, "groups", qj_arr(A_));
  qj_set(o, "classes", qj_arr(A_));
  qj_set(o, "graphs", qj_arr(A_));
  qj_set(o, "home", qj_str(A_, ""));
  qj_set(o, "home_key", qj_null(A_));
  qj_set(o, "hop1", qj_int(A_, 0));
  qj_set(o, "capped", qj_bool(A_, 0));
  qj_set(o, "uses", qj_bool(A_, 0));
  return o;
}

static qj *gv_row(quadra_ctx *x, const char *k, const char *a, const char *d, const char *b, long long n, const char *gk) {
  qj *r = qj_obj(A_);
  qj_set(r, "k", qj_str(A_, k));
  qj_set(r, "a", a ? qj_str(A_, a) : qj_null(A_));
  qj_set(r, "d", d ? qj_str(A_, d) : qj_null(A_));
  qj_set(r, "b", b ? qj_str(A_, b) : qj_null(A_));
  qj_set(r, "n", qj_int(A_, n));
  qj_set(r, "gk", gk ? qj_str(A_, gk) : qj_null(A_));
  return r;
}

static qj *gv_base(quadra_ctx *x, long long t, long long ty, const char *g, const qj *person, long long v) {
  const char *src = quadra_qsrc(x, v);
  qj *deg = v < 0 || v == quadra_head(x) ? quadra_counts_node(x, t, person) : 0;
  long long raw = deg ? qj_gi(deg, "raw", 0) : -1;
  int big = raw > GV_DEGCAP;
  quadra_params p = {.a = A_};
  const char *pt = quadra_param(&p, quadra_i(x, t)), *pty = quadra_param(&p, quadra_i(x, ty));
  qj *rows = quadra_qp(
      x,
      quadra_printf(
          A_,
          "with e as materialized (select z.p, z.d, z.x, z.g from (%s) z limit %d), "
          "t as materialized (select u.x, c.o as c from (select distinct x from e) u join %s c on c.s = u.x and c.p = %s and c.g in %s) "
          "select y.k, sp_ntid(y.a) as a, y.d, sp_ntid(y.b) as b, y.n, (select m.key from graph_meta m where y.k = 'g' and m.gid = y.b limit 1) as gk from ("
          "select 'p'::text as k, e.p as a, e.d, null::bigint as b, count(distinct e.x) as n from e group by e.p, e.d "
          "union all select 'c', e.p, e.d, t.c, count(distinct e.x) from e join t on t.x = e.x group by e.p, e.d, t.c "
          "union all select 'k', null, null, t.c, count(distinct t.x) from t group by t.c "
          "union all select 'g', null, null, e.g, count(*) from e where e.g <> 0 group by e.g "
          "union all select 'n', null, null, null, count(distinct e.x) from e "
          "union all select 'r', null, null, null, count(*) from e) y",
          edges(x, src, quadra_printf(A_, "= %s", pt), g, pty, 0, 0), big ? GV_DEGCAP : GV_RAW + 1, src, pty, g),
      &p);
  qj *base = qj_obj(A_);
  int capped = 0;
  if (big) {
    qj *out = qj_arr(A_), *r;
    long long hop = 0, gmax = 0;
    QJ_EACH(i, r, rows) if (!strcmp(S_(qj_gs(r, "k")), "n")) hop = qj_gi(r, "n", 0);
    qj *gs = qj_get(deg, "groups");
    QJ_EACH(i, r, gs) {
      qj_push(out, gv_row(x, "p", qj_gs(r, "p"), qj_gs(r, "d"), 0, qj_gi(r, "n", 0), 0));
      if (qj_gi(r, "n", 0) > gmax) gmax = qj_gi(r, "n", 0);
    }
    capped = qj_len(gs) > 1;
    long long all = capped ? (hop > gmax ? hop : gmax) : gmax;
    QJ_EACH(i, r, rows) {
      const char *k = S_(qj_gs(r, "k"));
      if (!strcmp(k, "c")) qj_push(out, r);
      else if (!strcmp(k, "k")) qj_push(out, gv_row(x, "k", 0, 0, qj_gs(r, "b"), hop ? (long long)((double)qj_gi(r, "n", 0) * (double)all / (double)hop + 0.5) : 0, 0));
    }
    QJ_EACH(i, r, qj_get(deg, "graphs")) qj_push(out, gv_row(x, "g", 0, 0, qj_gs(r, "g"), qj_gi(r, "n", 0), qj_gs(r, "gk")));
    qj_push(out, gv_row(x, "n", 0, 0, 0, all, 0));
    qj_push(out, gv_row(x, "r", 0, 0, 0, raw, 0));
    rows = out;
  } else {
    qj *r;
    QJ_EACH(i, r, rows) if (!strcmp(S_(qj_gs(r, "k")), "r")) capped = qj_gi(r, "n", 0) > GV_RAW;
  }
  qj_set(base, "rows", rows);
  qj_set(base, "capped", qj_bool(A_, capped));
  qj_set(base, "sampled", qj_bool(A_, big));
  quadra_params p2 = {.a = A_};
  const char *qt = quadra_param(&p2, quadra_i(x, t)), *qty = quadra_param(&p2, quadra_i(x, ty));
  qj_set(base, "props", quadra_qp(x,
                                  quadra_printf(A_,
                                                "select sp_ntid(z.p) as p, sp_ntid(z.o) as o from (select distinct q.p, q.o from %s q join term k on k.id = q.o "
                                                "where q.s = %s and q.g in %s and (k.kind = 3 or q.p = %s)) z join term pt on pt.id = z.p join term ot on ot.id = z.o "
                                                "order by pt.lex collate \"C\", ot.lex collate \"C\" limit 60",
                                                src, qt, g, qty),
                                  &p2));
  quadra_params p3 = {.a = A_};
  qj_set(base, "home", quadra_qp(x,
                                 quadra_printf(A_,
                                               "select sp_ntid(q.g) as g, (select m.key from graph_meta m where m.gid = q.g limit 1) as gk from %s q where q.s = %s and q.g in %s and q.g <> 0 group by q.g order by count(*) desc, q.g limit 1",
                                               src, quadra_param(&p3, quadra_i(x, t)), g),
                                 &p3));
  quadra_params p4 = {.a = A_};
  qj *uz = quadra_qp(x, quadra_printf(A_, "select exists (select 1 from %s q where q.p = %s and q.g in %s) as u", src, quadra_param(&p4, quadra_i(x, t)), g), &p4);
  qj_set(base, "uses", qj_bool(A_, qj_len(uz) && qj_gb(qj_at(uz, 0), "u")));
  return base;
}

static qj *gv_minus_ex(quadra_ctx *x, qj *rows, long long t, long long ty, const char *g, long long v, const qj *ex) {
  const char *ids = id_array(x, ex);
  if (!strcmp(ids, "{}")) return rows;
  const char *src = quadra_qsrc(x, v);
  quadra_params p = {.a = A_};
  const char *pt = quadra_param(&p, quadra_i(x, t)), *pty = quadra_param(&p, quadra_i(x, ty)), *pex = quadra_param(&p, ids);
  qj *hits = quadra_qp(x,
                       quadra_printf(A_,
                                     "select sp_ntid(e.p) as p, e.d, e.x::text as x, sp_ntid(c.o) as c from (select distinct w.p, w.d, w.x from (%s) w where w.x = any(%s::bigint[])) e "
                                     "left join lateral (select distinct c.o from %s c where c.s = e.x and c.p = %s and c.g in %s) c on true",
                                     edges(x, src, quadra_printf(A_, "= %s", pt), g, pty, 0, 0), pex, src, pty, g),
                       &p);
  qj *seen = qj_obj(A_), *out = qj_arr(A_), *h, *r;
  QJ_EACH(i, h, hits) {
    const char *pk = quadra_printf(A_, "p\x1f%s\x1f%s\x1f%s", S_(qj_gs(h, "p")), S_(qj_gs(h, "d")), S_(qj_gs(h, "x")));
    if (!qj_get(seen, pk)) {
      qj_set(seen, pk, qj_bool(A_, 1));
      const char *gk = quadra_printf(A_, "p\x1f%s\x1f%s", S_(qj_gs(h, "p")), S_(qj_gs(h, "d")));
      qj_set(seen, gk, qj_int(A_, qj_gi(seen, gk, 0) + 1));
    }
    if (qj_gs(h, "c")) {
      const char *ck = quadra_printf(A_, "c\x1f%s\x1f%s\x1f%s", S_(qj_gs(h, "p")), S_(qj_gs(h, "d")), qj_gs(h, "c"));
      qj_set(seen, ck, qj_int(A_, qj_gi(seen, ck, 0) + 1));
    }
  }
  QJ_EACH(i, r, rows) {
    const char *k = S_(qj_gs(r, "k"));
    const char *mk = !strcmp(k, "p") ? quadra_printf(A_, "p\x1f%s\x1f%s", S_(qj_gs(r, "a")), S_(qj_gs(r, "d")))
                     : !strcmp(k, "c") ? quadra_printf(A_, "c\x1f%s\x1f%s\x1f%s", S_(qj_gs(r, "a")), S_(qj_gs(r, "d")), S_(qj_gs(r, "b")))
                                       : 0;
    long long n = qj_gi(r, "n", 0) - (mk ? qj_gi(seen, mk, 0) : 0);
    if (mk && n <= 0) continue;
    qj_push(out, mk ? gv_row(x, k, qj_gs(r, "a"), qj_gs(r, "d"), qj_gs(r, "b"), n, qj_gs(r, "gk")) : r);
  }
  return out;
}

qj *quadra_gv_node(quadra_ctx *x, const char *iri, const qj *person, long long v, const qj *ex) {
  const char *g = vis_gids(x, person);
  if (!iri || !*iri) {
    qj *r = Q1(x, "select iri from ix where marking = any($1::text[]) order by label limit 1",
               quadra_pg_array(A_, quadra_cfg_readable_markings(CFG, A_, person)));
    if (!r) return empty_node(x, 0);
    iri = quadra_strdup(A_, qj_gs(r, "iri"));
  }
  const char *key = ckey(x, "node", g, v, quadra_printf(A_, "%s\x1e%s", iri, join_list(x, ex)));
  qj *hit = quadra_qcache_get(x->app, key, A_);
  if (hit) return hit;
  long long t = quadra_tid(x, iri), ty = quadra_tid(x, GV_TYPE);
  qj *o = empty_node(x, iri);
  if (t < 0) return o;
  const char *key0 = ckey(x, "node0", g, v, iri);
  qj *base = quadra_qcache_get(x->app, key0, A_);
  if (!base) {
    base = gv_base(x, t, ty, g, person, v);
    quadra_qcache_put(x->app, key0, base);
  }
  qj *rows = gv_minus_ex(x, qj_get(base, "rows"), t, ty, g, v, ex), *props = qj_get(base, "props"), *home = qj_get(base, "home");
  qj_set(o, "uses", qj_bool(A_, qj_gb(base, "uses")));
  qj_set(o, "sampled", qj_bool(A_, qj_gb(base, "sampled")));
  int nr = qj_len(rows), ng = 0, nk = 0, ngr = 0;
  grp *gs = quadra_alloc(A_, sizeof *gs * (size_t)(nr + 1));
  cnt *ks = quadra_alloc(A_, sizeof *ks * (size_t)(nr + 1)), *grs = quadra_alloc(A_, sizeof *grs * (size_t)(nr + 1));
  long long hop1 = 0;
  qj *r, *iris = qj_arr(A_);
  qj_push(iris, qj_str(A_, iri));
  QJ_EACH(i, r, rows) {
    const char *k = S_(qj_gs(r, "k"));
    long long n = qj_gi(r, "n", 0);
    if (!strcmp(k, "p")) gs[ng++] = (grp){qj_gs(r, "a"), qj_gs(r, "d"), 0, n, 0};
    else if (!strcmp(k, "k") && qj_gs(r, "b")) ks[nk++] = (cnt){qj_gs(r, "b"), 0, n};
    else if (!strcmp(k, "g") && qj_gs(r, "b")) grs[ngr++] = (cnt){qj_gs(r, "b"), qj_gs(r, "gk"), n};
    else if (!strcmp(k, "n")) hop1 = n;
  }
  QJ_EACH(i, r, rows) {
    if (strcmp(S_(qj_gs(r, "k")), "c") || !qj_gs(r, "b")) continue;
    const char *a = qj_gs(r, "a"), *d = qj_gs(r, "d"), *c = qj_gs(r, "b");
    long long n = qj_gi(r, "n", 0);
    for (int j = 0; j < ng; j++)
      if (!strcmp(gs[j].p, a) && !strcmp(gs[j].d, d) && (!gs[j].cls || n > gs[j].cn || (n == gs[j].cn && strcmp(c, gs[j].cls) < 0))) {
        gs[j].cls = c;
        gs[j].cn = n;
      }
  }
  qsort(gs, (size_t)ng, sizeof *gs, grp_cmp);
  qsort(ks, (size_t)nk, sizeof *ks, cnt_cmp);
  qsort(grs, (size_t)ngr, sizeof *grs, cnt_cmp);
  for (int j = 0; j < ng; j++) {
    push_iri(x, iris, gs[j].p);
    push_iri(x, iris, gs[j].cls);
  }
  for (int j = 0; j < nk; j++) push_iri(x, iris, ks[j].k);
  QJ_EACH(i, r, props) {
    push_iri(x, iris, qj_gs(r, "p"));
    push_iri(x, iris, qj_gs(r, "o"));
  }
  qj *lab = quadra_labels(x, iris);
  qj *l = qj_get(lab, iri);
  qj_set(o, "label", l ? l : qj_null(A_));
  qj *pa = qj_get(o, "props"), *ga = qj_get(o, "groups"), *ca = qj_get(o, "classes"), *gra = qj_get(o, "graphs");
  QJ_EACH(i, r, props) {
    qj *e = qj_obj(A_);
    qj_set(e, "p", quadra_term_view(x, qj_gs(r, "p"), lab));
    qj_set(e, "o", quadra_term_view(x, qj_gs(r, "o"), lab));
    qj_push(pa, e);
  }
  for (int j = 0; j < ng; j++) {
    qj *e = qj_obj(A_);
    qj_set(e, "p", quadra_term_view(x, gs[j].p, lab));
    qj_set(e, "dir", qj_str(A_, gs[j].d));
    qj_set(e, "n", qj_int(A_, gs[j].n));
    qj_set(e, "cls", gs[j].cls ? quadra_term_view(x, gs[j].cls, lab) : qj_null(A_));
    qj_push(ga, e);
  }
  for (int j = 0; j < nk; j++) {
    qj *e = qj_obj(A_);
    qj_set(e, "c", quadra_term_view(x, ks[j].k, lab));
    qj_set(e, "n", qj_int(A_, ks[j].n));
    qj_push(ca, e);
  }
  for (int j = 0; j < ngr; j++) {
    qj *e = qj_obj(A_);
    qj_set(e, "iri", qj_str(A_, quadra_iri_of(A_, grs[j].k)));
    qj_set(e, "key", grs[j].gk ? qj_str(A_, grs[j].gk) : qj_null(A_));
    qj_set(e, "n", qj_int(A_, grs[j].n));
    qj_push(gra, e);
  }
  const char *hg = qj_len(home) ? qj_gs(qj_at(home, 0), "g") : 0;
  qj_set(o, "home", qj_str(A_, hg ? quadra_iri_of(A_, hg) : ""));
  const char *hk = qj_len(home) ? qj_gs(qj_at(home, 0), "gk") : 0;
  qj_set(o, "home_key", hk ? qj_str(A_, hk) : qj_null(A_));
  qj_set(o, "hop1", qj_int(A_, hop1));
  qj_set(o, "capped", qj_bool(A_, qj_gb(base, "capped")));
  quadra_qcache_put(x->app, key, o);
  return o;
}

static qj *term_ref(quadra_ctx *x, qj *terms, qj *seen, const char *nt, const qj *lab) {
  if (!nt) return qj_null(A_);
  qj *i = qj_get(seen, nt);
  if (i) return i;
  i = qj_int(A_, qj_len(terms));
  qj_push(terms, quadra_term_view(x, nt, lab));
  qj_set(seen, nt, i);
  return i;
}

qj *quadra_gv_nb(quadra_ctx *x, const quadra_gv_nb_opts *o, const qj *person, long long v) {
  const char *g = vis_gids(x, person);
  const char *sort = o->sort && *o->sort ? o->sort : "name";
  char *text = quadra_strdup(A_, o->text ? o->text : "");
  for (char *s = text; *s; s++) *s = (char)tolower((unsigned char)*s);
  const char *key = ckey(x, "nb", g, v,
                         quadra_printf(A_, "%s\x1e%s\x1e%s\x1e%s\x1e%s\x1e%lld\x1e%lld\x1e%s\x1e%s\x1e%s\x1e%s\x1e%d\x1e%s", o->iri, o->p ? o->p : "", o->dir ? o->dir : "", sort, text,
                                       o->off, o->size, join_list(x, o->ex), join_list(x, o->cls_off), join_list(x, o->gr_off), join_list(x, o->pred_off), o->cls_inv,
                                       join_list(x, o->cls_on)));
  qj *hit = quadra_qcache_get(x->app, key, A_);
  if (hit) return hit;
  qj *out = qj_obj(A_), *rows = qj_arr(A_);
  qj_set(out, "rows", rows);
  qj_set(out, "total", qj_int(A_, 0));
  qj_set(out, "capped", qj_bool(A_, 0));
  long long t = quadra_tid(x, o->iri), ty = quadra_tid(x, GV_TYPE), pid = o->p && *o->p ? quadra_tid(x, o->p) : -2;
  if (t < 0 || pid == -1) return out;
  const char *src = quadra_qsrc(x, v);
  quadra_params p = {.a = A_};
  const char *pt = quadra_param(&p, quadra_i(x, t)), *pg = g, *pty = quadra_param(&p, quadra_i(x, ty));
  const char *pex = quadra_param(&p, id_array(x, o->ex)), *pgr = quadra_param(&p, id_array(x, o->gr_off)), *ppo = quadra_param(&p, id_array(x, o->pred_off));
  const char *ppid = pid >= 0 ? quadra_param(&p, quadra_i(x, pid)) : 0;
  quadra_buf w = {0};
  quadra_buf_printf(&w, "z.x <> all(%s::bigint[]) and z.g <> all(%s::bigint[]) and z.p <> all(%s::bigint[])", pex, pgr, ppo);
  if (o->cls_inv)
    quadra_buf_printf(&w, " and not exists (select 1 from %s c where c.s = z.x and c.p = %s and c.o <> all(%s::bigint[]) and c.g in %s)", src, pty,
                      quadra_param(&p, id_array(x, o->cls_on)), pg);
  else if (qj_len(o->cls_off))
    quadra_buf_printf(&w, " and not exists (select 1 from %s c where c.s = z.x and c.p = %s and c.o = any(%s::bigint[]) and c.g in %s)", src, pty,
                      quadra_param(&p, id_array(x, o->cls_off)), pg);
  const char *jx = "";
  if (*text) {
    const char *ptx = quadra_param(&p, text), *plb = quadra_param(&p, quadra_i(x, quadra_tid(x, GV_LABEL)));
    jx = " join term xt on xt.id = z.x";
    quadra_buf_printf(&w,
                      " and (strpos(lower(xt.lex), %s) > 0 or exists (select 1 from %s l join term lt on lt.id = l.o where l.s = z.x and l.p = %s and l.g in %s "
                      "and strpos(lower(lt.lex), %s) > 0))",
                      ptx, src, plb, pg, ptx);
  }
  long long size = o->size < 1 ? 1 : o->size > 500 ? 500 : o->size, off = o->off < 0 ? 0 : o->off;
  const char *list;
  if (!ppid)
    list = quadra_printf(A_,
                         "select e.x, e.p, e.d, null::bigint as deg, row_number() over (order by pt.lex collate \"C\", xt.lex collate \"C\", e.d) as ord "
                         "from e join term pt on pt.id = e.p join term xt on xt.id = e.x order by ord limit %lld offset %lld",
                         size, off);
  else if (!strcmp(sort, "deg"))
    list = quadra_printf(A_,
                         "select u.x, null::bigint as p, null::text as d, u.deg, row_number() over (order by u.deg desc, xt.lex collate \"C\") as ord from "
                         "(select v.x, (select count(distinct y) from (select d.o as y from %s d where d.s = v.x and d.g in %s union all "
                         "select d.s from %s d where d.o = v.x and d.g in %s limit %d) w) as deg from (select distinct x from e) v) u "
                         "join term xt on xt.id = u.x order by ord limit %lld offset %lld",
                         src, pg, src, pg, GV_DEG, size, off);
  else
    list = quadra_printf(A_,
                         "select u.x, null::bigint as p, null::text as d, null::bigint as deg, row_number() over (order by xt.lex collate \"C\") as ord "
                         "from (select distinct x from e) u join term xt on xt.id = u.x order by ord limit %lld offset %lld",
                         size, off);
  qj *res = quadra_qp(
      x,
      quadra_printf(A_,
                    "with e as materialized (select distinct z.p, z.d, z.x from (select * from (%s) w0 limit %d) z%s where %s limit %d) "
                    "select sp_ntid(r.x) as x, sp_ntid(r.p) as p, r.d, r.deg, "
                    "(select sp_ntid(min(c.o)) from %s c where c.s = r.x and c.p = %s and c.g in %s) as cls, tt.total, tt.ne "
                    "from (select count(distinct x) as total, count(*) as ne from e) tt left join (%s) r on true order by r.ord",
                    edges(x, src, quadra_printf(A_, "= %s", pt), pg, pty, o->dir, ppid), GV_RAW + 1, jx, quadra_buf_take(&w, A_), GV_LIST + 1, src, pty, pg, list),
      &p);
  qj *r, *iris = qj_arr(A_);
  QJ_EACH(i, r, res) {
    push_iri(x, iris, qj_gs(r, "x"));
    push_iri(x, iris, qj_gs(r, "p"));
    push_iri(x, iris, qj_gs(r, "cls"));
  }
  qj *lab = quadra_labels(x, iris), *terms = qj_arr(A_), *seen = qj_obj(A_);
  qj_set(out, "terms", terms);
  long long total = 0, ne = 0;
  QJ_EACH(i, r, res) {
    total = qj_gi(r, "total", 0);
    ne = qj_gi(r, "ne", 0);
    if (!qj_gs(r, "x")) continue;
    qj *e = qj_obj(A_);
    qj_set(e, "x", term_ref(x, terms, seen, qj_gs(r, "x"), lab));
    qj_set(e, "cls", term_ref(x, terms, seen, qj_gs(r, "cls"), lab));
    if (qj_gs(r, "p")) {
      qj_set(e, "p", term_ref(x, terms, seen, qj_gs(r, "p"), lab));
      qj_set(e, "dir", qj_get(r, "d"));
    }
    qj_set(e, "deg", qj_get(r, "deg") && !qj_is(qj_get(r, "deg"), QJ_NULL) ? qj_get(r, "deg") : qj_null(A_));
    qj_push(rows, e);
  }
  qj_set(out, "total", qj_int(A_, total));
  qj_set(out, "capped", qj_bool(A_, ne > GV_LIST));
  quadra_qcache_put(x->app, key, out);
  return out;
}

typedef struct {
  qj *v;
  const char *nm;
  long long n;
} kls;

static int kls_n(const void *a, const void *b) {
  const kls *x = a, *y = b;
  if (x->n != y->n) return x->n > y->n ? -1 : 1;
  return strcmp(x->nm, y->nm);
}

static int kls_a(const void *a, const void *b) {
  const kls *x = a, *y = b;
  int c = strcmp(x->nm, y->nm);
  return c ? c : x->n > y->n ? -1 : x->n < y->n;
}

static char *lower(quadra_ctx *x, const char *s) {
  char *d = quadra_strdup(A_, s ? s : "");
  for (char *t = d; *t; t++) *t = (char)tolower((unsigned char)*t);
  return d;
}

static qj *all_classes(quadra_ctx *x, const char *g, long long v) {
  const char *key = ckey(x, "classes", g, v, "");
  qj *all = quadra_qcache_get(x->app, key, A_);
  if (all) return all;
  all = qj_arr(A_);
  long long ty = quadra_tid(x, GV_TYPE);
  if (ty >= 0) {
    quadra_params p = {.a = A_};
    qj *rows = quadra_qp(x,
                         quadra_printf(A_,
                                       "select sp_ntid(z.o) as c, z.n from (select q.o, count(distinct q.s) as n from %s q join term k on k.id = q.o "
                                       "where q.p = %s and q.g in %s and k.kind = 1 group by q.o) z",
                                       quadra_qsrc(x, v), quadra_param(&p, quadra_i(x, ty)), g),
                         &p);
    qj *iris = qj_arr(A_), *r;
    QJ_EACH(i, r, rows) push_iri(x, iris, qj_gs(r, "c"));
    qj *lab = quadra_labels(x, iris);
    QJ_EACH(i, r, rows) {
      const char *c = qj_gs(r, "c");
      if (!c || c[0] != '<') continue;
      qj *e = qj_obj(A_);
      qj_set(e, "c", quadra_term_view(x, c, lab));
      qj_set(e, "n", qj_int(A_, qj_gi(r, "n", 0)));
      qj_push(all, e);
    }
  }
  quadra_qcache_put(x->app, key, all);
  return all;
}

qj *quadra_gv_classes(quadra_ctx *x, const char *text, const char *sort, long long off, long long size, const qj *person, long long v) {
  qj *all = all_classes(x, vis_gids(x, person), v);
  const char *tx = lower(x, text);
  if (size < 1) size = 1;
  if (size > 500) size = 500;
  if (off < 0) off = 0;
  int na = qj_len(all), nk = 0;
  kls *ks = quadra_alloc(A_, sizeof *ks * (size_t)(na + 1));
  qj *e;
  QJ_EACH(i, e, all) {
    qj *c = qj_get(e, "c");
    const char *iri = S_(qj_gs(c, "iri")), *qn = qj_gs(c, "qname"), *lb = qj_gs(c, "label");
    const char *nm = lower(x, lb && *lb ? lb : quadra_local_name(A_, qn && *qn ? qn : iri));
    if (*tx && !strstr(nm, tx) && !strstr(lower(x, qn), tx) && !strstr(lower(x, iri), tx)) continue;
    ks[nk++] = (kls){c, nm, qj_gi(e, "n", 0)};
  }
  qsort(ks, (size_t)nk, sizeof *ks, sort && !strcmp(sort, "name") ? kls_a : kls_n);
  qj *out = qj_obj(A_), *rows = qj_arr(A_);
  for (long long j = off; j < nk && j < off + size; j++) {
    qj *r = qj_obj(A_);
    qj_set(r, "c", ks[j].v);
    qj_set(r, "n", qj_int(A_, ks[j].n));
    qj_push(rows, r);
  }
  qj_set(out, "rows", rows);
  qj_set(out, "total", qj_int(A_, nk));
  qj_set(out, "all", qj_int(A_, na));
  qj_set(out, "off", qj_int(A_, off));
  qj_set(out, "size", qj_int(A_, size));
  return out;
}

qj *quadra_gv_reach(quadra_ctx *x, const char *iri, int hops, const qj *person, long long v) {
  const char *g = vis_gids(x, person);
  if (hops < 1) hops = 1;
  if (hops > 3) hops = 3;
  const char *key = ckey(x, "reach", g, v, quadra_printf(A_, "%s\x1e%d", iri, hops));
  qj *hit = quadra_qcache_get(x->app, key, A_);
  if (hit) return hit;
  qj *out = qj_obj(A_);
  qj_set(out, "hops", qj_int(A_, hops));
  qj_set(out, "n", qj_int(A_, 0));
  qj_set(out, "capped", qj_bool(A_, 0));
  long long t = quadra_tid(x, iri), ty = quadra_tid(x, GV_TYPE);
  if (t < 0) return out;
  const char *src = quadra_qsrc(x, v);
  quadra_params p = {.a = A_};
  const char *pt = quadra_param(&p, quadra_i(x, t)), *pg = g, *pty = quadra_param(&p, quadra_i(x, ty));
  quadra_buf b = {0};
  quadra_buf_printf(&b, "with f1 as materialized (select distinct z.x from (select w.x from (%s) w limit %d) z where z.x <> %s limit %d)",
                    edges(x, src, quadra_printf(A_, "= %s", pt), pg, pty, 0, 0), GV_RRAW, pt, GV_RFRONT);
  if (hops >= 2)
    quadra_buf_printf(&b, ", r2 as materialized (select w.x from (%s) w limit %d)", edges(x, src, "in (select x from f1)", pg, pty, 0, 0), GV_RRAW);
  if (hops >= 3)
    quadra_buf_printf(&b, ", f2 as materialized (select distinct x from r2 where x <> %s limit %d), r3 as materialized (select w.x from (%s) w limit %d)", pt, GV_RFRONT,
                      edges(x, src, "in (select x from f2)", pg, pty, 0, 0), GV_RRAW);
  quadra_buf_printf(&b, " select (select count(*) from (select x from f1%s%s) b where b.x <> %s) as n, ((select count(*) from f1) >= %d", hops >= 2 ? " union select x from r2" : "",
                    hops >= 3 ? " union select x from r3" : "", pt, GV_RFRONT);
  if (hops >= 2) quadra_buf_printf(&b, " or (select count(*) from r2) >= %d", GV_RRAW);
  if (hops >= 3) quadra_buf_printf(&b, " or (select count(*) from f2) >= %d or (select count(*) from r3) >= %d", GV_RFRONT, GV_RRAW);
  quadra_buf_put(&b, ") as capped");
  qj *r = qj_at(quadra_qp(x, quadra_buf_take(&b, A_), &p), 0);
  qj_set(out, "n", qj_int(A_, qj_gi(r, "n", 0)));
  qj_set(out, "capped", qj_bool(A_, qj_gb(r, "capped")));
  quadra_qcache_put(x->app, key, out);
  return out;
}

qj *quadra_gv_uses(quadra_ctx *x, const char *iri, const char *text, long long off, long long size, const qj *person, long long v) {
  const char *g = vis_gids(x, person);
  char *tx = quadra_strdup(A_, text ? text : "");
  for (char *s = tx; *s; s++) *s = (char)tolower((unsigned char)*s);
  if (size < 1) size = 1;
  if (size > 200) size = 200;
  if (off < 0) off = 0;
  qj *out = qj_obj(A_), *rows = qj_arr(A_);
  qj_set(out, "n", qj_int(A_, 0));
  qj_set(out, "capped", qj_bool(A_, 0));
  qj_set(out, "off", qj_int(A_, off));
  qj_set(out, "size", qj_int(A_, size));
  qj_set(out, "rows", rows);
  long long t = quadra_tid(x, iri ? iri : ""), ty = quadra_tid(x, GV_TYPE);
  if (t < 0) return out;
  const char *src = quadra_qsrc(x, v);
  const char *ck = ckey(x, "usesn", g, v, quadra_printf(A_, "%s\x1e%s", iri, tx));
  const char *pk = ckey(x, "uses", g, v, quadra_printf(A_, "%s\x1e%s\x1e%lld\x1e%lld", iri, tx, off, size));
  qj *hit = quadra_qcache_get(x->app, pk, A_);
  if (hit) return hit;
  quadra_params p = {.a = A_};
  const char *pt = quadra_param(&p, quadra_i(x, t)), *pg = g;
  const char *jw = "";
  if (*tx) {
    const char *ptx = quadra_param(&p, tx);
    jw = quadra_printf(A_,
                       " and (strpos(lower((select lex from term where id = q.o)), %s) > 0 or strpos(lower((select lex from term where id = q.s)), %s) > 0"
                       " or exists (select 1 from ix where ix.term = q.s and strpos(lower(ix.label), %s) > 0))",
                       ptx, ptx, ptx);
  }
  const char *base = quadra_printf(A_, "select distinct q.s, q.o from %s q where q.p = %s and q.g in %s%s", src, pt, pg, jw);
  qj *cn = quadra_qcache_get(x->app, ck, A_);
  if (!cn) {
    qj *r = qj_at(quadra_qp(x, quadra_printf(A_, "select count(*) as n from (%s limit %d) z", base, GV_UCAP + 1), &p), 0);
    long long nn = qj_gi(r, "n", 0);
    cn = qj_obj(A_);
    qj_set(cn, "n", qj_int(A_, nn > GV_UCAP ? GV_UCAP : nn));
    qj_set(cn, "capped", qj_bool(A_, nn > GV_UCAP));
    quadra_qcache_put(x->app, ck, cn);
  }
  qj_set(out, "n", qj_get(cn, "n"));
  qj_set(out, "capped", qj_get(cn, "capped"));
  const char *pty = quadra_param(&p, quadra_i(x, ty));
  qj *res = quadra_qp(x,
                      quadra_printf(A_,
                                    "select sp_ntid(z.s) as s, sp_ntid(z.o) as o, (select sp_ntid(min(c.o)) from %s c where c.s = z.s and c.p = %s and c.g in %s) as cls "
                                    "from (%s order by q.o, q.s limit %lld offset %lld) z order by z.o, z.s",
                                    src, pty, pg, base, size, off),
                      &p);
  qj *r, *iris = qj_arr(A_);
  QJ_EACH(i, r, res) {
    push_iri(x, iris, qj_gs(r, "s"));
    push_iri(x, iris, qj_gs(r, "o"));
    push_iri(x, iris, qj_gs(r, "cls"));
  }
  qj *lab = quadra_labels(x, iris);
  QJ_EACH(i, r, res) {
    qj *e = qj_obj(A_);
    qj_set(e, "s", quadra_term_view(x, qj_gs(r, "s"), lab));
    qj_set(e, "o", quadra_term_view(x, qj_gs(r, "o"), lab));
    qj_set(e, "cls", qj_gs(r, "cls") ? quadra_term_view(x, qj_gs(r, "cls"), lab) : qj_null(A_));
    qj_push(rows, e);
  }
  quadra_qcache_put(x->app, pk, out);
  return out;
}

#define GV_SUB "http://www.w3.org/2000/01/rdf-schema#subClassOf"
#define GV_SAMPLE 5000
#define GV_ICAP 100000
#define GV_FMAX 60

static long long cls_n(quadra_ctx *x, const char *g, long long v, const char *iri) {
  qj *e;
  QJ_EACH(i, e, all_classes(x, g, v)) if (!strcmp(S_(qj_gs(qj_get(e, "c"), "iri")), iri)) return qj_gi(e, "n", 0);
  return 0;
}

static qj *cls_list(quadra_ctx *x, const qj *rows, const char *g, long long v, const qj *lab) {
  qj *out = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) {
    const char *c = qj_gs(r, "c");
    if (!c || c[0] != '<') continue;
    qj *e = qj_obj(A_);
    qj_set(e, "c", quadra_term_view(x, c, lab));
    qj_set(e, "n", qj_int(A_, cls_n(x, g, v, quadra_iri_of(A_, c))));
    qj_push(out, e);
  }
  return out;
}

static qj *rel_list(quadra_ctx *x, const qj *rows, const char *g, long long v, const qj *lab) {
  qj *out = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) {
    qj *e = qj_obj(A_);
    qj_set(e, "p", quadra_term_view(x, qj_gs(r, "p"), lab));
    qj_set(e, "c", qj_gs(r, "c") ? quadra_term_view(x, qj_gs(r, "c"), lab) : qj_null(A_));
    qj_set(e, "n", qj_int(A_, qj_gi(r, "n", 0)));
    qj_set(e, "cn", qj_gs(r, "c") ? qj_int(A_, cls_n(x, g, v, quadra_iri_of(A_, qj_gs(r, "c")))) : qj_null(A_));
    qj_push(out, e);
  }
  return out;
}

static const char *inst_set(quadra_ctx *x, quadra_params *p, const char *src, const char *g, long long t, long long ty, long long cap) {
  return quadra_printf(A_, "select distinct q.s from %s q where q.p = %s and q.o = %s and q.g in %s limit %lld", src, quadra_param(p, quadra_i(x, ty)), quadra_param(p, quadra_i(x, t)), g,
                       cap);
}

qj *quadra_gv_schema(quadra_ctx *x, const char *iri, const qj *person, long long v) {
  const char *g = vis_gids(x, person);
  const char *key = ckey(x, "schema", g, v, iri ? iri : "");
  qj *hit = quadra_qcache_get(x->app, key, A_);
  if (hit) return hit;
  qj *o = qj_obj(A_);
  long long t = quadra_tid(x, iri ? iri : ""), ty = quadra_tid(x, GV_TYPE), sb = quadra_tid(x, GV_SUB);
  qj_set(o, "iri", iri ? qj_str(A_, iri) : qj_null(A_));
  qj_set(o, "classes", qj_int(A_, qj_len(all_classes(x, g, v))));
  qj_set(o, "n", qj_int(A_, iri ? cls_n(x, g, v, iri) : 0));
  qj *E = qj_arr(A_);
  qj_set(o, "sup", E);
  qj_set(o, "sub", qj_arr(A_));
  qj_set(o, "out", qj_arr(A_));
  qj_set(o, "in", qj_arr(A_));
  qj_set(o, "props", qj_arr(A_));
  qj_set(o, "sampled", qj_bool(A_, 0));
  if (t < 0 || ty < 0) {
    qj *lab = quadra_labels(x, qj_arr(A_));
    qj_set(o, "cls", iri ? quadra_term_view(x, quadra_printf(A_, "<%s>", iri), lab) : qj_null(A_));
    return o;
  }
  const char *src = quadra_qsrc(x, v);
  quadra_params p = {.a = A_};
  const char *is = inst_set(x, &p, src, g, t, ty, GV_SAMPLE);
  const char *pty = quadra_param(&p, quadra_i(x, ty));
  qj *outr = quadra_qp(x,
                       quadra_printf(A_,
                                     "with i as materialized (%s) select sp_ntid(z.p) as p, sp_ntid(z.c) as c, z.n from (select q.p, c.o as c, count(distinct q.s) as n from i join %s q on q.s = i.s "
                                     "and q.g in %s and q.p <> %s join %s c on c.s = q.o and c.p = %s and c.g in %s join term k on k.id = c.o where k.kind = 1 group by q.p, c.o) z "
                                     "order by z.n desc limit 200",
                                     is, src, g, pty, src, pty, g),
                       &p);
  quadra_params p2 = {.a = A_};
  is = inst_set(x, &p2, src, g, t, ty, GV_SAMPLE);
  pty = quadra_param(&p2, quadra_i(x, ty));
  qj *inr = quadra_qp(x,
                      quadra_printf(A_,
                                    "with i as materialized (%s) select sp_ntid(z.p) as p, sp_ntid(z.c) as c, z.n from (select q.p, c.o as c, count(distinct q.o) as n from i join %s q on q.o = i.s "
                                    "and q.g in %s and q.p <> %s join %s c on c.s = q.s and c.p = %s and c.g in %s join term k on k.id = c.o where k.kind = 1 group by q.p, c.o) z "
                                    "order by z.n desc limit 200",
                                    is, src, g, pty, src, pty, g),
                      &p2);
  quadra_params p3 = {.a = A_};
  is = inst_set(x, &p3, src, g, t, ty, GV_SAMPLE);
  qj *pr = quadra_qp(x,
                     quadra_printf(A_,
                                   "with i as materialized (%s) select sp_ntid(z.p) as p, z.n, (select count(*) from i) as ni from (select q.p, count(distinct q.s) as n from i join %s q on q.s = i.s "
                                   "and q.g in %s join term k on k.id = q.o where k.kind = 3 group by q.p) z order by z.n desc limit 200",
                                   is, src, g),
                     &p3);
  qj *sup = qj_arr(A_), *sub = qj_arr(A_);
  if (sb >= 0) {
    quadra_params p4 = {.a = A_};
    const char *ps = quadra_param(&p4, quadra_i(x, sb)), *pt = quadra_param(&p4, quadra_i(x, t));
    sup = quadra_qp(x, quadra_printf(A_, "select distinct sp_ntid(q.o) as c from %s q where q.s = %s and q.p = %s and q.g in %s and q.o <> q.s limit 50", src, pt, ps, g), &p4);
    quadra_params p5 = {.a = A_};
    ps = quadra_param(&p5, quadra_i(x, sb));
    pt = quadra_param(&p5, quadra_i(x, t));
    sub = quadra_qp(x, quadra_printf(A_, "select distinct sp_ntid(q.s) as c from %s q where q.o = %s and q.p = %s and q.g in %s and q.o <> q.s limit 50", src, pt, ps, g), &p5);
  }
  qj *iris = qj_arr(A_), *r;
  qj_push(iris, qj_str(A_, iri));
  QJ_EACH(i, r, outr) {
    push_iri(x, iris, qj_gs(r, "p"));
    push_iri(x, iris, qj_gs(r, "c"));
  }
  QJ_EACH(i, r, inr) {
    push_iri(x, iris, qj_gs(r, "p"));
    push_iri(x, iris, qj_gs(r, "c"));
  }
  QJ_EACH(i, r, pr) push_iri(x, iris, qj_gs(r, "p"));
  QJ_EACH(i, r, sup) push_iri(x, iris, qj_gs(r, "c"));
  QJ_EACH(i, r, sub) push_iri(x, iris, qj_gs(r, "c"));
  qj *lab = quadra_labels(x, iris);
  qj_set(o, "cls", quadra_term_view(x, quadra_printf(A_, "<%s>", iri), lab));
  qj_set(o, "sup", cls_list(x, sup, g, v, lab));
  qj_set(o, "sub", cls_list(x, sub, g, v, lab));
  qj_set(o, "out", rel_list(x, outr, g, v, lab));
  qj_set(o, "in", rel_list(x, inr, g, v, lab));
  qj *pa = qj_get(o, "props");
  long long ni = 0;
  QJ_EACH(i, r, pr) {
    ni = qj_gi(r, "ni", 0);
    qj *e = qj_obj(A_);
    qj_set(e, "p", quadra_term_view(x, qj_gs(r, "p"), lab));
    qj_set(e, "n", qj_int(A_, qj_gi(r, "n", 0)));
    qj_push(pa, e);
  }
  qj_set(o, "sampled", qj_bool(A_, ni >= GV_SAMPLE || qj_gi(o, "n", 0) > GV_SAMPLE));
  quadra_qcache_put(x->app, key, o);
  return o;
}

static const char *facet_where(quadra_ctx *x, quadra_params *p, const char *src, const char *g, const qj *f) {
  quadra_buf b = {0};
  qj *i;
  QJ_EACH(k, i, f) {
    const char *s = qj_s(i), *sp = s ? strchr(s, ' ') : 0;
    if (!sp) continue;
    long long pid = quadra_tid(x, quadra_strndup(A_, s, (size_t)(sp - s)));
    char *e;
    long long oid = strtoll(sp + 1, &e, 10);
    if (pid < 0 || *e) {
      quadra_buf_put(&b, " and false");
      continue;
    }
    quadra_buf_printf(&b, " and exists (select 1 from %s f where f.s = q.s and f.p = %s and f.o = %s and f.g in %s)", src, quadra_param(p, quadra_i(x, pid)), quadra_param(p, quadra_i(x, oid)), g);
  }
  return b.n ? quadra_buf_take(&b, A_) : "";
}

static const char *text_where(quadra_ctx *x, quadra_params *p, const char *src, const char *g, const char *text) {
  if (!text || !*text) return "";
  const char *ptx = quadra_param(p, lower(x, text)), *plb = quadra_param(p, quadra_i(x, quadra_tid(x, GV_LABEL)));
  return quadra_printf(A_,
                       " and (strpos(lower((select lex from term where id = q.s)), %s) > 0 or exists (select 1 from %s l join term lt on lt.id = l.o where l.s = q.s and l.p = %s "
                       "and l.g in %s and strpos(lower(lt.lex), %s) > 0))",
                       ptx, src, plb, g, ptx);
}

qj *quadra_gv_insts(quadra_ctx *x, const char *iri, const char *text, const char *sort, const qj *f, long long off, long long size, const qj *person, long long v) {
  const char *g = vis_gids(x, person);
  if (size < 1) size = 1;
  if (size > 200) size = 200;
  if (off < 0) off = 0;
  int deg = !sort || strcmp(sort, "id");
  const char *key = ckey(x, "insts", g, v, quadra_printf(A_, "%s\x1e%s\x1e%d\x1e%s\x1e%lld\x1e%lld", iri ? iri : "", text ? text : "", deg, join_list(x, f), off, size));
  qj *hit = quadra_qcache_get(x->app, key, A_);
  if (hit) return hit;
  qj *out = qj_obj(A_), *rows = qj_arr(A_);
  qj_set(out, "rows", rows);
  qj_set(out, "total", qj_int(A_, 0));
  qj_set(out, "capped", qj_bool(A_, 0));
  qj_set(out, "off", qj_int(A_, off));
  qj_set(out, "size", qj_int(A_, size));
  qj_set(out, "all", qj_int(A_, iri ? cls_n(x, g, v, iri) : 0));
  long long t = quadra_tid(x, iri ? iri : ""), ty = quadra_tid(x, GV_TYPE);
  if (t < 0 || ty < 0) return out;
  const char *src = quadra_qsrc(x, v);
  quadra_params p = {.a = A_};
  const char *pty = quadra_param(&p, quadra_i(x, ty)), *pt = quadra_param(&p, quadra_i(x, t));
  const char *w = quadra_printf(A_, "%s%s", text_where(x, &p, src, g, text), facet_where(x, &p, src, g, f));
  const char *dg = quadra_printf(A_,
                                 "(select count(*) from %s e join term k on k.id = e.o where e.s = r.s and e.g in %s and e.p <> %s and k.kind = 1) as o, "
                                 "(select count(*) from %s e where e.o = r.s and e.g in %s) as n",
                                 src, g, pty, src, g);
  const char *list = deg ? quadra_printf(A_, "select d.s, d.o, d.n from (select r.s, %s from i r) d join term xt on xt.id = d.s "
                                             "order by d.o + d.n desc, xt.lex collate \"C\" limit %lld offset %lld",
                                         dg, size, off)
                         : quadra_printf(A_, "select r.s, %s from (select i.s from i join term xt on xt.id = i.s order by xt.lex collate \"C\" limit %lld offset %lld) r", dg, size, off);
  qj *res = quadra_qp(x,
                      quadra_printf(A_,
                                    "with i as materialized (select distinct q.s from %s q where q.p = %s and q.o = %s and q.g in %s%s limit %d) "
                                    "select sp_ntid(z.s) as s, z.o, z.n, tt.total, (select lt.lex from %s l join term lp on lp.id = l.p join term lt on lt.id = l.o where l.s = z.s "
                                    "and l.g in %s and lt.kind = 3 and lp.lex ~* '[/#:](title|summary|subject|headline|name)$' order by lp.lex limit 1) as title "
                                    "from (select count(*) as total from i) tt left join (%s) z on true",
                                    src, pty, pt, g, w, GV_ICAP + 1, src, g, list),
                      &p);
  qj *r, *iris = qj_arr(A_);
  QJ_EACH(i, r, res) push_iri(x, iris, qj_gs(r, "s"));
  qj *lab = quadra_labels(x, iris);
  long long total = 0;
  QJ_EACH(i, r, res) {
    total = qj_gi(r, "total", 0);
    if (!qj_gs(r, "s")) continue;
    qj *e = qj_obj(A_);
    qj_set(e, "x", quadra_term_view(x, qj_gs(r, "s"), lab));
    qj_set(e, "out", qj_int(A_, qj_gi(r, "o", 0)));
    qj_set(e, "in", qj_int(A_, qj_gi(r, "n", 0)));
    qj_set(e, "title", qj_gs(r, "title") ? qj_str(A_, qj_gs(r, "title")) : qj_null(A_));
    qj_push(rows, e);
  }
  qj_set(out, "total", qj_int(A_, total > GV_ICAP ? GV_ICAP : total));
  qj_set(out, "capped", qj_bool(A_, total > GV_ICAP));
  quadra_qcache_put(x->app, key, out);
  return out;
}

qj *quadra_gv_facet(quadra_ctx *x, const char *iri, const char *pred, const char *text, long long off, long long size, const qj *person, long long v) {
  const char *g = vis_gids(x, person);
  if (size < 1) size = 1;
  if (size > 200) size = 200;
  if (off < 0) off = 0;
  const char *key = ckey(x, "facet", g, v, quadra_printf(A_, "%s\x1e%s\x1e%s\x1e%lld\x1e%lld", iri ? iri : "", pred ? pred : "", text ? text : "", off, size));
  qj *hit = quadra_qcache_get(x->app, key, A_);
  if (hit) return hit;
  qj *out = qj_obj(A_), *rows = qj_arr(A_);
  qj_set(out, "rows", rows);
  qj_set(out, "total", qj_int(A_, 0));
  long long t = quadra_tid(x, iri ? iri : ""), ty = quadra_tid(x, GV_TYPE);
  if (t < 0 || ty < 0) return out;
  const char *src = quadra_qsrc(x, v);
  quadra_params p = {.a = A_};
  const char *is = inst_set(x, &p, src, g, t, ty, pred && *pred ? GV_ICAP : GV_SAMPLE);
  qj *res;
  if (!pred || !*pred) {
    const char *pty = quadra_param(&p, quadra_i(x, ty));
    res = quadra_qp(x,
                    quadra_printf(A_,
                                  "with i as materialized (%s) select sp_ntid(z.p) as p, z.nv, z.n from (select q.p, count(distinct q.o) as nv, count(distinct q.s) as n from i join %s q on q.s = i.s "
                                  "and q.g in %s and q.p <> %s join term k on k.id = q.o where k.kind in (1, 3) group by q.p) z where z.nv between 2 and %d and z.n > 1 order by z.n desc, z.nv limit 12",
                                  is, src, g, pty, GV_FMAX),
                    &p);
  } else {
    long long pid = quadra_tid(x, pred);
    if (pid < 0) return out;
    const char *pp = quadra_param(&p, quadra_i(x, pid));
    const char *tw = "";
    if (text && *text) {
      const char *ptx = quadra_param(&p, lower(x, text)), *plb = quadra_param(&p, quadra_i(x, quadra_tid(x, GV_LABEL)));
      tw = quadra_printf(A_,
                         " where strpos(lower(ot.lex), %s) > 0 or exists (select 1 from %s l join term lt on lt.id = l.o where l.s = z.o and l.p = %s and l.g in %s and strpos(lower(lt.lex), %s) > 0)",
                         ptx, src, plb, g, ptx);
    }
    res = quadra_qp(x,
                    quadra_printf(A_,
                                  "with i as materialized (%s), v as materialized (select z.o, z.n from (select q.o, count(distinct q.s) as n from i join %s q on q.s = i.s and q.p = %s and q.g in %s "
                                  "group by q.o) z join term ot on ot.id = z.o%s) "
                                  "select sp_ntid(r.o) as o, r.o::text as k, r.n, tt.total from (select count(*) as total from v) tt left join "
                                  "(select v.o, v.n from v join term ot on ot.id = v.o order by v.n desc, ot.lex collate \"C\" limit %lld offset %lld) r on true",
                                  is, src, pp, g, tw, size, off),
                    &p);
  }
  qj *r, *iris = qj_arr(A_);
  QJ_EACH(i, r, res) {
    push_iri(x, iris, qj_gs(r, "p"));
    push_iri(x, iris, qj_gs(r, "o"));
  }
  qj *lab = quadra_labels(x, iris);
  long long total = 0;
  QJ_EACH(i, r, res) {
    if (pred && *pred) {
      total = qj_gi(r, "total", 0);
      if (!qj_gs(r, "o")) continue;
      qj *e = qj_obj(A_);
      qj_set(e, "o", quadra_term_view(x, qj_gs(r, "o"), lab));
      qj_set(e, "k", qj_str(A_, qj_gs(r, "k")));
      qj_set(e, "n", qj_int(A_, qj_gi(r, "n", 0)));
      qj_push(rows, e);
    } else {
      qj *e = qj_obj(A_);
      qj_set(e, "p", quadra_term_view(x, qj_gs(r, "p"), lab));
      qj_set(e, "nv", qj_int(A_, qj_gi(r, "nv", 0)));
      qj_set(e, "n", qj_int(A_, qj_gi(r, "n", 0)));
      qj_push(rows, e);
      total++;
    }
  }
  qj_set(out, "total", qj_int(A_, total));
  quadra_qcache_put(x->app, key, out);
  return out;
}
