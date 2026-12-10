#include "catalog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ontology.h"

#define CFG (x->app->cfg)

struct quadra_catalog {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  pthread_t th;
  int running, pending;
  const char *url, *token, *peer_token, *public_url;
  int check;
  char *cache;
  double cache_at;
  char *last_error, *registered;
};

static const char *trim_slash(quadra_arena *a, const char *s) {
  char *t = quadra_strdup(a, s ? s : "");
  size_t n = strlen(t);
  while (n && t[n - 1] == '/') t[--n] = 0;
  return t;
}

int quadra_catalog_on(quadra_app *app) { return app->catalog && *app->catalog->url; }
const char *quadra_catalog_peer_token(quadra_app *app) { return app->catalog ? app->catalog->peer_token : ""; }

static qj *auth(quadra_ctx *x, const char *tok) {
  qj *h = qj_obj(A_);
  if (tok && *tok) qj_set(h, "Authorization", qj_strf(A_, "Bearer %s", tok));
  return h;
}

qj *quadra_catalog_entries(quadra_ctx *x, int fresh, quadra_err *e) {
  quadra_catalog *c = x->app->catalog;
  pthread_mutex_lock(&c->mu);
  char *cached = c->cache && !fresh && quadra_now_ms() - c->cache_at < 5000 ? quadra_strdup(A_, c->cache) : 0;
  pthread_mutex_unlock(&c->mu);
  if (cached) return qj_parse(A_, cached, strlen(cached), e);
  qj *r = quadra_http_json(A_, "GET", quadra_printf(A_, "%s/catalog", c->url), auth(x, c->peer_token), 0, 5000, e);
  if (!r) return 0;
  qj *s = qj_get(r, "servers");
  if (!qj_is(s, QJ_ARR)) {
    quadra_fail(e, 503, "catalog answered without servers");
    return 0;
  }
  pthread_mutex_lock(&c->mu);
  free(c->cache);
  c->cache = strdup(qj_text(A_, s));
  c->cache_at = quadra_now_ms();
  pthread_mutex_unlock(&c->mu);
  return s;
}

static qj *payload(quadra_ctx *x) {
  quadra_catalog *c = x->app->catalog;
  qj *graphs = qj_arr(A_), *lg = quadra_cfg_listed_graphs(CFG, A_);
  qj *keys = qj_arr(A_);
  for (int i = 0; i < lg->n; i++) qj_push(keys, qj_str(A_, lg->k[i]));
  qj_sort(keys, qj_cmp_str);
  qj *k;
  QJ_EACH(i, k, keys) {
    qj *g = qj_get(lg, qj_s(k));
    if (qj_gb(g, "ontology")) continue;
    const char *key = qj_gs(g, "key");
    const char *kind = qj_gs(g, "module") ? qj_gs(g, "module") : key;
    const char *sl = strchr(key, '/');
    const char *label = qj_gs(g, "label") ? qj_gs(g, "label")
                                          : sl && !qj_gs(g, "prefix") ? quadra_printf(A_, "%s %s", quadra_cfg_kind_label(CFG, kind), sl + 1) : quadra_cfg_kind_label(CFG, kind);
    qj *o = qj_obj(A_);
    qj_set(o, "key", qj_str(A_, key));
    qj_set(o, "iri", qj_get(g, "iri"));
    qj_set(o, "kind", qj_str(A_, kind));
    qj_set(o, "label", qj_str(A_, label));
    if (qj_gs(g, "prefix")) qj_set(o, "prefix", qj_get(g, "prefix"));
    qj_push(graphs, o);
  }
  qj *ns = qj_arr(A_), *n;
  QJ_EACH(i, n, CFG->namespaces) qj_push(ns, qj_get(n, "iri"));
  qj *onto = qj_arr(A_);
  quadra_pinned *p = quadra_ontology_active(x->app);
  if (p) {
    qj *pt;
    QJ_EACH(i, pt, quadra_pinned_parts(x, p)) {
      qj *o = qj_obj(A_);
      static const char *ks[] = {"name", "namespace", "repo", "ref", "commit", "upper", 0};
      for (int j = 0; ks[j]; j++) qj_set(o, ks[j], qj_get(pt, ks[j]));
      qj_push(onto, o);
    }
  }
  qj *o = qj_obj(A_);
  qj_set(o, "server", qj_str(A_, CFG->server_id));
  qj_set(o, "label", qj_str(A_, CFG->name));
  qj_set(o, "team", qj_str(A_, qj_gs(CFG->instance, "team") ? qj_gs(CFG->instance, "team") : CFG->name));
  qj_set(o, "endpoint", qj_str(A_, *c->public_url ? quadra_printf(A_, "%s/sparql", c->public_url) : ""));
  qj_set(o, "url", qj_str(A_, c->public_url));
  qj_set(o, "namespaces", ns);
  qj_set(o, "graphs", graphs);
  qj_set(o, "head", qj_int(A_, quadra_head(x)));
  qj_set(o, "ontology", onto);
  return o;
}

static int do_register(quadra_ctx *x) {
  quadra_catalog *c = x->app->catalog;
  jmp_buf jb;
  x->jb = &jb;
  if (setjmp(jb)) {
    pthread_mutex_lock(&c->mu);
    free(c->last_error);
    c->last_error = strdup(x->err.msg);
    pthread_mutex_unlock(&c->mu);
    quadra_ctx_reset(x);
    return -1;
  }
  qj *body = payload(x);
  quadra_err e = {0};
  qj *r = quadra_http_json(A_, "PUT", quadra_printf(A_, "%s/catalog/%s", c->url, CFG->server_id), auth(x, c->token), body, 5000, &e);
  pthread_mutex_lock(&c->mu);
  free(c->last_error);
  c->last_error = r ? 0 : strdup(e.msg);
  if (r) {
    free(c->registered);
    c->registered = strdup(qj_text(A_, body));
    free(c->cache);
    c->cache = 0;
  }
  pthread_mutex_unlock(&c->mu);
  quadra_ctx_reset(x);
  return r ? 0 : -1;
}

static void *reg_loop(void *arg) {
  quadra_app *app = arg;
  quadra_catalog *c = app->catalog;
  quadra_ctx x;
  quadra_ctx_init(&x, app);
  double delay = 200;
  for (;;) {
    int ok = do_register(&x) == 0;
    pthread_mutex_lock(&c->mu);
    if (ok) {
      delay = 200;
      while (!c->pending && !app->stopping && c->running) pthread_cond_wait(&c->cv, &c->mu);
    } else {
      struct timespec ts;
      clock_gettime(CLOCK_REALTIME, &ts);
      long long ns = ts.tv_nsec + (long long)(delay * 1e6);
      ts.tv_sec += (time_t)(ns / 1000000000LL);
      ts.tv_nsec = (long)(ns % 1000000000LL);
      while (!c->pending && !app->stopping && c->running && !pthread_cond_timedwait(&c->cv, &c->mu, &ts)) {
      }
      delay = delay * 2 > 30000 ? 30000 : delay * 2;
    }
    c->pending = 0;
    int stop = app->stopping || !c->running;
    pthread_mutex_unlock(&c->mu);
    if (stop) break;
  }
  quadra_ctx_free(&x);
  return 0;
}

void quadra_catalog_start(quadra_ctx *x) {
  quadra_app *app = x->app;
  quadra_catalog *c = calloc(1, sizeof *c);
  if (!c) abort();
  pthread_mutex_init(&c->mu, 0);
  pthread_cond_init(&c->cv, 0);
  quadra_arena *a = &app->perm;
  qj *cc = CFG->catalog;
  c->url = trim_slash(a, qj_gs(cc, "url"));
  c->token = quadra_strdup(a, qj_gs(cc, "token") ? qj_gs(cc, "token") : "");
  c->peer_token = quadra_strdup(a, qj_gs(cc, "peer_token") ? qj_gs(cc, "peer_token") : "");
  c->public_url = trim_slash(a, qj_gs(CFG->instance, "url"));
  c->check = qj_get(cc, "check_links") ? qj_truthy(qj_get(cc, "check_links")) : 1;
  app->catalog = c;
  if (*c->url && app->do_register) {
    c->running = 1;
    pthread_create(&c->th, 0, reg_loop, app);
  }
}

void quadra_catalog_stop(quadra_app *app) {
  quadra_catalog *c = app->catalog;
  if (!c || !c->running) return;
  pthread_mutex_lock(&c->mu);
  c->running = 0;
  pthread_cond_broadcast(&c->cv);
  pthread_mutex_unlock(&c->mu);
  pthread_join(c->th, 0);
}

void quadra_catalog_publish(quadra_app *app) {
  quadra_catalog *c = app->catalog;
  if (!c || !c->running) return;
  pthread_mutex_lock(&c->mu);
  c->pending = 1;
  pthread_cond_broadcast(&c->cv);
  pthread_mutex_unlock(&c->mu);
}

qj *quadra_catalog_status(quadra_ctx *x) {
  quadra_catalog *c = x->app->catalog;
  qj *o = qj_obj(A_);
  if (!quadra_catalog_on(x->app)) {
    qj_set(o, "enabled", qj_bool(A_, 0));
    return o;
  }
  quadra_err e = {0};
  qj *servers = quadra_catalog_entries(x, 1, &e);
  pthread_mutex_lock(&c->mu);
  int reg = c->registered != 0;
  const char *le = c->last_error ? quadra_strdup(A_, c->last_error) : 0;
  pthread_mutex_unlock(&c->mu);
  qj_set(o, "enabled", qj_bool(A_, 1));
  qj_set(o, "url", qj_str(A_, c->url));
  qj_set(o, "server", qj_str(A_, CFG->server_id));
  qj_set(o, "registered", qj_bool(A_, reg));
  qj_set(o, "register_error", le ? qj_str(A_, le) : qj_null(A_));
  qj_set(o, "error", servers ? qj_null(A_) : qj_str(A_, e.msg));
  qj_set(o, "servers", servers ? servers : qj_arr(A_));
  return o;
}

qj *quadra_catalog_endpoints(quadra_ctx *x) {
  qj *out = qj_obj(A_);
  if (!quadra_catalog_on(x->app)) return out;
  quadra_err e = {0};
  qj *s = quadra_catalog_entries(x, 0, &e), *en;
  QJ_EACH(i, en, s) if (qj_gs(en, "endpoint") && *qj_gs(en, "endpoint")) qj_set(out, qj_gs(en, "endpoint"), en);
  return out;
}

static qj *owner(quadra_ctx *x, qj *entries, const char *iri) {
  qj *best = 0, *e, *n;
  size_t bl = 0;
  int have = 0;
  QJ_EACH(i, e, entries) {
    if (!strcmp(qj_gs(e, "server") ? qj_gs(e, "server") : "", CFG->server_id)) continue;
    QJ_EACH(k, n, qj_get(e, "namespaces")) if (quadra_starts(iri, qj_s(n)) && (!have || strlen(qj_s(n)) > bl)) {
      best = e;
      bl = strlen(qj_s(n));
      have = 1;
    }
  }
  return best;
}

static qj *msg(quadra_ctx *x, const char *rule, const char *m) {
  qj *o = qj_obj(A_);
  qj_set(o, "rule", qj_str(A_, rule));
  qj_set(o, "message", qj_str(A_, m));
  return o;
}

static int std_prefix(const char *i) {
  for (int k = 0; quadra_std_prefixes[k][0]; k++)
    if (quadra_starts(i, quadra_std_prefixes[k][1])) return 1;
  static const char *allow[] = {Q_SKOS, Q_DCT, Q_PROV, Q_OBO, 0};
  for (int k = 0; allow[k]; k++)
    if (quadra_starts(i, allow[k])) return 1;
  return 0;
}

qj *quadra_catalog_check_links(quadra_ctx *x, const qj *edits) {
  quadra_catalog *c = x->app->catalog;
  qj *out = qj_arr(A_);
  if (!quadra_catalog_on(x->app) || !c->check) return out;
  quadra_pinned *onto = quadra_ontology_active(x->app);
  qj *want = qj_obj(A_), *e;
  QJ_EACH(i, e, edits) {
    if (strcmp(qj_s(qj_at(e, 0)), "+")) continue;
    const char *p = quadra_iri_of(A_, qj_s(qj_at(e, 3)));
    for (int pos = 2; pos <= 4; pos += 2) {
      const char *t = qj_s(qj_at(e, pos));
      if (!t || t[0] != '<') continue;
      const char *iri = quadra_iri_of(A_, t);
      int own = 0;
      qj *n;
      QJ_EACH(k, n, CFG->namespaces) if (quadra_starts(iri, qj_gs(n, "iri"))) own = 1;
      if (own || (onto && quadra_pinned_in_ns(onto, iri)) || std_prefix(iri)) continue;
      if (!qj_get(want, iri)) qj_set(want, iri, qj_bool(A_, onto && p && quadra_pinned_link_pred(onto, p) && pos == 4));
    }
  }
  if (!want->n) return out;
  quadra_err er = {0};
  qj *entries = quadra_catalog_entries(x, 0, &er);
  if (!entries) {
    int must = 0;
    for (int i = 0; i < want->n; i++) must |= qj_truthy(want->v[i]);
    if (must) {
      const char *kind = strchr(er.msg, ':') ? quadra_strndup(A_, er.msg, (size_t)(strchr(er.msg, ':') - er.msg)) : "ConnectError";
      qj_push(out, msg(x, "catalog", quadra_printf(A_, "catalog %s is unreachable: %s", c->url, kind)));
    }
    return out;
  }
  qj *by = qj_obj(A_);
  for (int i = 0; i < want->n; i++) {
    qj *en = owner(x, entries, want->k[i]);
    if (en) {
      const char *sv = qj_gs(en, "server");
      if (!qj_get(by, sv)) qj_set(by, sv, qj_arr(A_));
      qj_push(qj_get(by, sv), qj_str(A_, want->k[i]));
    } else if (qj_truthy(want->v[i]))
      qj_push(out, msg(x, "unknown-namespace", quadra_printf(A_, "<%s> is in no namespace listed in the catalog", want->k[i])));
  }
  for (int i = 0; i < by->n; i++) {
    qj *en = 0, *en2;
    QJ_EACH(k, en2, entries) if (!strcmp(qj_gs(en2, "server") ? qj_gs(en2, "server") : "", by->k[i])) en = en2;
    const char *ep = qj_gs(en, "endpoint") ? qj_gs(en, "endpoint") : "";
    const char *label = qj_gs(en, "label") ? qj_gs(en, "label") : by->k[i];
    qj *iris = by->v[i];
    qj_sort(iris, qj_cmp_str);
    qj *found = qj_arr(A_);
    int failed = 0;
    for (int s = 0; s < iris->n && !failed; s += 200) {
      quadra_buf q = {0};
      quadra_buf_put(&q, "SELECT DISTINCT ?s WHERE { VALUES ?s { ");
      for (int k = s; k < iris->n && k < s + 200; k++) quadra_buf_printf(&q, "%s<%s>", k > s ? " " : "", qj_s(iris->v[k]));
      quadra_buf_put(&q, " } { ?s ?p ?o } }");
      const char *form = quadra_printf(A_, "query=%s", quadra_urlenc(A_, q.p));
      quadra_buf_free(&q);
      qj *h = auth(x, c->peer_token);
      qj_set(h, "Accept", qj_str(A_, "application/sparql-results+json"));
      quadra_http_resp resp;
      quadra_err he = {0};
      if (quadra_http_request(A_, "POST", ep, h, form, strlen(form), "application/x-www-form-urlencoded", 10000, &resp, &he) || resp.status >= 400) {
        const char *kind = he.msg[0] ? (strchr(he.msg, ':') ? quadra_strndup(A_, he.msg, (size_t)(strchr(he.msg, ':') - he.msg)) : he.msg) : "HTTPStatusError";
        qj_push(out, msg(x, "catalog", quadra_printf(A_, "%s (%s) did not answer: %s", label, ep, kind)));
        failed = 1;
        break;
      }
      qj *js = qj_parse(A_, resp.body, resp.len, &he), *b;
      QJ_EACH(k, b, qj_path(js, "results.bindings")) qj_push(found, qj_path(b, "s.value"));
    }
    if (failed) continue;
    qj *iri;
    QJ_EACH(k, iri, iris) if (!qj_has_str(found, qj_s(iri))) qj_push(out, msg(x, "dangling-link", quadra_printf(A_, "<%s> does not exist in %s", qj_s(iri), label)));
  }
  return out;
}

int quadra_catalog_init(quadra_ctx *x, quadra_catalog_server *s) {
  X0(x, "create table if not exists catalog_entry (server text primary key, data jsonb not null, at timestamptz not null)");
  (void)s;
  return 0;
}

static const char *bearer(quadra_req *r) {
  const char *h = quadra_req_header(r, "authorization");
  if (h && !strncasecmp(h, "bearer ", 7)) return h + 7;
  return "";
}

void quadra_catalog_handle(void *ctx, quadra_ctx *x, quadra_req *r) {
  quadra_catalog_server *s = ctx;
  jmp_buf jb;
  x->jb = &jb;
  if (setjmp(jb)) {
    qj *o = qj_obj(A_);
    qj_set(o, "error", qj_str(A_, x->err.msg));
    quadra_resp_json(r, x->err.status >= 400 ? x->err.status : 500, o, 0);
    return;
  }
  qj *o = qj_obj(A_);
  if (!strcmp(r->path, "/catalog") && !strcmp(r->method, "GET")) {
    qj *rows = Q0(x, "select server, data, at from catalog_entry order by server"), *row, *out = qj_arr(A_);
    QJ_EACH(i, row, rows) {
      qj *d = qj_get(row, "data");
      qj_set(d, "registered", qj_get(row, "at"));
      qj_push(out, d);
    }
    qj_set(o, "servers", out);
    quadra_resp_json(r, 200, o, 0);
    return;
  }
  if (!strcmp(r->path, "/catalog/resolve")) {
    const char *iri = quadra_req_param(r, "iri");
    qj *rows = Q0(x, "select data from catalog_entry"), *row, *best = 0, *n;
    size_t bl = 0;
    QJ_EACH(i, row, rows) QJ_EACH(k, n, qj_path(row, "data.namespaces")) if (iri && quadra_starts(iri, qj_s(n)) && (!best || strlen(qj_s(n)) > bl)) {
      best = qj_get(row, "data");
      bl = strlen(qj_s(n));
    }
    if (!best) {
      qj_set(o, "error", qj_str(A_, "not found"));
      quadra_resp_json(r, 404, o, 0);
      return;
    }
    qj_set(o, "server", qj_get(best, "server"));
    qj_set(o, "label", qj_get(best, "label") ? qj_get(best, "label") : qj_null(A_));
    qj_set(o, "endpoint", qj_get(best, "endpoint") ? qj_get(best, "endpoint") : qj_null(A_));
    quadra_resp_json(r, 200, o, 0);
    return;
  }
  if (quadra_starts(r->path, "/catalog/") && (!strcmp(r->method, "PUT") || !strcmp(r->method, "DELETE"))) {
    const char *sid = r->path + 9;
    if (qj_len(s->tokens) && !qj_has_str(s->tokens, bearer(r))) {
      qj_set(o, "error", qj_str(A_, "sign in required"));
      quadra_resp_json(r, 401, o, 0);
      return;
    }
    if (!strcmp(r->method, "DELETE")) {
      X(x, "delete from catalog_entry where server = $1", sid);
      qj_set(o, "deleted", qj_str(A_, sid));
      quadra_resp_json(r, 200, o, 0);
      return;
    }
    quadra_err e = {0};
    qj *d = quadra_req_body(r, A_, &e) ? 0 : qj_parse(A_, r->body, r->body_len, &e);
    if (!d || d->t != QJ_OBJ) {
      qj_set(o, "error", qj_str(A_, "JSON body required"));
      quadra_resp_json(r, 400, o, 0);
      return;
    }
    if (!qj_gs(d, "server") || strcmp(qj_gs(d, "server"), sid)) {
      qj_set(o, "error", qj_str(A_, "server id in body and path differ"));
      quadra_resp_json(r, 400, o, 0);
      return;
    }
    X(x, "insert into catalog_entry (server, data, at) values ($1, $2::jsonb, now()) on conflict (server) do update set data = excluded.data, at = excluded.at", sid,
      qj_text(A_, d));
    qj_set(o, "server", qj_str(A_, sid));
    qj_set(o, "graphs", qj_int(A_, qj_len(qj_get(d, "graphs"))));
    quadra_resp_json(r, 200, o, 0);
    return;
  }
  qj_set(o, "error", qj_str(A_, "not found"));
  quadra_resp_json(r, 404, o, 0);
}
