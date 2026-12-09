#include "links.h"

#include <stdlib.h>
#include <string.h>

#include "ix.h"

#define CFG (x->app->cfg)

static const char *ex(quadra_ctx *x, const char *s) { return quadra_expand(A_, &quadra_cfg_reg(CFG)->prefixes, s); }

static qj *rules(quadra_ctx *x) {
  qj *out = qj_arr(A_), *cls = qj_path(CFG->raw, "source_links.classes");
  for (int i = 0; i < qj_len(cls); i++) {
    qj *r = cls->v[i];
    const char *art = qj_gs(r, "artifact");
    if (!art || !*art) continue;
    qj *o = qj_obj(A_), *via = qj_arr(A_);
    qj_set(o, "class", qj_str(A_, ex(x, cls->k[i])));
    qj_set(o, "label", qj_str(A_, qj_gs(r, "label") ? qj_gs(r, "label") : ""));
    const char *v = qj_gs(r, "via");
    if (v) {
      char *d = quadra_strdup(A_, v), *save = 0;
      for (char *t = strtok_r(d, "/", &save); t; t = strtok_r(0, "/", &save)) {
        qj *st = qj_arr(A_);
        qj_push(st, qj_str(A_, ex(x, t[0] == '^' ? t + 1 : t)));
        qj_push(st, qj_bool(A_, t[0] == '^'));
        qj_push(via, st);
      }
    }
    qj_set(o, "via", via);
    qj_set(o, "artifact", qj_str(A_, ex(x, art)));
    qj *pg = qj_get(r, "page");
    qj_set(o, "page", pg && pg->t == QJ_INT ? pg : qj_s(pg) && *qj_s(pg) ? qj_str(A_, ex(x, qj_s(pg))) : qj_null(A_));
    qj *dl = qj_get(r, "download");
    if (qj_gs(dl, "artifact")) {
      qj *d = qj_obj(A_);
      qj_set(d, "artifact", qj_str(A_, ex(x, qj_gs(dl, "artifact"))));
      qj_set(d, "name", qj_gs(dl, "name") ? qj_str(A_, ex(x, qj_gs(dl, "name"))) : qj_null(A_));
      qj_set(d, "label", qj_str(A_, qj_gs(dl, "label") ? qj_gs(dl, "label") : ""));
      qj_set(o, "download", d);
    }
    qj_push(out, o);
  }
  return out;
}

static qj *lits(quadra_ctx *x, const qj *nodes, const char *pred, const char *gids, long long version) {
  qj *out = qj_obj(A_);
  long long p = pred ? quadra_tid(x, pred) : -1;
  if (p < 0 || !qj_len(nodes)) return out;
  qj *rows = Q(x, quadra_printf(A_, "select q.s, o.lex from %s q join term o on o.id = q.o where q.p = $1 and q.s = any($2::bigint[]) and q.g = any($3::bigint[]) and o.kind <> 1",
                                quadra_qsrc(x, version)),
               quadra_i(x, p), quadra_pg_int_array(A_, nodes), gids),
     *r;
  QJ_EACH(i, r, rows) {
    const char *k = quadra_i(x, qj_gi(r, "s", 0));
    if (!qj_get(out, k)) qj_set(out, k, qj_arr(A_));
    qj_push(qj_get(out, k), qj_get(r, "lex"));
  }
  return out;
}

static const char *stored(quadra_ctx *x, const qj *vals) {
  qj *v = qj_copy(A_, vals), *s;
  qj_sort(v, qj_cmp_str);
  QJ_EACH(i, s, v) {
    const char *t = quadra_trim(A_, qj_s(s));
    if (quadra_starts(t, "sha256:")) t += 7;
    int ok = strlen(t) == 64;
    for (int k = 0; ok && k < 64; k++)
      if (!((t[k] >= '0' && t[k] <= '9') || (t[k] >= 'a' && t[k] <= 'f'))) ok = 0;
    if (ok && quadra_is_file(quadra_printf(A_, "%s/%s", x->app->adir, t))) return t;
  }
  return 0;
}

qj *quadra_links_resolve(quadra_ctx *x, const qj *iris, const qj *person, long long version) {
  qj *out = qj_obj(A_), *rl = rules(x);
  if (!qj_len(iris) || !rl->n) return out;
  qj *tids = qj_obj(A_), *i;
  QJ_EACH(k, i, iris) {
    long long t = qj_s(i) ? quadra_tid(x, qj_s(i)) : -1;
    if (t >= 0) qj_set(tids, qj_s(i), qj_int(A_, t));
  }
  long long ty = quadra_tid(x, Q_RDF_TYPE);
  qj *ctids = qj_obj(A_), *r;
  QJ_EACH(k, r, rl) {
    long long c = quadra_tid(x, qj_gs(r, "class"));
    if (c >= 0) qj_set(ctids, qj_gs(r, "class"), qj_int(A_, c));
  }
  if (!tids->n || ty < 0 || !ctids->n) return out;
  const char *gids = quadra_pg_int_array(A_, quadra_readable_gids(x, person));
  qj *tl = qj_arr(A_), *cl = qj_arr(A_);
  for (int k = 0; k < tids->n; k++) qj_push(tl, tids->v[k]);
  for (int k = 0; k < ctids->n; k++) qj_push(cl, ctids->v[k]);
  qj *rows = Q(x, quadra_printf(A_, "select q.s, q.o from %s q where q.s = any($1::bigint[]) and q.g = any($2::bigint[]) and q.p = $3 and q.o = any($4::bigint[])",
                                quadra_qsrc(x, version)),
               quadra_pg_int_array(A_, tl), gids, quadra_i(x, ty), quadra_pg_int_array(A_, cl));
  qj *types = qj_obj(A_);
  QJ_EACH(k, r, rows) {
    const char *s = quadra_i(x, qj_gi(r, "s", 0));
    if (!qj_get(types, s)) qj_set(types, s, qj_arr(A_));
    qj_push(qj_get(types, s), qj_get(r, "o"));
  }
  QJ_EACH(k, r, rl) {
    qj *subj = qj_obj(A_);
    long long ct = qj_gi(ctids, qj_gs(r, "class"), -1);
    for (int j = 0; j < tids->n; j++) {
      if (qj_get(out, tids->k[j])) continue;
      qj *ts = qj_get(types, quadra_i(x, qj_i(tids->v[j]))), *t;
      QJ_EACH(m, t, ts) if (qj_i(t) == ct) qj_set(subj, tids->k[j], tids->v[j]);
    }
    if (!subj->n) continue;
    qj *reach = qj_obj(A_);
    for (int j = 0; j < subj->n; j++) {
      qj *s = qj_arr(A_);
      qj_push(s, subj->v[j]);
      qj_set(reach, quadra_i(x, qj_i(subj->v[j])), s);
    }
    qj *st;
    QJ_EACH(m, st, qj_get(r, "via")) {
      long long p = quadra_tid(x, qj_s(qj_at(st, 0)));
      int inv = qj_truthy(qj_at(st, 1));
      qj *nodes = qj_arr(A_);
      for (int j = 0; j < reach->n; j++) {
        qj *n;
        QJ_EACH(q, n, reach->v[j]) nodes->n < 100000 ? (void)qj_push(nodes, n) : (void)0;
      }
      qj *next = qj_obj(A_);
      if (p >= 0 && nodes->n) {
        qj *rr = Q(x, quadra_printf(A_, "select q.%s as f, q.%s as t from %s q join term o on o.id = q.o where q.p = $1 and q.%s = any($2::bigint[]) and q.g = any($3::bigint[]) and o.kind = 1",
                                    inv ? "o" : "s", inv ? "s" : "o", quadra_qsrc(x, version), inv ? "o" : "s"),
                   quadra_i(x, p), quadra_pg_int_array(A_, nodes), gids),
           *e;
        QJ_EACH(q, e, rr) {
          const char *f = quadra_i(x, qj_gi(e, "f", 0));
          if (!qj_get(next, f)) qj_set(next, f, qj_arr(A_));
          qj_push(qj_get(next, f), qj_get(e, "t"));
        }
      }
      qj *nr = qj_obj(A_);
      for (int j = 0; j < reach->n; j++) {
        qj *acc = qj_arr(A_), *n, *t;
        QJ_EACH(q, n, reach->v[j]) QJ_EACH(w, t, qj_get(next, quadra_i(x, qj_i(n)))) acc->n < 100000 ? (void)qj_push(acc, t) : (void)0;
        qj_set(nr, reach->k[j], acc);
      }
      reach = nr;
    }
    qj *targets = qj_arr(A_), *sv = qj_arr(A_);
    for (int j = 0; j < reach->n; j++) {
      qj *n;
      QJ_EACH(q, n, reach->v[j]) qj_push(targets, n);
    }
    for (int j = 0; j < subj->n; j++) qj_push(sv, subj->v[j]);
    qj *arts = lits(x, targets, qj_gs(r, "artifact"), gids, version);
    qj *pg = qj_get(r, "page");
    qj *pages = qj_s(pg) ? lits(x, sv, qj_s(pg), gids, version) : qj_obj(A_);
    qj *dl = qj_get(r, "download");
    qj *dls = dl ? lits(x, sv, qj_gs(dl, "artifact"), gids, version) : qj_obj(A_);
    qj *names = dl && qj_gs(dl, "name") ? lits(x, sv, qj_gs(dl, "name"), gids, version) : qj_obj(A_);
    for (int j = 0; j < subj->n; j++) {
      const char *tk = quadra_i(x, qj_i(subj->v[j]));
      qj *rn = qj_copy(A_, qj_get(reach, tk)), *n;
      const char *sha = 0;
      QJ_EACH(q, n, rn) if (!sha) sha = stored(x, qj_get(arts, quadra_i(x, qj_i(n))) ? qj_get(arts, quadra_i(x, qj_i(n))) : qj_arr(A_));
      if (!sha) continue;
      qj *link = qj_obj(A_);
      const char *url = quadra_printf(A_, "/api/artifacts/%s", sha);
      qj_set(link, "label", qj_get(r, "label"));
      long long page = 0;
      if (pg && pg->t == QJ_INT) page = pg->i;
      else {
        qj *pv = qj_copy(A_, qj_get(pages, tk)), *v;
        qj_sort(pv, qj_cmp_str);
        QJ_EACH(q, v, pv) if (!page && quadra_is_int(quadra_trim(A_, qj_s(v)))) page = atoll(quadra_trim(A_, qj_s(v)));
      }
      if (page) {
        url = quadra_printf(A_, "%s#page=%lld", url, page);
        qj_set(link, "page", qj_int(A_, page));
      }
      qj_set(link, "url", qj_str(A_, url));
      const char *d = dl ? stored(x, qj_get(dls, tk) ? qj_get(dls, tk) : qj_arr(A_)) : 0;
      if (d) {
        qj *nv = qj_copy(A_, qj_get(names, tk) ? qj_get(names, tk) : qj_arr(A_));
        qj_sort(nv, qj_cmp_str);
        const char *nm = qj_len(nv) ? quadra_trim(A_, qj_s(nv->v[0])) : "";
        const char *sl = strrchr(nm, '/');
        nm = sl ? sl + 1 : nm;
        if (!*nm) nm = d;
        qj *dd = qj_obj(A_);
        qj_set(dd, "url", qj_strf(A_, "/api/artifacts/%s?name=%s", d, quadra_urlenc(A_, nm)));
        qj_set(dd, "name", qj_str(A_, nm));
        qj_set(dd, "label", qj_get(dl, "label"));
        qj_set(link, "download", dd);
      }
      qj_set(out, subj->k[j], link);
    }
  }
  return out;
}

qj *quadra_links_attach(quadra_ctx *x, qj *items, const qj *person, long long version) {
  if (!qj_len(qj_path(CFG->raw, "source_links.classes"))) return items;
  qj *views = qj_arr(A_), *f, *iris = qj_arr(A_);
  QJ_EACH(i, f, items) {
    qj *v = qj_get(f, "value"), *s;
    if (qj_gs(v, "kind") && !strcmp(qj_gs(v, "kind"), "iri")) qj_push(views, v);
    QJ_EACH(k, s, qj_get(f, "source")) if (qj_gs(s, "kind") && !strcmp(qj_gs(s, "kind"), "iri")) qj_push(views, s);
  }
  QJ_EACH(i, f, views) qj_push(iris, qj_get(f, "iri"));
  qj *got = quadra_links_resolve(x, iris, person, version);
  QJ_EACH(i, f, views) if (qj_get(got, qj_gs(f, "iri"))) qj_set(f, "link", qj_get(got, qj_gs(f, "iri")));
  return items;
}
