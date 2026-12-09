#include "seed.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>

#include "changes.h"
#include "yaml.h"

#define CFG (x->app->cfg)

static int cmp_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static const char *art(quadra_ctx *x, const char *dir, const char *name) {
  size_t n;
  char *d = quadra_read_file(A_, quadra_printf(A_, "%s/data/%s", dir, name), &n);
  if (!d) quadra_raise(x, 400, "seed: cannot read %s/data/%s", dir, name);
  return quadra_put_artifact(x, d, n);
}

static qj *P(quadra_ctx *x, const char *id) {
  qj *p = quadra_cfg_person(CFG, id);
  if (!p) quadra_raise(x, 400, "seed: unknown person %s", id ? id : "");
  return qj_copy(A_, p);
}

qj *quadra_seed(quadra_ctx *x, const char *dir) {
  size_t n;
  char *t = quadra_read_file(A_, quadra_printf(A_, "%s/seed.yaml", dir), &n);
  if (!t) quadra_raise(x, 400, "seed: %s/seed.yaml not found", dir);
  quadra_err e = {0};
  qj *plan = quadra_yaml_parse(A_, t, n, &e);
  if (!plan) quadra_raise(x, 400, "seed: %s", e.msg);
  long long us;
  if (qj_gs(plan, "start") && !quadra_parse_iso(qj_gs(plan, "start"), &us)) quadra_clock_set(x->app, us);
  qj *out = qj_arr(A_), *step;
  QJ_EACH(i, step, qj_get(plan, "steps")) {
    if (qj_gi(step, "advance_ms", 0)) quadra_clock_advance(x->app, qj_gi(step, "advance_ms", 0));
    const char *kind = qj_gs(step, "do");
    if (!kind) continue;
    if (!strcmp(kind, "files")) {
      const char *d = quadra_printf(A_, "%s/%s", dir, qj_gs(step, "dir"));
      DIR *dh = opendir(d);
      if (!dh) quadra_raise(x, 400, "seed: cannot open %s", d);
      char *names[4096];
      int nn = 0;
      struct dirent *de;
      while ((de = readdir(dh)) && nn < 4096)
        if (de->d_name[0] != '.') names[nn++] = quadra_strdup(A_, de->d_name);
      closedir(dh);
      qsort(names, (size_t)nn, sizeof *names, cmp_name);
      for (int k = 0; k < nn; k++) {
        size_t fl;
        char *data = quadra_read_file(A_, quadra_printf(A_, "%s/%s", d, names[k]), &fl);
        if (!data || strcmp(quadra_put_artifact(x, data, fl), names[k])) quadra_raise(x, 400, "seed step failed: %s does not hash to its name", names[k]);
      }
    } else if (!strcmp(kind, "migrate") || !strcmp(kind, "base")) {
      qj *items = qj_arr(A_), *it;
      QJ_EACH(k, it, qj_get(step, "items")) {
        qj *c = qj_copy(A_, it), *f, *arts = qj_arr(A_);
        QJ_EACH(j, f, qj_get(it, "files")) qj_push(arts, qj_str(A_, art(x, dir, qj_s(f))));
        qj_del(c, "files");
        qj_set(c, "artifacts", arts);
        qj_push(items, c);
      }
      qj *r = quadra_cs_migrate(x, items, P(x, qj_gs(step, "as")), !strcmp(kind, "migrate")), *v;
      QJ_EACH(k, v, r) qj_push(out, v);
    } else if (!strcmp(kind, "import")) {
      qj *params = qj_obj(A_);
      qj_set(params, "artifact", qj_str(A_, art(x, dir, qj_gs(step, "file"))));
      qj_set(params, "filename", qj_get(step, "file"));
      qj_set(params, "derived", qj_str(A_, qj_gs(step, "derived") ? qj_gs(step, "derived") : "exclude"));
      qj_set(params, "title", qj_get(step, "title") ? qj_get(step, "title") : qj_null(A_));
      qj *v = quadra_cs_propose(x, "importRdf", params, P(x, qj_gs(step, "as")), qj_gs(step, "title"), "", 0, 0, 0);
      qj_push(out, qj_get(v, "ref"));
    } else if (!strcmp(kind, "release")) {
      const char *v = qj_get(step, "version") ? quadra_i(x, qj_gi(step, "version", 0)) : quadra_i(x, quadra_head(x));
      X(x, "insert into release (name, version, by, at) values ($1, $2, $3, $4::timestamptz)", qj_gs(step, "name"), v, qj_gs(step, "as"), quadra_now(x));
    } else if (!strcmp(kind, "propose")) {
      qj *v = quadra_cs_propose(x, qj_gs(step, "action"), qj_get(step, "params") ? qj_get(step, "params") : qj_obj(A_), P(x, qj_gs(step, "as")), qj_gs(step, "title"),
                                qj_gs(step, "note") ? qj_gs(step, "note") : "", qj_get(step, "origin"), 0, qj_get(step, "meta"));
      qj_push(out, qj_get(v, "ref"));
      long long id = qj_gi(v, "id", 0);
      qj *c;
      QJ_EACH(k, c, qj_get(step, "comments")) {
        quadra_clock_advance(x->app, qj_gi(c, "advance_ms", 0));
        quadra_cs_comment(x, quadra_printf(A_, "cs:%lld", id), P(x, qj_gs(c, "as")), qj_gs(c, "body"), 0);
      }
      QJ_EACH(k, c, qj_get(step, "decisions")) quadra_cs_decide(x, id, P(x, qj_gs(c, "as")), qj_gs(c, "decision"), qj_gs(c, "note") ? qj_gs(c, "note") : "");
      QJ_EACH(k, c, qj_get(step, "checks"))
      quadra_cs_post_check(x, id, P(x, qj_gs(c, "as")), qj_gs(c, "name"), qj_gs(c, "state"), qj_gs(c, "summary"), qj_gs(c, "details_url"));
    } else if (!strcmp(kind, "query")) {
      X(x, "insert into saved_query (name, body, owner, owner_kind, scope, created) values ($1, $2, $3, $4, $5, $6::timestamptz)", qj_gs(step, "name"), qj_gs(step, "body"),
        qj_gs(step, "as"), quadra_cfg_kind_of(CFG, P(x, qj_gs(step, "as"))), qj_gs(step, "scope") ? qj_gs(step, "scope") : "", quadra_now(x));
    } else if (!strcmp(kind, "watch")) {
      X(x, "insert into watch values ($1, $2) on conflict do nothing", qj_gs(step, "as"), qj_gs(step, "target"));
    }
  }
  if (!qj_gb(plan, "keep_clock")) quadra_clock_set(x->app, 0);
  return out;
}
