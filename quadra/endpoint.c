#include "endpoint.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "catalog.h"
#include "federate.h"
#include "query.h"
#include "vectors.h"

#define CFG (x->app->cfg)
#define NRUNS 128

struct quadra_runs {
  struct {
    char key[192];
    PGconn *pg;
    int cancelled;
  } run[NRUNS];
  char cancelled[NRUNS][192];
};

static quadra_runs *runs(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  if (!app->runs) {
    app->runs = calloc(1, sizeof *app->runs);
    if (!app->runs) abort();
  }
  pthread_mutex_unlock(&app->mu);
  return app->runs;
}

int quadra_cancel_run(quadra_app *app, const char *run) {
  quadra_runs *R = runs(app);
  int hit = 0;
  pthread_mutex_lock(&app->mu);
  for (int i = 0; i < NRUNS; i++)
    if (R->run[i].key[0] && !strcmp(R->run[i].key, run)) {
      R->run[i].cancelled = 1;
      PGcancel *c = R->run[i].pg ? PQgetCancel(R->run[i].pg) : 0;
      char eb[256];
      if (c) {
        PQcancel(c, eb, sizeof eb);
        PQfreeCancel(c);
      }
      hit = 1;
    }
  if (!hit)
    for (int i = 0; i < NRUNS; i++)
      if (!R->cancelled[i][0]) {
        snprintf(R->cancelled[i], sizeof R->cancelled[i], "%s", run);
        break;
      }
  pthread_mutex_unlock(&app->mu);
  return hit;
}

static int run_begin(quadra_app *app, const char *run, PGconn *pg) {
  quadra_runs *R = runs(app);
  int cancelled = 0;
  pthread_mutex_lock(&app->mu);
  for (int i = 0; i < NRUNS; i++)
    if (!strcmp(R->cancelled[i], run)) {
      R->cancelled[i][0] = 0;
      cancelled = 1;
    }
  if (!cancelled)
    for (int i = 0; i < NRUNS; i++)
      if (!R->run[i].key[0]) {
        snprintf(R->run[i].key, sizeof R->run[i].key, "%s", run);
        R->run[i].pg = pg;
        R->run[i].cancelled = 0;
        break;
      }
  pthread_mutex_unlock(&app->mu);
  return cancelled;
}

static int run_end(quadra_app *app, const char *run) {
  quadra_runs *R = runs(app);
  int c = 0;
  pthread_mutex_lock(&app->mu);
  for (int i = 0; i < NRUNS; i++)
    if (R->run[i].key[0] && !strcmp(R->run[i].key, run)) {
      c |= R->run[i].cancelled;
      R->run[i].pg = 0;
      R->run[i].key[0] = 0;
    }
  pthread_mutex_unlock(&app->mu);
  return c;
}

static int run_conn(quadra_app *app, const char *run, PGconn *pg) {
  quadra_runs *R = runs(app);
  int c = 0;
  pthread_mutex_lock(&app->mu);
  for (int i = 0; i < NRUNS; i++)
    if (R->run[i].key[0] && !strcmp(R->run[i].key, run)) {
      R->run[i].pg = pg;
      c |= R->run[i].cancelled;
    }
  pthread_mutex_unlock(&app->mu);
  return c;
}

static int has_service(const char *t) {
  for (const char *p = t; *p; p++)
    if (!strncasecmp(p, "SERVICE", 7)) return 1;
  return 0;
}

static const char *rewrite(quadra_ctx *x, const char *text, const qj *lim, qj **used) {
  *used = 0;
  if (!has_service(text)) return text;
  qj *eps = quadra_catalog_endpoints(x), *u;
  QJ_EACH(i, u, qj_path(CFG->raw, "federation.endpoints")) qj_set(eps, qj_s(u), qj_obj(A_));
  quadra_err e = {0};
  const char *t = quadra_federate(A_, text, eps, quadra_catalog_peer_token(x->app), (int)qj_gi(lim, "timeout_ms", 10000), used, &e);
  if (!t) quadra_raise(x, 400, "%s", e.msg);
  return t;
}

static void settings(quadra_ctx *x, const char *text, quadra_query_opts *o, const qj *person) {
  qj *pairs = quadra_vectors_settings(x, text, person), *p;
  if (!qj_len(pairs)) return;
  const char **s = quadra_alloc(A_, sizeof *s * (size_t)(2 * pairs->n));
  QJ_EACH(i, p, pairs) {
    s[2 * i] = qj_s(qj_at(p, 0));
    s[2 * i + 1] = qj_s(qj_at(p, 1));
  }
  o->settings = s;
  o->nsettings = pairs->n;
}

const char *quadra_vis_sql(quadra_ctx *x, const qj *person) {
  if (x->vis_bad) quadra_raise(x, x->vis_err.status ? x->vis_err.status : 400, "%s", x->vis_err.msg);
  qj *rm = quadra_cfg_readable_markings(CFG, A_, person), *m;
  quadra_buf b = {0};
  quadra_buf_put(&b, "select gr.id from graph gr where gr.id = 0 or exists (select 1 from graph_meta m where m.gid = gr.id and m.marking in (''");
  qj *ms = qj_arr(A_);
  QJ_EACH(i, m, rm) if (*qj_s(m)) qj_push(ms, m);
  qj_sort(ms, qj_cmp_str);
  QJ_EACH(i, m, ms) {
    quadra_buf_put(&b, ", ");
    quadra_buf_sqlstr(&b, qj_s(m));
  }
  quadra_buf_put(&b, ")");
  if (x->vis_asof) {
    quadra_buf_put(&b, " and (m.valid_from is null or m.valid_from <= ");
    quadra_buf_sqlstr(&b, x->vis_asof);
    quadra_buf_put(&b, "::timestamptz) and (m.valid_to is null or m.valid_to > ");
    quadra_buf_sqlstr(&b, x->vis_asof);
    quadra_buf_put(&b, "::timestamptz)");
  }
  if (qj_len(x->vis_hide)) {
    quadra_buf_put(&b, " and m.gid not in (select unnest(quadra_hidden_gids(array[''");
    QJ_EACH(i, m, x->vis_hide) {
      quadra_buf_put(&b, ", ");
      quadra_buf_sqlstr(&b, qj_s(m));
    }
    quadra_buf_put(&b, "]::text[])))");
  }
  quadra_buf_put(&b, ")");
  qj *gp;
  int npre = 0;
  quadra_buf pb = {0};
  QJ_EACH(i, gp, CFG->graph_prefixes) {
    const char *mk = qj_gs(qj_get(CFG->modules, qj_s(qj_at(gp, 1))), "marking");
    if (!qj_has_str(rm, mk ? mk : "")) continue;
    quadra_buf_put(&pb, " or starts_with(t.lex, ");
    quadra_buf_sqlstr(&pb, qj_s(qj_at(gp, 0)));
    quadra_buf_put(&pb, ")");
    npre++;
  }
  if (npre)
    quadra_buf_printf(&b, " or (not exists (select 1 from graph_meta m where m.gid = gr.id) and exists (select 1 from term t where t.id = gr.id and t.kind = 1 and (false%s)))",
                      pb.p);
  quadra_buf_free(&pb);
  return quadra_buf_take(&b, A_);
}

static void acl_for(quadra_ctx *x, const qj *person, quadra_query_opts *o) {
  quadra_sync_graphs(x);
  quadra_sync_graph_meta(x);
  o->allow_sql = quadra_vis_sql(x, person);
}

static void lim_opts(quadra_ctx *x, const qj *lim, quadra_query_opts *o, int cost) {
  o->timeout_ms = (int)qj_gi(lim, "timeout_ms", 10000);
  o->max_patterns = (int)qj_gi(lim, "max_patterns", 30);
  if (cost) o->max_cost = qj_d(qj_get(lim, "max_cost"));
  o->base = CFG->base_iri;
  o->union_default = 1;
}

static void engine_fail(quadra_ctx *x, quadra_err *e, int cancelled) {
  if (cancelled || strstr(e->msg, "due to user request")) {
    qj *ex = qj_obj(A_);
    qj_set(ex, "cancelled", qj_bool(A_, 1));
    quadra_raise_extra(x, 400, ex, "Query cancelled");
  }
  quadra_raise_extra(x, 400, e->extra, "%s", e->msg);
}

static qj *paged(quadra_ctx *x, quadra_conn *c, const quadra_idrows *pr, double t0, quadra_err *e) {
  qj *rows = quadra_idrows_decode(c, pr, A_, e);
  if (!rows) engine_fail(x, e, 0);
  qj *o = qj_obj(A_);
  qj_set(o, "form", qj_str(A_, quadra_form_name(pr->form)));
  if (pr->form == SP_Q_SELECT) {
    qj *vs = qj_arr(A_);
    for (int i = 0; i < pr->nvars; i++) qj_push(vs, qj_str(A_, pr->vars[i]));
    qj_set(o, "vars", vs);
    qj_set(o, "rows", rows);
  } else qj_set(o, "triples", rows);
  qj_set(o, "truncated", qj_bool(A_, pr->truncated));
  qj_set(o, "cost", qj_num(A_, (double)(long long)(pr->cost * 10 + 0.5) / 10));
  qj_set(o, "total", qj_int(A_, pr->total));
  qj_set(o, "ms", qj_int(A_, (long long)(quadra_now_ms() - t0 + 0.5)));
  return o;
}

static qj *app_query(quadra_ctx *x, const char *text0, const qj *person, long long version, long long limit, const char *run, long long page, long long size) {
  int cancelled = run && *run ? run_begin(x->app, run, 0) : 0;
  if (cancelled) engine_fail(x, &x->err, 1);
  jmp_buf jb, *old = x->jb;
  if (run && *run) {
    if (setjmp(jb)) {
      x->jb = old;
      if (x->ro) PQclear(PQexec(x->ro->pg, "set application_name = 'quadra-ro'"));
      if (run_end(x->app, run)) engine_fail(x, &x->err, 1);
      quadra_reraise(x);
    }
    x->jb = &jb;
  }
  quadra_conn *c = quadra_ro(x);
  if (run && *run) {
    const char *vals[1] = {quadra_printf(A_, "quadra-run:%.40s", run)};
    quadra_err ae = {0};
    quadra_exec_cmd(c->pg, "select set_config('application_name', $1, false)", 1, vals, 0, &ae);
    if (run_conn(x->app, run, c->pg)) quadra_raise(x, 400, "Query cancelled");
  }
  qj *lim = quadra_cfg_limits_for(CFG, A_, person), *fed;
  const char *text = rewrite(x, text0, lim, &fed);
  quadra_query_opts o;
  quadra_query_opts_init(&o);
  o.as_of = version;
  lim_opts(x, lim, &o, 1);
  acl_for(x, person, &o);
  o.limit = limit > 0 ? limit : qj_gi(lim, "page_rows", 10000);
  int pg = page > 0 && !fed;
  long long pc = page > 1000000000 ? 1000000000 : page, from = (pc - 1) * size, to = pc * size;
  const char *key = 0;
  double t0 = quadra_now_ms();
  if (pg ? !strstr(text, "similar") && !strstr(text, "knn") : version >= 0 && !fed) {
    quadra_buf k = {0};
    quadra_buf_printf(&k, "%s%c%lld%c%s", text, 0, version, 0, o.allow_sql);
    quadra_buf_printf(&k, "%c%lld", 0, limit);
    if (pg) quadra_buf_printf(&k, "%cids%c%lld%c%lld", 0, 0, quadra_head(x), 0, o.limit);
    char h[65];
    quadra_sha256_hex(k.p, k.n, h);
    quadra_buf_free(&k);
    key = quadra_strdup(A_, h);
    quadra_idrows pr;
    qj *hit = pg ? (quadra_qcache_ids_page(x->app, key, from, to, A_, &pr) ? qj_null(A_) : 0) : quadra_qcache_get(x->app, key, A_);
    if (hit) {
      if (run && *run) {
        x->jb = old;
        PQclear(PQexec(c->pg, "set application_name = 'quadra-ro'"));
        run_end(x->app, run);
      }
      if (!pg) return hit;
      quadra_err e = {0};
      return paged(x, c, &pr, t0, &e);
    }
  }
  settings(x, text, &o, person);
  t0 = quadra_now_ms();
  quadra_err e = {0};
  qj *r = 0;
  quadra_idrows ir = {0};
  int got_ids = 0;
  if (pg) {
    o.ids = 1;
    quadra_plan p;
    if (!quadra_query_plan(c, text, strlen(text), &o, A_, &p, &e)) {
      if (p.form == SP_Q_ASK) r = quadra_plan_result(c, &p, o.limit, A_, &e);
      else got_ids = !quadra_query_ids(c, &p, o.limit, &ir, &e);
      quadra_query_end(c);
    }
  } else r = quadra_query_json(c, text, strlen(text), &o, A_, &e);
  if (run && *run) {
    x->jb = old;
    PQclear(PQexec(c->pg, "set application_name = 'quadra-ro'"));
    if (run_end(x->app, run)) {
      if (got_ids) quadra_idrows_free(&ir);
      engine_fail(x, &e, 1);
    }
  }
  if (got_ids) {
    quadra_idrows pr;
    quadra_idrows_slice(A_, &ir, from, to, &pr);
    if (key) quadra_qcache_ids_put(x->app, key, &ir);
    else quadra_idrows_free(&ir);
    return paged(x, c, &pr, t0, &e);
  }
  if (!r) engine_fail(x, &e, 0);
  qj_set(r, "ms", qj_int(A_, (long long)(quadra_now_ms() - t0 + 0.5)));
  if (fed) qj_set(r, "services", fed);
  if (key && !pg) quadra_qcache_put(x->app, key, r);
  return r;
}

qj *quadra_app_query(quadra_ctx *x, const char *text, const qj *person, long long version, long long limit, const char *run) {
  return app_query(x, text, person, version, limit, run, 0, 0);
}

qj *quadra_app_query_page(quadra_ctx *x, const char *text, const qj *person, long long version, const char *run, long long page, long long size) {
  return app_query(x, text, person, version, 0, run, page, size);
}

qj *quadra_sparql_rows(quadra_ctx *x, const char *text, long long version) {
  quadra_query_opts o;
  quadra_query_opts_init(&o);
  o.union_default = 1;
  o.as_of = version;
  settings(x, text, &o, 0);
  quadra_err e = {0};
  qj *r = quadra_query_json(quadra_ro(x), text, strlen(text), &o, A_, &e);
  if (!r) engine_fail(x, &e, 0);
  qj *out = qj_arr(A_), *row, *vars = qj_get(r, "vars");
  QJ_EACH(i, row, qj_get(r, "rows")) {
    qj *d = qj_obj(A_);
    for (int k = 0; k < qj_len(vars); k++)
      if (qj_s(qj_at(row, k))) qj_set(d, qj_s(vars->v[k]), qj_at(row, k));
    qj_push(out, d);
  }
  return out;
}

qj *quadra_app_explain(quadra_ctx *x, const char *text, const qj *person, long long version, int analyze) {
  qj *lim = quadra_cfg_limits_for(CFG, A_, person), *fed;
  text = rewrite(x, text, lim, &fed);
  quadra_query_opts o;
  quadra_query_opts_init(&o);
  o.as_of = version;
  lim_opts(x, lim, &o, 0);
  acl_for(x, person, &o);
  settings(x, text, &o, person);
  quadra_conn *c = quadra_ro(x);
  quadra_plan p;
  quadra_err e = {0};
  if (quadra_query_plan(c, text, strlen(text), &o, A_, &p, &e)) engine_fail(x, &e, 0);
  qj *lines = quadra_query_explain(c, &p, analyze, A_, &e);
  qj *who = lines ? quadra_exec(A_, c->pg, "select current_user as user, current_setting('transaction_read_only') = 'on' as read_only", 0, 0, &e) : 0;
  quadra_query_end(c);
  if (!lines || !who) quadra_raise(x, 400, "%s", e.msg);
  qj *out = qj_obj(A_);
  qj_set(out, "sql", qj_str(A_, p.sql));
  qj_set(out, "plan", lines);
  qj_set(out, "cost", qj_num(A_, (double)(long long)(p.cost * 10 + 0.5) / 10));
  qj_set(out, "user", qj_get(qj_at(who, 0), "user"));
  qj_set(out, "read_only", qj_get(qj_at(who, 0), "read_only"));
  return out;
}

qj *quadra_sparql_json(quadra_ctx *x, const qj *r) {
  qj *o = qj_obj(A_);
  if (!strcmp(qj_gs(r, "form"), "ask")) {
    qj_set(o, "head", qj_obj(A_));
    qj_set(o, "boolean", qj_get(r, "boolean"));
    return o;
  }
  qj *head = qj_obj(A_), *vars = qj_get(r, "vars"), *b = qj_arr(A_), *row;
  qj_set(head, "vars", vars);
  qj_set(o, "head", head);
  QJ_EACH(i, row, qj_get(r, "rows")) {
    qj *d = qj_obj(A_);
    for (int k = 0; k < qj_len(vars); k++)
      if (qj_s(qj_at(row, k))) qj_set(d, qj_s(vars->v[k]), quadra_term_parse(A_, qj_s(qj_at(row, k))));
    qj_push(b, d);
  }
  qj *res = qj_obj(A_);
  qj_set(res, "bindings", b);
  qj_set(o, "results", res);
  return o;
}

static void xesc(quadra_buf *b, const char *s) {
  for (; *s; s++) {
    if (*s == '&') quadra_buf_put(b, "&amp;");
    else if (*s == '<') quadra_buf_put(b, "&lt;");
    else if (*s == '>') quadra_buf_put(b, "&gt;");
    else quadra_buf_putc(b, *s);
  }
}

static void xml_binding(quadra_ctx *x, quadra_buf *b, const char *k, const char *nt) {
  qj *t = quadra_term_parse(A_, nt);
  const char *ty = qj_gs(t, "type"), *v = qj_gs(t, "value");
  if (!strcmp(ty, "uri")) {
    quadra_buf_printf(b, "<binding name=\"%s\"><uri>", k);
    xesc(b, v);
    quadra_buf_put(b, "</uri></binding>");
  } else if (!strcmp(ty, "bnode")) {
    quadra_buf_printf(b, "<binding name=\"%s\"><bnode>", k);
    xesc(b, v);
    quadra_buf_put(b, "</bnode></binding>");
  } else {
    quadra_buf_printf(b, "<binding name=\"%s\"><literal", k);
    if (qj_gs(t, "xml:lang")) quadra_buf_printf(b, " xml:lang=\"%s\"", qj_gs(t, "xml:lang"));
    else if (qj_gs(t, "datatype")) quadra_buf_printf(b, " datatype=\"%s\"", qj_gs(t, "datatype"));
    quadra_buf_putc(b, '>');
    xesc(b, v);
    quadra_buf_put(b, "</literal></binding>");
  }
}

static void csv_row(quadra_ctx *x, quadra_buf *b, const char *const *vals, int n, int tsv) {
  for (int i = 0; i < n; i++) {
    if (i) quadra_buf_putc(b, tsv ? '\t' : ',');
    const char *v = vals[i] ? (tsv ? vals[i] : quadra_term_value(A_, vals[i])) : "";
    if (!v) v = "";
    int q = strchr(v, tsv ? '\t' : ',') || strchr(v, '"') || strchr(v, '\n') || (!tsv && strchr(v, '\r')) || (n == 1 && !*v);
    if (!q) quadra_buf_put(b, v);
    else {
      quadra_buf_putc(b, '"');
      for (const char *p = v; *p; p++) {
        if (*p == '"') quadra_buf_putc(b, '"');
        quadra_buf_putc(b, *p);
      }
      quadra_buf_putc(b, '"');
    }
  }
  quadra_buf_put(b, tsv ? "\n" : "\r\n");
}

static int qn_ok(const char *q) {
  if (!q || !isalpha((unsigned char)q[0])) return 0;
  const char *c = strchr(q, ':');
  if (!c) return 0;
  for (const char *p = q + 1; p < c; p++)
    if (!(isalnum((unsigned char)*p) || (unsigned char)*p >= 0x80 || strchr("_-.", *p))) return 0;
  const char *l = c + 1;
  if (!*l || !(isalnum((unsigned char)*l) || (unsigned char)*l >= 0x80 || *l == '_' || *l == ':')) return 0;
  for (const char *p = l; *p; p++)
    if (!(isalnum((unsigned char)*p) || (unsigned char)*p >= 0x80 || strchr("_-.:", *p))) return 0;
  return q[strlen(q) - 1] != '.';
}

static const char *ttl_term(quadra_ctx *x, const char *nt) {
  if (nt[0] != '<') return nt;
  const char *q = quadra_cfg_qname(CFG, A_, quadra_iri_of(A_, nt));
  return qn_ok(q) ? q : nt;
}

static qj *jsonld_node(quadra_ctx *x, const char *s, const char *p, const char *o) {
  qj *t = quadra_term_parse(A_, o), *n = qj_obj(A_);
  qj_set(n, "@id", qj_str(A_, s[0] == '<' ? quadra_iri_of(A_, s) : s));
  if (!strcmp(p, "<" Q_RDF_TYPE ">")) {
    qj *a = qj_arr(A_);
    qj_push(a, qj_get(t, "value"));
    qj_set(n, "@type", a);
    return n;
  }
  qj *v = qj_obj(A_);
  const char *ty = qj_gs(t, "type");
  if (!strcmp(ty, "uri")) qj_set(v, "@id", qj_get(t, "value"));
  else if (!strcmp(ty, "bnode")) qj_set(v, "@id", qj_strf(A_, "_:%s", qj_gs(t, "value")));
  else {
    qj_set(v, "@value", qj_get(t, "value"));
    if (qj_gs(t, "datatype")) qj_set(v, "@type", qj_get(t, "datatype"));
    if (qj_gs(t, "xml:lang")) qj_set(v, "@language", qj_get(t, "xml:lang"));
  }
  qj *a = qj_arr(A_);
  qj_push(a, v);
  qj_set(n, quadra_iri_of(A_, p), a);
  return n;
}

static const char *ttl_head(quadra_ctx *x) {
  quadra_reg *r = quadra_cfg_reg(CFG);
  qj *by = qj_obj(A_);
  for (int i = r->prefixes.n; i-- > 0;) qj_set(by, r->prefixes.v[i].name, qj_str(A_, r->prefixes.v[i].iri));
  qj *names = qj_arr(A_);
  for (int i = 0; i < by->n; i++) qj_push(names, qj_str(A_, by->k[i]));
  qj_sort(names, qj_cmp_str);
  quadra_buf b = {0};
  qj *n;
  QJ_EACH(i, n, names) quadra_buf_printf(&b, "@prefix %s: <%s> .\n", qj_s(n), qj_gs(by, qj_s(n)));
  quadra_buf_putc(&b, '\n');
  return quadra_buf_take(&b, A_);
}

static void turtle_full(quadra_ctx *x, quadra_buf *out, const qj *triples) {
  qj *by = qj_obj(A_), *t;
  QJ_EACH(i, t, triples) {
    const char *s = qj_s(qj_at(t, 0)), *p = qj_s(qj_at(t, 1)), *o = qj_s(qj_at(t, 2));
    qj *ps = qj_get(by, s);
    if (!ps) qj_set(by, s, ps = qj_obj(A_));
    qj *os = qj_get(ps, p);
    if (!os) qj_set(ps, p, os = qj_arr(A_));
    if (!qj_has_str(os, o)) qj_push(os, qj_str(A_, o));
  }
  qj *used = qj_arr(A_);
  quadra_buf body = {0};
  qj *subs = qj_arr(A_);
  for (int i = 0; i < by->n; i++) qj_push(subs, qj_str(A_, by->k[i]));
  qj_sort(subs, qj_cmp_str);
  qj *sv;
  QJ_EACH(i, sv, subs) {
    qj *ps = qj_get(by, qj_s(sv));
    qj *preds = qj_arr(A_);
    for (int k = 0; k < ps->n; k++)
      if (!strcmp(ps->k[k], "<" Q_RDF_TYPE ">")) qj_push(preds, qj_str(A_, ps->k[k]));
    qj *rest = qj_arr(A_);
    for (int k = 0; k < ps->n; k++)
      if (strcmp(ps->k[k], "<" Q_RDF_TYPE ">")) qj_push(rest, qj_str(A_, ps->k[k]));
    qj_sort(rest, qj_cmp_str);
    qj *pp;
    QJ_EACH(k, pp, rest) qj_push(preds, pp);
    if (i) quadra_buf_putc(&body, '\n');
    const char *terms3[1];
    (void)terms3;
#define SH(nt) short_ttl(x, nt, used)
    quadra_buf_printf(&body, "%s\n", ttl_term(x, qj_s(sv)));
    QJ_EACH(k, pp, preds) {
      const char *p = qj_s(pp);
      qj *os = qj_get(ps, p), *ov, *shs = qj_arr(A_);
      QJ_EACH(j, ov, os) {
        const char *o = qj_s(ov);
        const char *sh = o;
        if (o[0] == '<') sh = ttl_term(x, o);
        else if (o[0] == '"') {
          qj *tt = quadra_term_parse(A_, o);
          const char *dt = qj_gs(tt, "datatype"), *val = qj_gs(tt, "value");
          if (dt && !strcmp(dt, Q_XSD "integer") && quadra_is_int(val)) sh = val;
          else if (dt && !strcmp(dt, Q_XSD "boolean") && (!strcmp(val, "true") || !strcmp(val, "false"))) sh = val;
          else if (dt) {
            const char *q = quadra_cfg_qname(CFG, A_, dt);
            if (q && qn_ok(q)) {
              sh = quadra_printf(A_, "\"%s\"^^%s", quadra_nt_esc(A_, val), q);
              const char *pfx = quadra_strndup(A_, q, (size_t)(strchr(q, ':') - q));
              if (!qj_has_str(used, pfx)) qj_push(used, qj_str(A_, pfx));
            }
          }
        }
        qj_push(shs, qj_str(A_, sh));
        const char *c = strchr(sh, ':');
        if (sh[0] != '<' && sh[0] != '"' && c && qn_ok(sh)) {
          const char *pfx = quadra_strndup(A_, sh, (size_t)(c - sh));
          if (!qj_has_str(used, pfx)) qj_push(used, qj_str(A_, pfx));
        }
      }
      qj_sort(shs, qj_cmp_str);
      const char *pt = !strcmp(p, "<" Q_RDF_TYPE ">") ? "a" : ttl_term(x, p);
      quadra_buf_printf(&body, "%s    %s ", k ? " ;\n" : "", pt);
      QJ_EACH(j, ov, shs) quadra_buf_printf(&body, "%s%s", j ? ",\n        " : "", qj_s(ov));
    }
    quadra_buf_put(&body, " .\n");
  }
  qj *u;
  qj *allq = qj_arr(A_);
  QJ_EACH(i, sv, subs) {
    const char *q = ttl_term(x, qj_s(sv));
    if (q[0] != '<' && strchr(q, ':')) qj_push(allq, qj_str(A_, quadra_strndup(A_, q, (size_t)(strchr(q, ':') - q))));
  }
  QJ_EACH(i, u, allq) if (!qj_has_str(used, qj_s(u))) qj_push(used, u);
  for (int i = 0; i < by->n; i++) {
    qj *ps = by->v[i];
    for (int k = 0; k < ps->n; k++) {
      if (!strcmp(ps->k[k], "<" Q_RDF_TYPE ">")) continue;
      const char *q = ttl_term(x, ps->k[k]);
      if (q[0] != '<' && strchr(q, ':')) {
        const char *pfx = quadra_strndup(A_, q, (size_t)(strchr(q, ':') - q));
        if (!qj_has_str(used, pfx)) qj_push(used, qj_str(A_, pfx));
      }
    }
  }
  qj_sort(used, qj_cmp_str);
  quadra_reg *rg = quadra_cfg_reg(CFG);
  QJ_EACH(i, u, used) {
    const char *iri = quadra_prefix_iri(&rg->prefixes, qj_s(u));
    if (iri) quadra_buf_printf(out, "@prefix %s: <%s> .\n", qj_s(u), iri);
  }
  if (used->n) quadra_buf_putc(out, '\n');
  quadra_buf_putn(out, body.p ? body.p : "", body.n);
  quadra_buf_free(&body);
}

const char *quadra_sparql_format(quadra_ctx *x, const qj *r, const char *accept, size_t *n, const char **ctype) {
  quadra_buf b = {0};
  const char *form = qj_gs(r, "form");
  if (!strcmp(form, "construct") || !strcmp(form, "describe")) {
    qj *tr = qj_get(r, "triples"), *t;
    if (strstr(accept, "json")) {
      qj *nodes = qj_obj(A_);
      QJ_EACH(i, t, tr) {
        const char *s = qj_s(qj_at(t, 0)), *p = qj_s(qj_at(t, 1)), *o = qj_s(qj_at(t, 2));
        qj *node = qj_get(nodes, s);
        if (!node) {
          node = qj_obj(A_);
          qj_set(node, "@id", qj_str(A_, s[0] == '<' ? quadra_iri_of(A_, s) : s));
          qj_set(nodes, s, node);
        }
        qj *tt = quadra_term_parse(A_, o);
        if (!strcmp(p, "<" Q_RDF_TYPE ">")) {
          if (!qj_get(node, "@type")) qj_set(node, "@type", qj_arr(A_));
          qj_push(qj_get(node, "@type"), qj_get(tt, "value"));
        } else {
          qj *v = qj_obj(A_);
          if (!strcmp(qj_gs(tt, "type"), "uri")) qj_set(v, "@id", qj_get(tt, "value"));
          else {
            qj_set(v, "@value", qj_get(tt, "value"));
            if (qj_gs(tt, "datatype")) qj_set(v, "@type", qj_get(tt, "datatype"));
            if (qj_gs(tt, "xml:lang")) qj_set(v, "@language", qj_get(tt, "xml:lang"));
          }
          const char *k = quadra_iri_of(A_, p);
          if (!qj_get(node, k)) qj_set(node, k, qj_arr(A_));
          qj_push(qj_get(node, k), v);
        }
      }
      qj *keys = qj_arr(A_), *out = qj_arr(A_), *k;
      for (int i = 0; i < nodes->n; i++) qj_push(keys, qj_str(A_, nodes->k[i]));
      qj_sort(keys, qj_cmp_str);
      QJ_EACH(i, k, keys) qj_push(out, qj_get(nodes, qj_s(k)));
      qj_emit(&b, out);
      *ctype = "application/ld+json";
    } else if (strstr(accept, "n-quads") || strstr(accept, "n-triples")) {
      QJ_EACH(i, t, tr) quadra_buf_printf(&b, "%s %s %s .\n", qj_s(qj_at(t, 0)), qj_s(qj_at(t, 1)), qj_s(qj_at(t, 2)));
      *ctype = "application/n-triples";
    } else {
      turtle_full(x, &b, tr);
      *ctype = "text/turtle";
    }
  } else if (strstr(accept, "text/csv") || strstr(accept, "text/tab-separated-values")) {
    int tsv = strstr(accept, "tab") != 0;
    if (!strcmp(form, "ask")) {
      quadra_buf_put(&b, qj_gb(r, "boolean") ? "true\n" : "false\n");
      *ctype = "text/csv";
    } else {
      qj *vars = qj_get(r, "vars"), *row;
      const char **hv = quadra_alloc(A_, sizeof *hv * (size_t)(qj_len(vars) + 1));
      for (int i = 0; i < qj_len(vars); i++) hv[i] = tsv ? quadra_printf(A_, "?%s", qj_s(vars->v[i])) : qj_s(vars->v[i]);
      for (int i = 0; i < qj_len(vars); i++) {
        if (i) quadra_buf_putc(&b, tsv ? '\t' : ',');
        quadra_buf_put(&b, hv[i]);
      }
      quadra_buf_put(&b, tsv ? "\n" : "\r\n");
      QJ_EACH(i, row, qj_get(r, "rows")) {
        const char **vals = quadra_alloc(A_, sizeof *vals * (size_t)(qj_len(row) + 1));
        for (int k = 0; k < qj_len(row); k++) vals[k] = qj_s(row->v[k]);
        csv_row(x, &b, vals, qj_len(row), tsv);
      }
      *ctype = tsv ? "text/tab-separated-values" : "text/csv";
    }
  } else if (strstr(accept, "sparql-results+xml")) {
    quadra_buf_put(&b, "<?xml version=\"1.0\"?>\n<sparql xmlns=\"http://www.w3.org/2005/sparql-results#\"><head>");
    qj *vars = qj_get(r, "vars"), *row, *v;
    QJ_EACH(i, v, vars) quadra_buf_printf(&b, "<variable name=\"%s\"/>", qj_s(v));
    quadra_buf_put(&b, "</head>");
    if (!strcmp(form, "ask")) quadra_buf_printf(&b, "<boolean>%s</boolean>", qj_gb(r, "boolean") ? "true" : "false");
    else {
      quadra_buf_put(&b, "<results>");
      QJ_EACH(i, row, qj_get(r, "rows")) {
        quadra_buf_put(&b, "<result>");
        for (int k = 0; k < qj_len(vars); k++)
          if (qj_s(qj_at(row, k))) xml_binding(x, &b, qj_s(vars->v[k]), qj_s(qj_at(row, k)));
        quadra_buf_put(&b, "</result>");
      }
      quadra_buf_put(&b, "</results>");
    }
    quadra_buf_put(&b, "</sparql>");
    *ctype = "application/sparql-results+xml";
  } else {
    qj_emit(&b, quadra_sparql_json(x, r));
    *ctype = "application/sparql-results+json";
  }
  *n = b.n;
  return quadra_buf_take(&b, A_);
}

static const char *STREAM_TYPES[] = {"application/sparql-results+json", "application/sparql-results+xml", "text/csv", "text/tab-separated-values",
                                     "application/n-triples", "application/n-quads", "text/turtle", "application/ld+json", 0};

int quadra_stream_accept(const char *accept) {
  for (int i = 0; STREAM_TYPES[i]; i++)
    if (strstr(accept, STREAM_TYPES[i])) return 1;
  return 0;
}

typedef struct {
  quadra_ctx *x;
  quadra_req *r;
  quadra_buf b;
  int fmt, first, tsv, form;
  const quadra_plan *p;
  int boolean;
  quadra_arena tmp;
  long rows;
} streamer;

enum { F_JSON, F_XML, F_CSV, F_LD, F_TTL, F_NT };

static int flush(streamer *s, int force) {
  if (s->b.n && (force || s->b.n > 65536)) {
    int rc = quadra_resp_write(s->r, s->b.p, s->b.n);
    s->b.n = 0;
    return rc;
  }
  return 0;
}

static int stream_row(void *ctx, const char *const *vals, int n) {
  streamer *s = ctx;
  quadra_ctx tx = *s->x;
  tx.a = s->tmp;
  quadra_ctx *x = &tx;
  if (s->form == SP_Q_ASK) {
    s->boolean = !strcmp(vals[0], "true");
    return 0;
  }
  switch (s->fmt) {
    case F_JSON: {
      quadra_buf_put(&s->b, s->first ? "" : ",\n");
      quadra_buf_putc(&s->b, '{');
      int k = 0;
      for (int i = 0; i < n; i++) {
        if (!vals[i]) continue;
        if (k++) quadra_buf_putc(&s->b, ',');
        qj_emit_str(&s->b, s->p->vars[i], strlen(s->p->vars[i]));
        quadra_buf_putc(&s->b, ':');
        qj_emit(&s->b, quadra_term_parse(A_, vals[i]));
      }
      quadra_buf_putc(&s->b, '}');
      break;
    }
    case F_XML:
      quadra_buf_put(&s->b, "<result>");
      for (int i = 0; i < n; i++)
        if (vals[i]) xml_binding(x, &s->b, s->p->vars[i], vals[i]);
      quadra_buf_put(&s->b, "</result>\n");
      break;
    case F_CSV: csv_row(x, &s->b, vals, n, s->tsv); break;
    case F_LD:
      quadra_buf_put(&s->b, s->first ? "" : ",\n");
      qj_emit(&s->b, jsonld_node(x, vals[0], vals[1], vals[2]));
      break;
    case F_TTL:
      quadra_buf_printf(&s->b, "%s %s %s .\n", ttl_term(x, vals[0]), !strcmp(vals[1], "<" Q_RDF_TYPE ">") ? "a" : ttl_term(x, vals[1]), ttl_term(x, vals[2]));
      break;
    default: quadra_buf_printf(&s->b, "%s %s %s .\n", vals[0], vals[1], vals[2]);
  }
  s->first = 0;
  s->tmp = tx.a;
  if (++s->rows % 1000 == 0) quadra_arena_reset(&s->tmp);
  return flush(s, 0);
}

void quadra_sparql_stream(quadra_ctx *x, quadra_req *r, const char *text, const qj *person, long long version, const char *accept) {
  qj *lim = quadra_cfg_limits_for(CFG, A_, person), *fed;
  text = rewrite(x, text, lim, &fed);
  quadra_query_opts o;
  quadra_query_opts_init(&o);
  o.as_of = version;
  lim_opts(x, lim, &o, 1);
  acl_for(x, person, &o);
  settings(x, text, &o, person);
  quadra_conn *c = quadra_ro(x);
  quadra_plan p;
  quadra_err e = {0};
  if (quadra_query_plan(c, text, strlen(text), &o, A_, &p, &e)) engine_fail(x, &e, 0);
  streamer s = {x, r, {0}, F_JSON, 1, 0, p.form, &p, 0, {0}, 0};
  const char *mt;
  const char *head = "", *tail = "";
  if (p.form == SP_Q_CONSTRUCT || p.form == SP_Q_DESCRIBE) {
    if (strstr(accept, "ld+json")) {
      mt = "application/ld+json";
      s.fmt = F_LD;
      head = "[";
      tail = "]\n";
    } else {
      mt = strstr(accept, "n-quads") ? "application/n-quads" : strstr(accept, "n-triples") ? "application/n-triples" : "text/turtle";
      s.fmt = !strcmp(mt, "text/turtle") ? F_TTL : F_NT;
      if (s.fmt == F_TTL) head = ttl_head(x);
    }
  } else if (p.form == SP_Q_ASK) {
    mt = strstr(accept, "text/csv") || strstr(accept, "tab-separated") ? "text/csv" : strstr(accept, "results+xml") ? "application/sparql-results+xml" : "application/sparql-results+json";
  } else if (strstr(accept, "text/csv") || strstr(accept, "tab-separated")) {
    s.tsv = strstr(accept, "tab-separated") != 0;
    mt = s.tsv ? "text/tab-separated-values" : "text/csv";
    s.fmt = F_CSV;
    quadra_buf hb = {0};
    for (int i = 0; i < p.nvars; i++) quadra_buf_printf(&hb, "%s%s%s", i ? (s.tsv ? "\t" : ",") : "", s.tsv ? "?" : "", p.vars[i]);
    quadra_buf_put(&hb, s.tsv ? "\n" : "\r\n");
    head = quadra_buf_take(&hb, A_);
  } else if (strstr(accept, "results+xml")) {
    mt = "application/sparql-results+xml";
    s.fmt = F_XML;
    quadra_buf hb = {0};
    quadra_buf_put(&hb, "<?xml version=\"1.0\"?>\n<sparql xmlns=\"http://www.w3.org/2005/sparql-results#\"><head>");
    for (int i = 0; i < p.nvars; i++) quadra_buf_printf(&hb, "<variable name=\"%s\"/>", p.vars[i]);
    quadra_buf_put(&hb, "</head><results>\n");
    head = quadra_buf_take(&hb, A_);
    tail = "</results></sparql>\n";
  } else {
    mt = "application/sparql-results+json";
    quadra_buf hb = {0};
    quadra_buf_put(&hb, "{\"head\": {\"vars\": [");
    for (int i = 0; i < p.nvars; i++) {
      if (i) quadra_buf_put(&hb, ", ");
      qj_emit_str(&hb, p.vars[i], strlen(p.vars[i]));
    }
    quadra_buf_put(&hb, "]}, \"results\": {\"bindings\": [\n");
    head = quadra_buf_take(&hb, A_);
    tail = "]}}\n";
  }
  quadra_resp_start(r, 200, mt, "X-Onto-Truncated: 0\r\nX-Onto-Streamed: 1\r\n", -1);
  if (p.form != SP_Q_ASK) quadra_resp_write(r, head, strlen(head));
  int rc = quadra_query_rows(c, &p, 0, 2000, stream_row, &s, &e);
  quadra_query_end(c);
  if (p.form == SP_Q_ASK) {
    const char *b = s.boolean ? "true" : "false";
    if (!strcmp(mt, "text/csv")) quadra_buf_printf(&s.b, "%s\n", b);
    else if (strstr(mt, "xml")) quadra_buf_printf(&s.b, "<?xml version=\"1.0\"?>\n<sparql xmlns=\"http://www.w3.org/2005/sparql-results#\"><head></head><boolean>%s</boolean></sparql>\n", b);
    else quadra_buf_printf(&s.b, "{\"head\": {}, \"boolean\": %s}", b);
  } else if (!rc) quadra_buf_put(&s.b, tail);
  flush(&s, 1);
  quadra_buf_free(&s.b);
  quadra_arena_reset(&s.tmp);
  if (rc && rc != -1) quadra_log(QUADRA_DEBUG, "stream: %s", e.msg);
}
