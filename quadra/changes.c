#include "changes.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "catalog.h"
#include "http.h"
#include "ix.h"
#include "load.h"
#include "ontology.h"
#include "rules.h"
#include "query.h"
#include "update.h"

#define CFG (x->app->cfg)

static const char *S(const qj *o, const char *k) {
  const char *s = qj_gs(o, k);
  return s ? s : "";
}

const char *quadra_cs_ref(quadra_ctx *x, long long id) { return quadra_printf(A_, "CS-%lld", id); }

static int empty(const qj *v) { return !v || v->t == QJ_NULL || (v->t == QJ_STR && !v->str.len); }

static const char *graph_map(quadra_ctx *x) {
  quadra_buf b = {0};
  qj *n;
  QJ_EACH(i, n, CFG->ns_sorted) {
    const char *g = quadra_cfg_graph_iri_for(CFG, A_, S(n, "iri"));
    if (!g) continue;
    if (b.n) quadra_buf_putc(&b, ' ');
    quadra_buf_printf(&b, "%s=%s", S(n, "iri"), g);
  }
  return quadra_buf_take(&b, A_);
}

const char *quadra_put_artifact(quadra_ctx *x, const char *data, size_t n) {
  char h[65];
  quadra_sha256_hex(data, n, h);
  const char *p = quadra_printf(A_, "%s/%s", x->app->adir, h);
  if (!quadra_is_file(p)) {
    const char *tmp = quadra_printf(A_, "%s/.put-%d-%s", x->app->adir, (int)getpid(), h);
    if (quadra_write_file(tmp, data, n) || rename(tmp, p)) quadra_raise(x, 500, "cannot store artifact %s", h);
  }
  return quadra_strdup(A_, h);
}

const char *quadra_artifact_path(quadra_ctx *x, const char *h) {
  int ok = h && strlen(h) == 64;
  for (int i = 0; ok && i < 64; i++)
    if (!((h[i] >= '0' && h[i] <= '9') || (h[i] >= 'a' && h[i] <= 'f'))) ok = 0;
  if (!ok) quadra_raise(x, 400, "bad artifact hash");
  const char *p = quadra_printf(A_, "%s/%s", x->app->adir, h);
  if (!quadra_is_file(p)) quadra_raise(x, 404, "artifact not found");
  return p;
}

static qj *derived_rules(quadra_ctx *x) {
  qj *out = qj_arr(A_);
  for (int di = 0; di < qj_len(CFG->derived); di++) {
    qj *d = CFG->derived->v[di], *gg = quadra_cfg_graph(CFG, CFG->derived->k[di]);
    if (!gg || !qj_truthy(d)) continue;
    quadra_buf c = {0};
    qj *ns;
    int nc = 0;
    QJ_EACH(k, ns, qj_get(d, "subject_namespaces")) {
      quadra_buf_printf(&c, "%sSTRSTARTS(STR(?s), \"%s\")", nc++ ? " || " : "", qj_s(ns));
    }
    qj *preds = qj_get(d, "predicates"), *ons = qj_get(d, "object_namespaces");
    if (qj_len(preds)) {
      quadra_buf_printf(&c, "%s(?p IN (", nc++ ? " || " : "");
      qj *p;
      QJ_EACH(k, p, preds) quadra_buf_printf(&c, "%s<%s>", k ? ", " : "", qj_s(p));
      quadra_buf_put(&c, ")");
      if (qj_len(ons)) {
        quadra_buf_put(&c, " && (");
        QJ_EACH(k, p, ons) quadra_buf_printf(&c, "%sSTRSTARTS(STR(?o), \"%s\")", k ? " || " : "", qj_s(p));
        quadra_buf_put(&c, ")");
      }
      quadra_buf_put(&c, ")");
    }
    qj *o = qj_obj(A_);
    qj_set(o, "graph", qj_get(gg, "iri"));
    qj_set(o, "key", qj_str(A_, CFG->derived->k[di]));
    qj_set(o, "cond", qj_strf(A_, "(%s)", nc ? quadra_buf_take(&c, A_) : (quadra_buf_free(&c), "false")));
    qj_push(out, o);
  }
  return out;
}

static const char *route_import(quadra_ctx *x, const char *path, const char *default_graph, const char *derived) {
  quadra_buf b = {0};
  char h[65];
  quadra_sha256_hex(path, strlen(path), h);
  h[12] = 0;
  const char *stage = quadra_printf(A_, "urn:onto:staging:%s", h);
  quadra_buf_printf(&b, "LOAD <file://%s> INTO GRAPH <%s>", path, stage);
  qj *dg = derived_rules(x), *d;
  quadra_buf dc = {0};
  QJ_EACH(i, d, dg) quadra_buf_printf(&dc, "%s%s", i ? " || " : "", S(d, "cond"));
  const char *dcond = dc.n ? quadra_buf_take(&dc, A_) : (quadra_buf_free(&dc), "false");
  if (derived && !strcmp(derived, "only")) {
    QJ_EACH(i, d, dg) quadra_buf_printf(&b, " ;\nINSERT { GRAPH <%s> { ?s ?p ?o } } WHERE { GRAPH <%s> { ?s ?p ?o } FILTER(%s) }", S(d, "graph"), stage, S(d, "cond"));
  } else {
    qj *seen = qj_arr(A_), *targets = qj_obj(A_), *n;
    QJ_EACH(i, n, CFG->ns_sorted) {
      const char *iri = S(n, "iri");
      const char *g = quadra_cfg_graph_iri_for(CFG, A_, iri);
      if (!g) continue;
      qj *gr = quadra_cfg_graph(CFG, quadra_cfg_graph_key_for(CFG, A_, iri));
      if (qj_gb(gr, "derived")) {
        qj_push(seen, qj_str(A_, iri));
        continue;
      }
      quadra_buf c = {0};
      quadra_buf_printf(&c, "(STRSTARTS(STR(?s), \"%s\")", iri);
      qj *sn;
      QJ_EACH(k, sn, seen) quadra_buf_printf(&c, " && !STRSTARTS(STR(?s), \"%s\")", qj_s(sn));
      quadra_buf_put(&c, ")");
      if (!qj_get(targets, g)) qj_set(targets, g, qj_arr(A_));
      qj_push(qj_get(targets, g), qj_str(A_, quadra_buf_take(&c, A_)));
      qj_push(seen, qj_str(A_, iri));
    }
    for (int i = 0; i < targets->n; i++) {
      quadra_buf c = {0};
      qj *cd;
      QJ_EACH(k, cd, targets->v[i]) quadra_buf_printf(&c, "%s%s", k ? " || " : "", qj_s(cd));
      quadra_buf_printf(&b, " ;\nINSERT { GRAPH <%s> { ?s ?p ?o } } WHERE { GRAPH <%s> { ?s ?p ?o } FILTER((%s) && !(%s)) }", targets->k[i], stage, c.p, dcond);
      quadra_buf_free(&c);
    }
    if (default_graph && *default_graph) {
      quadra_buf c = {0};
      QJ_EACH(i, n, CFG->ns_sorted) quadra_buf_printf(&c, "%sSTRSTARTS(STR(?s), \"%s\")", i ? " || " : "", S(n, "iri"));
      quadra_buf_printf(&b, " ;\nINSERT { GRAPH <%s> { ?s ?p ?o } } WHERE { GRAPH <%s> { ?s ?p ?o } FILTER(!(%s) && !(%s)) }", default_graph, stage,
                        c.n ? c.p : "false", dcond);
      quadra_buf_free(&c);
    }
  }
  quadra_buf_printf(&b, " ;\nDROP SILENT GRAPH <%s>", stage);
  return quadra_buf_take(&b, A_);
}

qj *quadra_ensure_graph(quadra_ctx *x, const char *key, const qj *person) {
  qj *g = quadra_cfg_graph(CFG, key);
  if (g) return g;
  if (!quadra_cfg_dynamic_key(CFG, key)) quadra_raise(x, 400, "unknown graph %s", key);
  g = quadra_cfg_add_graph(CFG, key, 0);
  char *kind = quadra_strdup(A_, key);
  *strchr(kind, '/') = 0;
  X(x, "insert into data_graph (key, kind, created_by, at) values ($1, $2, $3, $4::timestamptz) on conflict do nothing", key, kind,
    qj_gs(person, "id") ? qj_gs(person, "id") : "data-graph-server", quadra_now(x));
  return g;
}

const char *quadra_graph_param(quadra_ctx *x, const char *v, const qj *person) {
  if (!v || !*v) return 0;
  size_t n = strlen(v);
  if (v[0] == '<' && n >= 2) v = quadra_strndup(A_, v + 1, n - 2);
  qj *g = quadra_cfg_graph(CFG, v);
  if (g) return S(g, "iri");
  if (quadra_cfg_graph_by_iri(CFG, v)) return v;
  const char *k = quadra_cfg_dynamic_key_for_iri(CFG, A_, v);
  if (!k && quadra_cfg_dynamic_key(CFG, v)) k = v;
  if (!k) quadra_raise(x, 400, "unknown graph %s", v);
  return S(quadra_ensure_graph(x, k, person), "iri");
}

static const char *route_triple(quadra_ctx *x, const char *s, const char *p, const char *o) {
  const char *si = s[0] == '<' ? quadra_iri_of(A_, s) : "";
  const char *oi = o[0] == '<' ? quadra_iri_of(A_, o) : "";
  const char *pi = quadra_iri_of(A_, p);
  for (int di = 0; di < qj_len(CFG->derived); di++) {
    qj *d = CFG->derived->v[di], *gg = quadra_cfg_graph(CFG, CFG->derived->k[di]), *ns;
    if (!gg || !qj_truthy(d)) continue;
    if (*si) QJ_EACH(k, ns, qj_get(d, "subject_namespaces")) if (quadra_starts(si, qj_s(ns))) return S(gg, "iri");
    qj *ons = qj_get(d, "object_namespaces");
    if (pi && qj_has_str(qj_get(d, "predicates"), pi)) {
      int ok = !qj_len(ons);
      if (*oi) QJ_EACH(k, ns, ons) if (quadra_starts(oi, qj_s(ns))) ok = 1;
      if (ok) return S(gg, "iri");
    }
  }
  qj *n;
  QJ_EACH(i, n, CFG->ns_sorted) {
    if (!quadra_starts(si, S(n, "iri"))) continue;
    const char *k = quadra_cfg_graph_key_for(CFG, A_, S(n, "iri"));
    if (k && quadra_cfg_is_multi(CFG, k)) quadra_raise(x, 400, "%s lives in %s graphs; name the graph, e.g. %s/<name>", s, quadra_cfg_kind_label(CFG, k), k);
    qj *g = k ? quadra_cfg_graph(CFG, k) : 0;
    if (g && !qj_gb(g, "derived")) return S(g, "iri");
  }
  quadra_raise(x, 400, "no graph for %s; its namespace is not configured", s);
}

static qj *edit5(quadra_ctx *x, const char *op, const char *g, const char *s, const char *p, const char *o) {
  qj *e = qj_arr(A_);
  qj_push(e, qj_str(A_, op));
  qj_push(e, qj_str(A_, g));
  qj_push(e, qj_str(A_, s));
  qj_push(e, qj_str(A_, p));
  qj_push(e, qj_str(A_, o));
  return e;
}

#define E(e, i) S0(qj_at((e), (i)))
static const char *S0(const qj *v) { return qj_s(v) ? qj_s(v) : ""; }

static qj *fill_graphs(quadra_ctx *x, const qj *ed) {
  qj *out = qj_arr(A_), *dels = qj_arr(A_), *e;
  QJ_EACH(i, e, ed) {
    if (qj_len(e) != 5 || (strcmp(E(e, 0), "+") && strcmp(E(e, 0), "-"))) quadra_raise(x, 400, "each edit is [op, graph, s, p, o] with op + or -");
    if (*E(e, 1)) qj_push(out, edit5(x, E(e, 0), quadra_nt_iri(A_, quadra_graph_param(x, E(e, 1), 0)), E(e, 2), E(e, 3), E(e, 4)));
    else if (!strcmp(E(e, 0), "+")) qj_push(out, edit5(x, "+", quadra_nt_iri(A_, route_triple(x, E(e, 2), E(e, 3), E(e, 4))), E(e, 2), E(e, 3), E(e, 4)));
    else {
      for (int k = 2; k < 5; k++)
        if (quadra_starts(E(e, k), "_:")) quadra_raise(x, 400, "deletes with blank nodes need a graph");
      qj_push(dels, e);
    }
  }
  if (dels->n) {
    quadra_buf q = {0};
    quadra_buf_put(&q, "SELECT DISTINCT ?i ?g WHERE { VALUES (?i ?s ?p ?o) { ");
    QJ_EACH(i, e, dels) quadra_buf_printf(&q, "%s(%d %s %s %s)", i ? " " : "", i, E(e, 2), E(e, 3), E(e, 4));
    quadra_buf_put(&q, " } GRAPH ?g { ?s ?p ?o } }");
    quadra_query_opts o;
    quadra_query_opts_init(&o);
    o.union_default = 1;
    quadra_err er = {0};
    qj *r = quadra_query_json(quadra_ro(x), q.p, q.n, &o, A_, &er);
    quadra_buf_free(&q);
    if (!r) quadra_raise(x, 400, "%s", er.msg);
    qj *row;
    QJ_EACH(i, row, qj_get(r, "rows")) {
      const char *iv = qj_s(qj_at(row, 0)), *g = qj_s(qj_at(row, 1));
      int idx = atoi(iv && iv[0] == '"' ? iv + 1 : iv ? iv : "0");
      qj *d = qj_at(dels, idx);
      qj_push(out, edit5(x, "-", g, E(d, 2), E(d, 3), E(d, 4)));
    }
  }
  return out;
}

static const char *data_update(quadra_ctx *x, const qj *dele, const qj *ins) {
  quadra_buf b = {0};
  for (int pass = 0; pass < 2; pass++) {
    const qj *es = pass ? ins : dele;
    if (!qj_len(es)) continue;
    qj *by = qj_obj(A_), *e;
    QJ_EACH(i, e, es) {
      const char *g = E(e, 1);
      if (!qj_get(by, g)) qj_set(by, g, qj_arr(A_));
      qj_push(qj_get(by, g), qj_strf(A_, "%s %s %s .", E(e, 2), E(e, 3), E(e, 4)));
    }
    if (b.n) quadra_buf_put(&b, " ;\n");
    quadra_buf_put(&b, pass ? "INSERT DATA { " : "DELETE DATA { ");
    for (int i = 0; i < by->n; i++) {
      if (i) quadra_buf_putc(&b, ' ');
      if (*by->k[i]) quadra_buf_printf(&b, "GRAPH %s { ", by->k[i]);
      qj *t;
      QJ_EACH(k, t, by->v[i]) quadra_buf_printf(&b, "%s%s", k ? " " : "", qj_s(t));
      if (*by->k[i]) quadra_buf_put(&b, " }");
    }
    quadra_buf_put(&b, " }");
  }
  return quadra_buf_take(&b, A_);
}

static const char *GENERIC[][2] = {{"sparqlUpdate", "update:text"},
                                   {"setValue", "term:iri property:iri value:literal|additive"},
                                   {"addValue", "term:iri property:iri value:literal|additive"},
                                   {"removeValue", "term:iri property:iri value:literal|breaking"},
                                   {"createTerm", "iri:iri type:iri label:string definition:string|additive"},
                                   {"deprecate", "term:iri replacedBy:iri consider:iri reason:string|breaking"},
                                   {"setStatus", "term:iri status:string|additive"},
                                   {"attachSource", "term:iri source:iri|additive"},
                                   {"map", "term:iri external:iri relation:string|additive"},
                                   {"promote", "term:iri target:iri|breaking"},
                                   {"importRdf", "artifact:string graph:string filename:string|additive"},
                                   {"revert", "changeset:integer|breaking"},
                                   {"edits", "edits:edits"},
                                   {0, 0}};

static qj *spec(quadra_ctx *x, const char *action, const char **cls, const char **tpl) {
  qj *a = qj_get(CFG->actions, action ? action : "");
  if (a) {
    *cls = qj_gs(a, "class") ? qj_gs(a, "class") : "additive";
    *tpl = S(a, "template");
    return qj_get(a, "params") ? qj_get(a, "params") : qj_obj(A_);
  }
  for (int i = 0; action && GENERIC[i][0]; i++)
    if (!strcmp(GENERIC[i][0], action)) {
      char *d = quadra_strdup(A_, GENERIC[i][1]);
      char *bar = strchr(d, '|');
      *cls = 0;
      if (bar) {
        *bar = 0;
        *cls = bar + 1;
      }
      *tpl = 0;
      qj *p = qj_obj(A_);
      char *save = 0;
      for (char *t = strtok_r(d, " ", &save); t; t = strtok_r(0, " ", &save)) {
        char *c = strchr(t, ':');
        *c = 0;
        qj_set(p, t, qj_str(A_, c + 1));
      }
      return p;
    }
  quadra_raise(x, 400, "unknown action %s", action ? action : "None");
}

static const char *term_graph(quadra_ctx *x, const char *iri) {
  const char *k = quadra_cfg_graph_key_for(CFG, A_, iri);
  if (k && quadra_cfg_is_multi(CFG, k)) quadra_raise(x, 400, "%s lives in %s graphs; name the graph, e.g. %s/<name>", iri, quadra_cfg_kind_label(CFG, k), k);
  const char *g = quadra_cfg_graph_iri_for(CFG, A_, iri);
  if (!g) quadra_raise(x, 400, "no graph for %s; its namespace is not configured", iri);
  return g;
}

static const char *nm(quadra_ctx *x, const char *v) {
  if (!v || !*v) return "";
  if (v[0] == '<') v = quadra_iri_of(A_, v);
  return quadra_local_name(A_, v);
}

static const char *pstr(quadra_ctx *x, const qj *params, const char *k) {
  qj *v = qj_get(params, k);
  if (!v || v->t == QJ_NULL) return 0;
  if (v->t == QJ_STR) return v->str.s;
  return qj_text(A_, v);
}

static const char *title_for(quadra_ctx *x, const char *action, const qj *params) {
  const char *lab = quadra_action_label(x, action);
  const char *t = pstr(x, params, "term");
  if (!t) t = pstr(x, params, "iri");
  if (!t) t = pstr(x, params, "requirement");
  if (!strcmp(action, "setValue") || !strcmp(action, "fw.setRequirementValue")) {
    quadra_err e = {0};
    const char *c = quadra_coerce(A_, qj_get(params, "value"), "literal", &e);
    const char *v = c ? quadra_term_value(A_, c) : 0;
    if (!v) v = pstr(x, params, "value");
    return quadra_printf(A_, "%s %s.%s → %s", lab, nm(x, t), nm(x, pstr(x, params, "property")), v ? v : "None");
  }
  if (!strcmp(action, "promote")) return quadra_printf(A_, "Promote %s → %s", nm(x, t), nm(x, pstr(x, params, "target")));
  if (!strcmp(action, "deprecate")) {
    const char *r = pstr(x, params, "replacedBy");
    return r && *r ? quadra_printf(A_, "Deprecate %s → %s", nm(x, t), nm(x, r)) : quadra_printf(A_, "Deprecate %s", nm(x, t));
  }
  if (!strcmp(action, "createTerm")) {
    const char *l = pstr(x, params, "label");
    return quadra_printf(A_, "Add term %s", l && *l ? l : nm(x, t));
  }
  if (!strcmp(action, "attachSource") || !strcmp(action, "fw.attachSource"))
    return quadra_printf(A_, "Add citation %s · %s", nm(x, t), nm(x, pstr(x, params, "source")));
  return quadra_trim(A_, quadra_printf(A_, "%s %s", lab, nm(x, t)));
}

quadra_built quadra_cs_build(quadra_ctx *x, const char *action, const qj *params, const qj *person) {
  const char *cls, *tpl;
  qj *sp = spec(x, action, &cls, &tpl);
  qj *P = qj_obj(A_);
  static const char *optional[] = {"replacedBy", "consider", "reason", "definition", "graph", "filename", "source", 0};
  for (int i = 0; i < sp->n; i++) {
    const char *k = sp->k[i], *kind = qj_s(sp->v[i]) ? qj_s(sp->v[i]) : "string";
    qj *v = qj_get(params, k);
    int opt = 0;
    for (int j = 0; optional[j]; j++)
      if (!strcmp(optional[j], k)) opt = 1;
    if (empty(v) && !opt && (strcmp(action, "deprecate") || !strcmp(k, "term")) && strcmp(kind, "edits") && strcmp(action, "importRdf"))
      quadra_raise(x, 400, "missing parameter %s", k);
    if (empty(v)) continue;
    if (!strcmp(kind, "iri") || !strcmp(kind, "literal") || !strcmp(kind, "integer") || !strcmp(kind, "boolean")) {
      quadra_err e = {0};
      const char *c = quadra_coerce(A_, v, kind, &e);
      if (!c) quadra_raise(x, 400, "%s", e.msg);
      qj_set(P, k, qj_str(A_, c));
    } else if (!strcmp(kind, "string")) qj_set(P, k, qj_str(A_, quadra_nt_lit(A_, qj_s(v) ? qj_s(v) : qj_text(A_, v), 0, 0)));
    else qj_set(P, k, v);
  }
  quadra_built b = {0, 0, cls};
  if (qj_get(CFG->actions, action)) {
    const char *first = 0;
    for (int i = 0; i < sp->n; i++)
      if (!strcmp(S0(sp->v[i]), "iri") && qj_gs(P, sp->k[i])) {
        first = qj_gs(P, sp->k[i]);
        break;
      }
    if (first && !qj_get(P, "graph")) qj_set(P, "graph", qj_str(A_, quadra_nt_iri(A_, term_graph(x, quadra_iri_of(A_, first)))));
    const char *text = tpl;
    int done[256] = {0};
    for (int round = 0; round < P->n && round < 256; round++) {
      int best = -1;
      for (int i = 0; i < P->n && i < 256; i++)
        if (!done[i] && (best < 0 || strlen(P->k[i]) > strlen(P->k[best]))) best = i;
      done[best] = 1;
      const char *val = qj_s(P->v[best]) ? qj_s(P->v[best]) : qj_text(A_, P->v[best]);
      text = quadra_replace(A_, text, quadra_printf(A_, "$%s", P->k[best]), val);
    }
    for (const char *p = text; *p; p++)
      if (*p == '$' && (isalpha((unsigned char)p[1]) || p[1] == '_')) {
        const char *e = p + 1;
        while (isalnum((unsigned char)*e) || *e == '_') e++;
        quadra_raise(x, 400, "template parameter not filled: %.*s", (int)(e - p), p);
      }
    b.text = text;
    b.title = title_for(x, action, params);
    return b;
  }
  if (!strcmp(action, "sparqlUpdate")) {
    b.text = pstr(x, params, "update") ? pstr(x, params, "update") : "";
    b.title = qj_truthy(qj_get(params, "title")) ? qj_gs(params, "title") : "SPARQL update";
    b.cls = 0;
    return b;
  }
  if (!strcmp(action, "edits")) {
    qj *ed = fill_graphs(x, qj_is(qj_get(params, "edits"), QJ_ARR) ? qj_get(params, "edits") : qj_arr(A_));
    qj *ins = qj_arr(A_), *del = qj_arr(A_), *e;
    QJ_EACH(i, e, ed) qj_push(!strcmp(E(e, 0), "+") ? ins : del, e);
    b.text = data_update(x, del, ins);
    b.title = qj_truthy(qj_get(params, "title")) ? qj_gs(params, "title") : "Edits";
    b.cls = 0;
    return b;
  }
  if (!strcmp(action, "importRdf")) {
    const char *art = pstr(x, params, "artifact");
    const char *path = quadra_artifact_path(x, art);
    const char *dg = pstr(x, params, "graph");
    const char *fname = pstr(x, params, "filename");
    const char *ptitle = qj_truthy(qj_get(params, "title")) ? qj_gs(params, "title") : 0;
    if (dg && (quadra_cfg_dynamic_key(CFG, dg) || quadra_cfg_dynamic_key_for_iri(CFG, A_, dg))) {
      const char *gi = quadra_graph_param(x, dg, person);
      b.text = quadra_printf(A_, "LOAD <file://%s> INTO GRAPH <%s>", path, gi);
      b.title = ptitle ? ptitle : quadra_printf(A_, "Import %s into %s", fname && *fname ? fname : quadra_strndup(A_, art, 12), S(quadra_cfg_graph_by_iri(CFG, gi), "key"));
      b.cls = "additive";
      return b;
    }
    if (dg && quadra_cfg_graph(CFG, dg)) dg = S(quadra_cfg_graph(CFG, dg), "iri");
    b.text = route_import(x, path, dg, pstr(x, params, "derived") ? pstr(x, params, "derived") : "exclude");
    b.title = ptitle ? ptitle : quadra_printf(A_, "Import %s", fname && *fname ? fname : quadra_strndup(A_, art, 12));
    b.cls = "additive";
    return b;
  }
  if (!strcmp(action, "revert")) {
    qj *c = quadra_cs_row(x, qj_gi(params, "changeset", 0));
    if (!c || strcmp(S(c, "status"), "applied")) quadra_raise(x, 400, "only applied change sets can be reverted");
    qj *del = qj_arr(A_), *ins = qj_arr(A_), *e;
    QJ_EACH(i, e, qj_get(c, "edits")) {
      if (!strcmp(E(e, 0), "+")) qj_push(del, edit5(x, "-", E(e, 1), E(e, 2), E(e, 3), E(e, 4)));
      else qj_push(ins, edit5(x, "+", E(e, 1), E(e, 2), E(e, 3), E(e, 4)));
    }
    b.text = data_update(x, del, ins);
    b.title = quadra_printf(A_, "Revert %s · %s", quadra_cs_ref(x, qj_gi(c, "id", 0)), S(c, "title"));
    b.cls = "breaking";
    return b;
  }
  const char *t = qj_gs(P, "term") ? qj_gs(P, "term") : qj_gs(P, "iri");
  const char *tg = 0;
  if (!empty(qj_get(params, "graph"))) tg = quadra_nt_iri(A_, quadra_graph_param(x, pstr(x, params, "graph"), person));
  else if (t) tg = quadra_nt_iri(A_, term_graph(x, quadra_iri_of(A_, t)));
#define PP(k) S(P, k)
  const char *text;
  if (!strcmp(action, "setValue"))
    text = quadra_printf(A_, "DELETE { GRAPH %s { %s %s ?old } } INSERT { GRAPH %s { %s %s %s } } WHERE { OPTIONAL { GRAPH %s { %s %s ?old } } }", tg, t, PP("property"),
                         tg, t, PP("property"), PP("value"), tg, t, PP("property"));
  else if (!strcmp(action, "addValue")) text = quadra_printf(A_, "INSERT DATA { GRAPH %s { %s %s %s } }", tg, t, PP("property"), PP("value"));
  else if (!strcmp(action, "removeValue"))
    text = quadra_printf(A_, "DELETE { GRAPH ?g { %s %s %s } } WHERE { GRAPH ?g { %s %s %s } }", t, PP("property"), PP("value"), t, PP("property"), PP("value"));
  else if (!strcmp(action, "createTerm")) {
    qj *g = quadra_cfg_graph_by_iri(CFG, quadra_iri_of(A_, tg));
    if (!g) g = quadra_cfg_graph_info(CFG, A_, quadra_cfg_graph_key_for(CFG, A_, quadra_iri_of(A_, t)));
    const char *st = quadra_cfg_default_status(CFG, g);
    const char *body = quadra_printf(A_, "%s a %s ; <" Q_RDFS "label> %s ; <" Q_STATUS "> %s", t, PP("type"), PP("label"), quadra_nt_lit(A_, st, 0, 0));
    if (qj_get(P, "definition")) body = quadra_printf(A_, "%s ; <" Q_SKOS "definition> %s", body, PP("definition"));
    text = quadra_printf(A_, "INSERT DATA { GRAPH %s { %s } }", tg, body);
  } else if (!strcmp(action, "deprecate")) {
    const char *extra = "";
    if (qj_get(P, "replacedBy")) extra = quadra_printf(A_, "%s ; <" Q_REPLACED_BY "> %s", extra, PP("replacedBy"));
    if (qj_get(P, "consider")) extra = quadra_printf(A_, "%s ; <" Q_CONSIDER "> %s", extra, PP("consider"));
    if (qj_get(P, "reason")) extra = quadra_printf(A_, "%s ; <" Q_SKOS "historyNote> %s", extra, PP("reason"));
    text = quadra_printf(A_, "DELETE { GRAPH ?g { %s <" Q_STATUS "> ?s } } WHERE { GRAPH ?g { %s <" Q_STATUS "> ?s } } ;\n"
                             "INSERT DATA { GRAPH %s { %s <" Q_DEPRECATED "> true ; <" Q_STATUS "> \"deprecated\"%s } }", t, t, tg, t, extra);
  } else if (!strcmp(action, "setStatus")) {
    const char *st = pstr(x, params, "status");
    if (!qj_get(CFG->statuses, st ? st : "")) quadra_raise(x, 400, "unknown status %s", st ? st : "None");
    text = quadra_printf(A_, "DELETE { GRAPH ?g { %s <" Q_STATUS "> ?s } } WHERE { GRAPH ?g { %s <" Q_STATUS "> ?s } } ;\nINSERT DATA { GRAPH %s { %s <" Q_STATUS "> %s } }",
                         t, t, tg, t, quadra_nt_lit(A_, st, 0, 0));
  } else if (!strcmp(action, "attachSource")) text = quadra_printf(A_, "INSERT DATA { GRAPH %s { %s <" Q_DERIVED "> %s } }", tg, t, PP("source"));
  else if (!strcmp(action, "map")) {
    const char *rel = pstr(x, params, "relation");
    if (!rel) rel = "exact";
    const char *m = !strcmp(rel, "close") ? "closeMatch" : !strcmp(rel, "broad") ? "broadMatch" : !strcmp(rel, "narrow") ? "narrowMatch" : "exactMatch";
    text = quadra_printf(A_, "INSERT DATA { GRAPH %s { %s <" Q_SKOS "%s> %s } }", tg, t, m, PP("external"));
  } else if (!strcmp(action, "promote")) {
    const char *n = PP("target");
    const char *ng = quadra_nt_iri(A_, term_graph(x, quadra_iri_of(A_, n)));
    text = quadra_printf(A_, "INSERT { GRAPH %s { %s ?p ?o } } WHERE { GRAPH ?g { %s ?p ?o } FILTER(?p NOT IN (<" Q_STATUS ">, <" Q_DEPRECATED ">, <" Q_REPLACED_BY ">)) } ;\n"
                             "DELETE { GRAPH ?g { %s <" Q_STATUS "> ?s } } WHERE { GRAPH ?g { %s <" Q_STATUS "> ?s } } ;\n"
                             "INSERT DATA { GRAPH %s { %s <" Q_STATUS "> \"provisional\" ; <" Q_DERIVED "> %s } "
                             "GRAPH %s { %s <" Q_DEPRECATED "> true ; <" Q_STATUS "> \"deprecated\" ; <" Q_REPLACED_BY "> %s } }",
                         ng, n, t, t, t, ng, n, t, tg, t, n);
  } else quadra_raise(x, 400, "unknown action %s", action);
#undef PP
  b.text = text;
  b.title = title_for(x, action, params);
  return b;
}

typedef struct {
  quadra_ctx *x;
  const char *focus_sql;
  int shapes;
} hookctx;

static int shacl_hook(void *ctx, PGconn *db, quadra_arena *a, qj **out, quadra_err *e) {
  hookctx *h = ctx;
  quadra_validate_req r = {h->focus_sql, 0, 0, 1000};
  qj *viol = 0;
  int shapes = 0;
  if (quadra_validate(&h->x->app->validator, db, &r, a, &viol, &shapes, e)) return -1;
  *out = qj_obj(a);
  qj_set(*out, "violations", viol ? viol : qj_arr(a));
  qj_set(*out, "shapes", qj_int(a, shapes));
  return 0;
}

static const char *focus_sql(quadra_ctx *x, const qj *iris) {
  quadra_buf b = {0};
  quadra_buf_put(&b, "select t.id from term t where t.h in (select sp_hash(1, x, '', '') from unnest(array[");
  qj *i;
  QJ_EACH(k, i, iris) {
    if (k) quadra_buf_putc(&b, ',');
    quadra_buf_sqlstr(&b, qj_s(i));
  }
  quadra_buf_put(&b, "]::text[]) x)");
  return quadra_buf_take(&b, A_);
}

qj *quadra_stage(quadra_ctx *x, const char *text, const qj *checks, int apply, const char *expect, const char *action, const qj *params, int with_shacl,
                 const qj *focus) {
  quadra_update_opts o = {0};
  o.apply = apply;
  o.expect = expect;
  o.action = action;
  o.params = params ? qj_text(A_, params) : 0;
  o.base = CFG->base_iri;
  o.graph_map = graph_map(x);
  o.union_default = 1;
  int na = qj_len(CFG->load_allowlist);
  const char **al = quadra_alloc(A_, sizeof *al * (size_t)(na + 1));
  for (int i = 0; i < na; i++) al[i] = S0(CFG->load_allowlist->v[i]);
  al[na] = quadra_printf(A_, "file://%s/", x->app->adir);
  o.allow_load = al;
  o.nallow = na + 1;
  int nc = qj_len(checks);
  const char **cs = quadra_alloc(A_, sizeof *cs * (size_t)(nc + 1));
  for (int i = 0; i < nc; i++) cs[i] = S0(checks->v[i]);
  o.checks = cs;
  o.nchecks = nc;
  hookctx h = {x, 0, 0};
  if (with_shacl) {
    h.focus_sql = focus_sql(x, focus);
    o.hook = shacl_hook;
    o.hook_ctx = &h;
  }
  quadra_err e = {0};
  qj *r = quadra_update(quadra_wr(x), text, &o, A_, &e);
  if (!r) quadra_raise_extra(x, 400, e.extra, "%s", e.msg[0] ? e.msg : "update failed");
  return r;
}

static int has_word_ci(const char *text, const char *w) {
  size_t n = strlen(w);
  for (const char *p = text; *p; p++) {
    if (strncasecmp(p, w, n)) continue;
    int before = p == text || !(isalnum((unsigned char)p[-1]) || p[-1] == '_');
    int after = !(isalnum((unsigned char)p[n]) || p[n] == '_');
    if (before && after) return 1;
  }
  return 0;
}

static void analyse(quadra_ctx *x, const qj *res, const char *text, const char *spec_class, quadra_eval *ev) {
  qj *graphs = qj_arr(A_), *subjects = qj_arr(A_), *e;
  QJ_EACH(i, e, qj_get(res, "edits")) {
    const char *g = E(e, 1), *s = E(e, 2), *o = E(e, 4);
    qj *gi = *g ? quadra_cfg_graph_by_iri(CFG, quadra_iri_of(A_, g)) : 0;
    const char *gk = gi ? S(gi, "key") : *g ? quadra_iri_of(A_, g) : "default";
    if (!qj_has_str(graphs, gk)) qj_push(graphs, qj_str(A_, gk));
    if (s[0] == '<' && !qj_has_str(subjects, quadra_iri_of(A_, s))) qj_push(subjects, qj_str(A_, quadra_iri_of(A_, s)));
    if (o[0] == '<' && !qj_has_str(subjects, quadra_iri_of(A_, o))) qj_push(subjects, qj_str(A_, quadra_iri_of(A_, o)));
  }
  qj_sort(graphs, qj_cmp_str);
  qj_sort(subjects, qj_cmp_str);
  const char *cls = spec_class;
  if ((has_word_ci(text ? text : "", "CLEAR") || has_word_ci(text ? text : "", "DROP")) && qj_gi(res, "retires", 0)) cls = "clear_or_drop";
  else if (!cls) {
    cls = "additive";
    static const char *bp[] = {Q_RDF_TYPE, Q_RDFS "domain", Q_RDFS "range", Q_RDFS "subClassOf", Q_RDFS "subPropertyOf", 0};
    QJ_EACH(i, e, qj_get(res, "edits")) {
      const char *p = quadra_iri_of(A_, E(e, 3));
      if (!p) continue;
      if (!strcmp(E(e, 0), "-"))
        for (int k = 0; bp[k]; k++)
          if (!strcmp(p, bp[k])) cls = "breaking";
      if (!strcmp(E(e, 0), "+") && !strcmp(p, Q_DEPRECATED)) cls = "breaking";
    }
  }
  ev->graphs = graphs;
  ev->subjects = subjects;
  ev->cls = cls;
}

static qj *rule_msg(quadra_ctx *x, const char *rule, const char *msg) {
  qj *o = qj_obj(A_);
  qj_set(o, "rule", qj_str(A_, rule));
  qj_set(o, "message", qj_str(A_, msg));
  return o;
}

static qj *rules_check(quadra_ctx *x, const qj *res, const qj *person) {
  qj *out = qj_arr(A_), *e;
  int board = quadra_cfg_board(CFG, person) || qj_gb(person, "_system");
  qj *new_subj = qj_obj(A_);
  QJ_EACH(i, e, qj_get(res, "edits")) {
    const char *op = E(e, 0), *g = E(e, 1), *s = E(e, 2), *p = E(e, 3);
    if (!*g) {
      qj_push(out, rule_msg(x, "named-graph", quadra_printf(A_, "%s is written to the default graph", quadra_cfg_short(CFG, A_, s))));
      continue;
    }
    const char *gu = quadra_iri_of(A_, g);
    qj *gi = quadra_cfg_graph_by_iri(CFG, gu);
    if (!gi && quadra_cfg_dynamic_key_for_iri(CFG, A_, gu)) gi = quadra_ensure_graph(x, quadra_cfg_dynamic_key_for_iri(CFG, A_, gu), person);
    if (!gi) {
      qj_push(out, rule_msg(x, "known-graph", quadra_printf(A_, "graph %s is not configured", g)));
      continue;
    }
    if (qj_gb(gi, "ontology")) {
      qj_push(out, rule_msg(x, "ontology-graph", quadra_printf(A_, "%s holds the pinned ontology and is read-only", S(gi, "key"))));
      continue;
    }
    if (qj_gb(gi, "read_only") && !board) qj_push(out, rule_msg(x, "read-only", quadra_printf(A_, "%s is read-only", S(gi, "key"))));
    if (s[0] == '<' && !qj_gb(gi, "derived")) {
      const char *sk = quadra_cfg_graph_key_for(CFG, A_, quadra_iri_of(A_, s));
      if (sk && strcmp(sk, S(gi, "key")) && !(quadra_cfg_is_multi(CFG, sk) && !strcmp(S(gi, "module"), sk)))
        qj_push(out, rule_msg(x, "namespace", quadra_printf(A_, "%s belongs in %s, not %s", quadra_cfg_short(CFG, A_, s), sk, S(gi, "key"))));
    }
    if (!strcmp(op, "+") && s[0] == '<' && !qj_gb(gi, "derived")) {
      const char *si = quadra_iri_of(A_, s);
      if (!qj_get(new_subj, si)) qj_set(new_subj, si, qj_arr(A_));
      qj_push(qj_get(new_subj, si), qj_str(A_, quadra_iri_of(A_, p)));
    }
  }
  if (new_subj->n) {
    qj *keys = qj_arr(A_), *r;
    for (int i = 0; i < new_subj->n; i++) qj_push(keys, qj_str(A_, new_subj->k[i]));
    qj *known = qj_obj(A_);
    QJ_EACH(i, r, Q(x, "select iri from ix where iri = any($1::text[])", quadra_pg_array(A_, keys))) qj_set(known, S(r, "iri"), qj_bool(A_, 1));
    for (int i = 0; i < new_subj->n; i++) {
      if (qj_get(known, new_subj->k[i])) continue;
      qj *ps = new_subj->v[i], *lp;
      int has_label = 0;
      QJ_EACH(k, lp, CFG->label_preds) if (qj_has_str(ps, qj_s(lp))) has_label = 1;
      if (!has_label && qj_has_str(ps, Q_RDF_TYPE))
        qj_push(out, rule_msg(x, "label", quadra_printf(A_, "new term %s has no label", quadra_cfg_short(CFG, A_, quadra_nt_iri(A_, new_subj->k[i])))));
    }
  }
  qj *objs = qj_arr(A_);
  QJ_EACH(i, e, qj_get(res, "edits")) if (!strcmp(E(e, 0), "+") && E(e, 4)[0] == '<' && strcmp(E(e, 3), "<" Q_REPLACED_BY ">")) qj_push(objs, qj_str(A_, quadra_iri_of(A_, E(e, 4))));
  if (objs->n) {
    qj *r;
    QJ_EACH(i, r, Q(x, "select iri from ix where status = 'deprecated' and iri = any($1::text[])", quadra_pg_array(A_, objs)))
    qj_push(out, rule_msg(x, "deprecated-reference", quadra_printf(A_, "references deprecated %s", quadra_cfg_short(CFG, A_, quadra_nt_iri(A_, S(r, "iri"))))));
  }
  qj *uniq = qj_arr(A_), *seen = qj_arr(A_), *r;
  QJ_EACH(i, r, out) {
    const char *k = quadra_printf(A_, "%s\x1f%s", S(r, "rule"), S(r, "message"));
    if (qj_has_str(seen, k)) continue;
    qj_push(seen, qj_str(A_, k));
    qj_push(uniq, r);
  }
  return uniq;
}

static qj *check(quadra_ctx *x, const char *name, int fail, const char *summary, qj *details) {
  qj *o = qj_obj(A_);
  qj_set(o, "name", qj_str(A_, name));
  qj_set(o, "state", qj_str(A_, fail ? "failure" : "success"));
  qj_set(o, "summary", qj_str(A_, summary));
  qj_set(o, "details", qj_slice(A_, details, 0, 50));
  return o;
}

void quadra_violation_finish(quadra_ctx *x, qj *v, const qj *edits) {
  const char *kind = qj_gs(v, "kind"), *pv = qj_gs(v, "param_value"), *path = qj_gs(v, "path"), *val = qj_gs(v, "value");
  const char *pshort = path ? quadra_cfg_short(CFG, A_, path) : 0;
  if (kind && pv && !qj_gs(v, "constraint")) {
    const char *cv = !strcmp(kind, "pattern") ? quadra_printf(A_, "\"%s\"", quadra_term_value(A_, pv))
                     : pv[0] == '"' ? quadra_term_value(A_, pv) : quadra_cfg_short(CFG, A_, pv);
    qj_set(v, "constraint", qj_strf(A_, "sh:%s %s", kind, cv));
  }
  const char *m = qj_gs(v, "message");
  if (qj_gs(v, "shape_message")) m = qj_gs(v, "shape_message");
  else if (kind && pv && (!strcmp(kind, "minCount") || !strcmp(kind, "maxCount"))) {
    const char *f = qj_gs(v, "focus_iri");
    long long cnt = 0;
    if (f && path && path[0] == '<') {
      qj *r = Q1(x, "select count(distinct q.o) as n from quad_head q where q.s = (select id from term where h = sp_hash(1, $1, '', '')) "
                    "and q.p = (select id from term where h = sp_hash(1, $2, '', ''))", f, quadra_iri_of(A_, path));
      cnt = qj_gi(r, "n", 0);
    }
    m = quadra_printf(A_, "%lld value%s for %s, %s %s", cnt, cnt != 1 ? "s" : "", pshort, !strcmp(kind, "minCount") ? "minimum" : "maximum", quadra_term_value(A_, pv));
  } else if (kind && !strcmp(kind, "class") && pv && val) m = quadra_printf(A_, "Value %s is not a %s", quadra_cfg_short(CFG, A_, val), quadra_cfg_short(CFG, A_, pv));
  else if (kind && !strcmp(kind, "pattern") && pv && val) m = quadra_printf(A_, "Value %s does not match pattern \"%s\"", val, quadra_term_value(A_, pv));
  else if (m && m[0] == '"') m = quadra_term_value(A_, m);
  if (m) qj_set(v, "message", qj_str(A_, m));
  if (qj_gs(v, "focus")) qj_set(v, "focus", qj_str(A_, quadra_cfg_short(CFG, A_, qj_gs(v, "focus"))));
  if (qj_gs(v, "shape")) {
    const char *sh = quadra_cfg_short(CFG, A_, qj_gs(v, "shape"));
    qj_set(v, "property_shape", qj_str(A_, sh));
    const char *ns = qj_gs(v, "node_shape");
    qj_set(v, "shape", qj_str(A_, ns ? quadra_cfg_short(CFG, A_, ns) : sh));
    if (!qj_gs(v, "shape_label")) qj_set(v, "shape_label", qj_str(A_, ns ? quadra_cfg_short(CFG, A_, ns) : sh));
  }
  if (pshort) qj_set(v, "path", qj_str(A_, pshort));
  qj_del(v, "param");
  qj_del(v, "param_value");
  qj_del(v, "node_shape");
  qj_del(v, "shape_message");
  if (qj_get(v, "lines")) return;
  const char *f = qj_gs(v, "focus_iri"), *p = qj_gs(v, "path_iri");
  qj *lines = qj_arr(A_), *e;
  int kc = kind && (!strcmp(kind, "minCount") || !strcmp(kind, "maxCount"));
  const char *fnt = f ? quadra_nt_iri(A_, f) : 0, *pnt = p ? quadra_nt_iri(A_, p) : 0;
  QJ_EACH(i, e, edits) if (fnt && pnt && !strcmp(E(e, 0), "+") && !strcmp(E(e, 2), fnt) && !strcmp(E(e, 3), pnt) && (kc || !val || !strcmp(E(e, 4), val)) && qj_len(lines) < 20)
    qj_push(lines, qj_int(A_, i));
  if (!lines->n && fnt) QJ_EACH(i, e, edits) if (!strcmp(E(e, 2), fnt) && !strcmp(E(e, 3), "<" Q_RDF_TYPE ">") && qj_len(lines) < 20) qj_push(lines, qj_int(A_, i));
  if (!lines->n) QJ_EACH(i, e, edits) if (fnt && !strcmp(E(e, 2), fnt)) {
      qj_push(lines, qj_int(A_, i));
      break;
    }
  qj_set(v, "lines", lines);
}

quadra_eval quadra_cs_evaluate(quadra_ctx *x, const char *text, const qj *person, const char *spec_class) {
  quadra_eval ev = {0};
  ev.res = quadra_stage(x, text, 0, 0, 0, 0, 0, 0, 0);
  analyse(x, ev.res, text, spec_class, &ev);
  qj *checks = qj_arr(A_), *focus = qj_arr(A_), *s;
  QJ_EACH(i, s, ev.subjects) if (quadra_cfg_graph_key_for(CFG, A_, qj_s(s))) qj_push(focus, s);
  qj *violations = qj_arr(A_);
  int n = 0;
  if (focus->n && x->app->validator.check) {
    qj *r2 = quadra_stage(x, text, 0, 0, 0, 0, 0, 1, focus);
    qj *h = qj_get(r2, "hook");
    if (qj_gs(h, "error")) {
      qj *v = qj_obj(A_);
      qj_set(v, "shape", qj_null(A_));
      qj_set(v, "kind", qj_str(A_, "shacl"));
      qj_set(v, "error", qj_get(h, "error"));
      qj_push(violations, v);
    } else {
      violations = qj_get(h, "violations") ? qj_get(h, "violations") : qj_arr(A_);
      n = (int)qj_gi(h, "shapes", 0);
    }
    qj *v;
    QJ_EACH(i, v, violations) quadra_violation_finish(x, v, qj_get(ev.res, "edits"));
  }
  qj *fis = qj_arr(A_), *v;
  QJ_EACH(i, v, violations) if (qj_gs(v, "focus_iri") && !qj_has_str(fis, qj_gs(v, "focus_iri"))) qj_push(fis, qj_get(v, "focus_iri"));
  if (fis->n) {
    qj *known = qj_obj(A_), *r;
    QJ_EACH(i, r, Q(x, "select iri from ix where iri = any($1::text[])", quadra_pg_array(A_, fis))) qj_set(known, S(r, "iri"), qj_bool(A_, 1));
    QJ_EACH(i, v, violations) if (qj_gs(v, "focus_iri")) {
      const char *f = qj_gs(v, "focus_iri");
      int k = qj_get(known, f) || quadra_tid(x, f) >= 0;
      qj_set(v, "focus_new", qj_bool(A_, !k));
    }
  }
  qj *keys = qj_arr(A_);
  QJ_EACH(i, v, violations) {
    const char *k = quadra_printf(A_, "%s\x1f%s\x1f%s", S(v, "shape"), S(v, "kind"), S(v, "path"));
    if (!qj_has_str(keys, k)) qj_push(keys, qj_str(A_, k));
  }
  int failed = keys->n, nv = violations->n;
  qj *sh = check(x, "SHACL", nv > 0, n ? quadra_printf(A_, "SHACL %d/%d", n - failed, n) : "SHACL 0/0", violations);
  qj_set(sh, "label", qj_str(A_, nv ? quadra_printf(A_, "%d shape violation%s", nv, nv != 1 ? "s" : "") : quadra_printf(A_, "SHACL %d/%d", n, n)));
  qj_push(checks, sh);
  qj *rl = rules_check(x, ev.res, person);
  int nr = rl->n;
  qj_push(checks, check(x, "Rules", nr > 0, nr ? quadra_printf(A_, "%d rule failure%s", nr, nr > 1 ? "s" : "") : "Rules pass", rl));
  if (quadra_ontology_active(x->app)) {
    qj *allow = qj_get(CFG->ontology, "allow");
    qj *ov = quadra_ontology_check_edits(x, qj_get(ev.res, "edits"), allow);
    int no = ov->n;
    qj_push(checks, check(x, "Ontology", no > 0,
                          no ? quadra_printf(A_, "%d term%s outside the pinned ontology", no, no > 1 ? "s" : "") : "Terms defined in the pinned ontology", ov));
  }
  if (quadra_catalog_on(x->app)) {
    qj *lv = quadra_catalog_check_links(x, qj_get(ev.res, "edits"));
    int nl = lv->n;
    qj_push(checks, check(x, "Links", nl > 0, nl ? quadra_printf(A_, "%d link%s not found", nl, nl > 1 ? "s" : "") : "Links resolve in the catalog", lv));
  }
  ev.checks = checks;
  return ev;
}

static void refuse(quadra_ctx *x, const qj *checks, const char *action) {
  qj *hard = qj_arr(A_), *c, *d;
  QJ_EACH(i, c, checks) if ((!strcmp(S(c, "name"), "Ontology") || !strcmp(S(c, "name"), "Links")) && !strcmp(S(c, "state"), "failure")) qj_push(hard, c);
  qj *og = qj_arr(A_);
  QJ_EACH(i, c, checks) if (!strcmp(S(c, "name"), "Rules")) QJ_EACH(k, d, qj_get(c, "details")) if (!strcmp(S(d, "rule"), "ontology-graph")) qj_push(og, d);
  if (og->n) {
    qj *o = check(x, "Rules", 1, "Ontology graphs are read-only", og);
    qj_push(hard, o);
  }
  if (!strcmp(action, "importRdf") && quadra_ontology_active(x->app))
    QJ_EACH(i, c, checks) if (!strcmp(S(c, "name"), "SHACL") && !strcmp(S(c, "state"), "failure")) qj_push(hard, c);
  if (!hard->n) return;
  quadra_buf b = {0};
  QJ_EACH(i, c, hard) quadra_buf_printf(&b, "%s%s", i ? "; " : "", S(c, "summary"));
  quadra_buf_put(&b, ": ");
  int first = 1;
  QJ_EACH(i, c, hard) QJ_EACH(k, d, qj_get(c, "details")) {
    if (k >= 5) break;
    quadra_buf_printf(&b, "%s%s", first ? "" : "; ", S(d, "message"));
    first = 0;
  }
  qj *extra = qj_obj(A_);
  qj_set(extra, "checks", hard);
  char *m = quadra_buf_take(&b, A_);
  quadra_raise_extra(x, 400, extra, "%s", m);
}

static qj *rule_rows(quadra_ctx *x) { return Q0(x, "select * from approval_rule where active order by id"); }

qj *quadra_cs_requirements(quadra_ctx *x, const qj *graphs, const char *cls, const qj *person, const qj *edits, const qj *origin) {
  qj *d = quadra_rules_decide(x, rule_rows(x), graphs, cls, person, edits);
  qj *ext = qj_copy(A_, qj_get(d, "external")), *o;
  QJ_EACH(i, o, quadra_origin_checks(x, graphs, origin)) if (!qj_has_str(ext, qj_s(o))) qj_push(ext, o);
  qj_sort(ext, qj_cmp_str);
  qj_set(d, "external", ext);
  return d;
}

qj *quadra_cs_row(quadra_ctx *x, long long id) { return Q1(x, "select * from cs where id = $1", quadra_i(x, id)); }

static int gate_ok(quadra_ctx *x, const qj *checks, const qj *gating) {
  qj *want = qj_arr(A_), *g, *c;
  QJ_EACH(i, g, gating) qj_push(want, qj_str(A_, !strcmp(S0(g), "shacl") ? "SHACL" : !strcmp(S0(g), "rules") ? "Rules" : S0(g)));
  QJ_EACH(i, c, checks) if (qj_has_str(want, S(c, "name")) && strcmp(S(c, "state"), "success")) return 0;
  return 1;
}

void quadra_publish(quadra_ctx *x) { quadra_catalog_publish(x->app); }

void quadra_event(quadra_ctx *x, const char *kind, long long cid, const qj *data) {
  const char *origin = 0;
  if (cid) {
    qj *c = Q1(x, "select origin from cs where id = $1", quadra_i(x, cid));
    origin = qj_gs(qj_get(c, "origin"), "app");
  }
  X(x, "insert into event (at, kind, cs, version, origin_app, data) values ($1::timestamptz, $2, $3::bigint, (select coalesce(max(id), 0) from version), $4, $5::jsonb)",
    quadra_now(x), kind, cid ? quadra_i(x, cid) : 0, origin, data ? qj_text(A_, data) : "{}");
  quadra_notify(x->app);
}

static qj *obj1(quadra_ctx *x, const char *k, qj *v) {
  qj *o = qj_obj(A_);
  qj_set(o, k, v);
  return o;
}

static qj *approval_state(quadra_ctx *x, const qj *c, int *done_out, qj **aps_out) {
  qj *aps = Q(x, "select * from cs_approval where cs = $1 and valid order by at", quadra_i(x, qj_gi(c, "id", 0)));
  qj *good = qj_arr(A_), *a;
  QJ_EACH(i, a, aps) if (!strcmp(S(a, "decision"), "approve") && !strcmp(S(a, "hash"), S(c, "edit_hash"))) qj_push(good, a);
  int rule = !qj_len(qj_get(c, "required"));
  QJ_EACH(i, a, good) if (quadra_starts(S(a, "person"), "rule:")) rule = 1;
  qj *reqs = qj_arr(A_), *r;
  int done = 1;
  QJ_EACH(i, r, qj_get(c, "required")) {
    qj *by = qj_arr(A_), *ba = qj_arr(A_), *people = qj_arr(A_);
    QJ_EACH(k, a, good) if (qj_has_str(qj_get(a, "groups"), S(r, "group"))) {
      qj_push(by, qj_get(a, "person"));
      if (!strcmp(S(a, "kind"), "agent")) qj_push(ba, qj_get(a, "person"));
      if (!qj_has_str(people, S(a, "person"))) qj_push(people, qj_get(a, "person"));
    }
    int ok = people->n >= qj_gi(r, "quorum", 1) || rule;
    done = done && ok;
    qj *o = qj_copy(A_, r);
    qj_set(o, "have", qj_int(A_, people->n));
    qj_set(o, "ok", qj_bool(A_, ok));
    qj_set(o, "by", by);
    qj_set(o, "by_agent", ba);
    qj_push(reqs, o);
  }
  *done_out = done;
  *aps_out = aps;
  return reqs;
}

qj *quadra_ext_checks(quadra_ctx *x, const qj *c) {
  qj *rows = Q(x, "select * from cs_check where cs = $1 order by name", quadra_i(x, qj_gi(c, "id", 0)));
  qj *out = qj_arr(A_), *used = qj_arr(A_), *n, *r;
  QJ_EACH(i, n, qj_get(c, "ext_required")) {
    qj *hit = 0;
    QJ_EACH(k, r, rows) if (!strcmp(S(r, "name"), S0(n))) hit = r;
    if (hit) qj_push(used, n);
    qj *o = qj_obj(A_);
    qj_set(o, "name", n);
    qj_set(o, "required", qj_bool(A_, 1));
    qj_set(o, "state", qj_str(A_, hit ? S(hit, "state") : "pending"));
    qj_set(o, "summary", qj_str(A_, hit ? S(hit, "summary") : ""));
    qj_set(o, "details_url", qj_str(A_, hit ? S(hit, "details_url") : ""));
    qj_set(o, "by", qj_str(A_, hit ? S(hit, "by") : ""));
    qj_push(out, o);
  }
  QJ_EACH(i, r, rows) {
    if (qj_has_str(used, S(r, "name")) || qj_has_str(qj_get(c, "ext_required"), S(r, "name"))) continue;
    qj *o = qj_obj(A_);
    qj_set(o, "name", qj_get(r, "name"));
    qj_set(o, "required", qj_bool(A_, 0));
    qj_set(o, "state", qj_get(r, "state"));
    qj_set(o, "summary", qj_get(r, "summary"));
    qj_set(o, "details_url", qj_get(r, "details_url"));
    qj_set(o, "by", qj_get(r, "by"));
    qj_push(out, o);
  }
  return out;
}

static int ext_blocking(const qj *ext) {
  qj *e;
  QJ_EACH(i, e, ext) if (qj_gb(e, "required") && strcmp(S(e, "state"), "success")) return 1;
  return 0;
}

static void after_apply(quadra_ctx *x, qj *rows, qj *res, const char *title, const char *kind);

static void back_to_review(quadra_ctx *x, const qj *c, const char *note, const qj *res) {
  const char *id = quadra_i(x, qj_gi(c, "id", 0));
  if (res)
    X(x, "update cs set status = 'proposed', review_note = $1, edits = $2::jsonb, adds = $3, retires = $4, edit_hash = $5, staged_head = (select max(id) from version), "
         "updated = $6::timestamptz where id = $7",
      note, qj_text(A_, qj_get(res, "edits")), quadra_i(x, qj_gi(res, "adds", 0)), quadra_i(x, qj_gi(res, "retires", 0)), S(res, "hash"), quadra_now(x), id);
  else X(x, "update cs set status = 'proposed', review_note = $1, updated = $2::timestamptz where id = $3", note, quadra_now(x), id);
  X(x, "update cs_approval set valid = false where cs = $1", id);
  quadra_event(x, "cs.returned", qj_gi(c, "id", 0), obj1(x, "note", qj_str(A_, note)));
}

static void apply_cs(quadra_ctx *x, long long cid) {
  quadra_lock_apply(x);
  qj *c = quadra_cs_row(x, cid);
  if (strcmp(S(c, "status"), "approved")) {
    quadra_unlock_apply(x);
    return;
  }
  long long head = quadra_head(x);
  const char *expect = S(c, "edit_hash");
  if (head != qj_gi(c, "base_version", 0)) {
    const char *text = S(c, "update_text");
    if (qj_gb(c, "client_edits") && qj_truthy(qj_get(c, "origin"))) {
      const char *h = qj_gs(qj_get(CFG->origins, S(qj_get(c, "origin"), "app")), "action_handler");
      if (h && *h) {
        qj *body = qj_obj(A_);
        qj_set(body, "changeset", qj_str(A_, quadra_cs_ref(x, cid)));
        qj_set(body, "origin", qj_get(c, "origin"));
        qj_set(body, "params", qj_get(c, "params"));
        qj_set(body, "head", qj_int(A_, head));
        quadra_err e = {0};
        qj *rr = quadra_http_json(A_, "POST", h, 0, body, 10000, &e);
        if (!rr || !qj_is(qj_get(rr, "edits"), QJ_ARR)) {
          back_to_review(x, c, quadra_printf(A_, "Action handler failed on latest: %s", e.msg[0] ? e.msg : "bad answer"), 0);
          quadra_unlock_apply(x);
          return;
        }
        qj *del = qj_arr(A_), *ins = qj_arr(A_), *ed;
        QJ_EACH(i, ed, qj_get(rr, "edits")) qj_push(!strcmp(E(ed, 0), "-") ? del : ins, ed);
        text = data_update(x, del, ins);
      } else {
        qj *res = quadra_stage(x, text, 0, 0, 0, 0, 0, 0, 0);
        if (strcmp(S(res, "hash"), expect)) {
          back_to_review(x, c, "Latest moved; client edits no longer match", res);
          quadra_unlock_apply(x);
          return;
        }
      }
    }
    qj *res = quadra_stage(x, text, 0, 0, 0, 0, 0, 0, 0);
    if (strcmp(S(res, "hash"), expect)) {
      back_to_review(x, c, "Edits differ on latest", res);
      quadra_unlock_apply(x);
      return;
    }
  }
  qj *res = quadra_stage(x, S(c, "update_text"), 0, 1, expect, S(c, "action"), obj1(x, "cs", qj_str(A_, quadra_cs_ref(x, cid))), 0, 0);
  if (qj_gi(res, "_rc", 0) == 3 || !qj_gb(res, "applied")) {
    back_to_review(x, c, "Edits differ on latest", res);
    quadra_unlock_apply(x);
    return;
  }
  qj *rows = qj_arr(A_);
  qj_push(rows, c);
  after_apply(x, rows, res, 0, "change");
  quadra_unlock_apply(x);
}

static void try_workspace(quadra_ctx *x, long long ws);

static void progress(quadra_ctx *x, long long cid) {
  qj *c = quadra_cs_row(x, cid);
  if (!c || (strcmp(S(c, "status"), "proposed") && strcmp(S(c, "status"), "approved"))) return;
  int done;
  qj *aps;
  approval_state(x, c, &done, &aps);
  if (!done) {
    if (!strcmp(S(c, "status"), "approved")) X(x, "update cs set status = 'proposed', updated = $1::timestamptz where id = $2", quadra_now(x), quadra_i(x, cid));
    return;
  }
  if (!strcmp(S(c, "status"), "proposed")) {
    X(x, "update cs set status = 'approved', updated = $1::timestamptz where id = $2", quadra_now(x), quadra_i(x, cid));
    quadra_event(x, "cs.approved", cid, 0);
  }
  qj *ext = quadra_ext_checks(x, c);
  if (!qj_gb(c, "checks_ok") || ext_blocking(ext)) return;
  if (qj_truthy(qj_get(c, "workspace"))) {
    try_workspace(x, qj_gi(c, "workspace", 0));
    return;
  }
  if (!strcmp(S(c, "action"), "setRule")) {
    quadra_apply_rule(x, c);
    return;
  }
  apply_cs(x, cid);
}

static const char *RULE_COLS[] = {"name", "pattern", "change_class", "writer_kinds", "writers", "review_required", "approver_group", "quorum", "checks", "predicates",
                                  "object_namespaces", "retire_share", "active", "agent_approvers", 0};

static const char *rule_select(quadra_ctx *x, const char *src) {
  (void)x;
  static const char *exprs =
      "r->>'name', r->>'pattern', r->>'change_class', array(select jsonb_array_elements_text(coalesce(r->'writer_kinds', '[]'))), "
      "array(select jsonb_array_elements_text(coalesce(r->'writers', '[]'))), coalesce((r->>'review_required')::boolean, true), r->>'approver_group', "
      "coalesce((r->>'quorum')::int, 1), array(select jsonb_array_elements_text(coalesce(r->'checks', '[]'))), "
      "array(select jsonb_array_elements_text(coalesce(r->'predicates', '[]'))), array(select jsonb_array_elements_text(coalesce(r->'object_namespaces', '[]'))), "
      "(r->>'retire_share')::real, coalesce((r->>'active')::boolean, true), array(select jsonb_array_elements_text(coalesce(r->'agent_approvers', '[]')))";
  return quadra_printf(A_, "select %s from (select %s::jsonb as r) z", exprs, src);
}

void quadra_apply_rule(quadra_ctx *x, qj *c) {
  qj *p = qj_get(c, "params"), *f = qj_get(p, "rule");
  const char *now = quadra_now(x);
  long long rid;
  quadra_buf cols = {0};
  for (int i = 0; RULE_COLS[i]; i++) quadra_buf_printf(&cols, "%s%s", i ? ", " : "", RULE_COLS[i]);
  const char *cl = quadra_buf_take(&cols, A_);
  if (qj_truthy(qj_get(p, "id"))) {
    rid = qj_gi(p, "id", 0);
    X(x, quadra_printf(A_, "update approval_rule set (%s) = (%s), updated = $2::timestamptz, cs = $3 where id = $4", cl, rule_select(x, "$1")), qj_text(A_, f), now,
      quadra_i(x, qj_gi(c, "id", 0)), quadra_i(x, rid));
  } else {
    qj *r = Q1(x, quadra_printf(A_, "insert into approval_rule (%s, origin, created, created_by, updated, cs) select z.*, 'changeset', $2::timestamptz, $3, $2::timestamptz, $4 "
                                    "from (%s) z returning id", cl, rule_select(x, "$1")),
               qj_text(A_, f), now, S(c, "author"), quadra_i(x, qj_gi(c, "id", 0)));
    rid = qj_gi(r, "id", 0);
  }
  X(x, "update cs set status = 'applied', updated = $1::timestamptz, params = params || $2::jsonb where id = $3", now, qj_text(A_, obj1(x, "id", qj_int(A_, rid))),
    quadra_i(x, qj_gi(c, "id", 0)));
  quadra_event(x, "cs.applied", qj_gi(c, "id", 0), obj1(x, "rule", qj_str(A_, quadra_rref(x, rid))));
}

static void after_apply(quadra_ctx *x, qj *rows, qj *res, const char *title, const char *kind) {
  long long v = qj_gi(res, "version", 0);
  const char *now = quadra_now(x);
  qj *main = rows->v[0], *graphs = qj_arr(A_), *r, *g;
  QJ_EACH(i, r, rows) QJ_EACH(k, g, qj_get(r, "graphs")) if (!qj_has_str(graphs, S0(g))) qj_push(graphs, g);
  qj_sort(graphs, qj_cmp_str);
  X(x, "insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, config, at) values ($1, $2, $3, $4, $5, $6, $7::text[], $8, $9, "
       "(select max(id) from app_config), $10::timestamptz) on conflict (version) do nothing",
    quadra_i(x, v), quadra_i(x, qj_gi(main, "id", 0)), title ? title : S(main, "title"), S(main, "author"), rows->n == 1 ? S(main, "action") : "workspace", kind,
    quadra_pg_array(A_, graphs), quadra_i(x, qj_gi(res, "adds", 0)), quadra_i(x, qj_gi(res, "retires", 0)), now);
  QJ_EACH(i, r, rows) {
    X(x, "update cs set status = 'applied', applied_version = $1, updated = $2::timestamptz where id = $3", quadra_i(x, v), now, quadra_i(x, qj_gi(r, "id", 0)));
    quadra_event(x, "cs.applied", qj_gi(r, "id", 0), obj1(x, "version", qj_int(A_, v)));
    if (!strcmp(S(r, "action"), "promote")) {
      qj *p = qj_get(r, "params");
      const char *t = S(p, "term"), *tg = S(p, "target");
      X(x, "insert into alias (old_term, new_term, kind, since_version) select a.id, b.id, 'replaced', $1 from term a, term b where a.h = sp_hash(1, $2, '', '') "
           "and b.h = sp_hash(1, $3, '', '')",
        quadra_i(x, v), quadra_trim(A_, quadra_replace(A_, quadra_replace(A_, t, "<", ""), ">", "")),
        quadra_trim(A_, quadra_replace(A_, quadra_replace(A_, tg, "<", ""), ">", "")));
    }
  }
  quadra_tids_clear(x->app->tids);
  quadra_ix_catch_up(x);
  quadra_event(x, "head.moved", qj_gi(main, "id", 0), obj1(x, "version", qj_int(A_, v)));
  quadra_head_changed(x->app);
  quadra_publish(x);
}

static void try_workspace(quadra_ctx *x, long long ws) {
  qj *rows = Q(x, "select * from cs where workspace = $1 and status not in ('withdrawn', 'rejected') order by id", quadra_i(x, ws)), *r;
  if (!qj_len(rows)) return;
  QJ_EACH(i, r, rows) {
    if (strcmp(S(r, "status"), "approved")) return;
    if (!qj_gb(r, "checks_ok") || ext_blocking(quadra_ext_checks(x, r))) return;
  }
  quadra_lock_apply(x);
  long long head = quadra_head(x);
  QJ_EACH(i, r, rows) if (qj_gi(r, "base_version", 0) != head) {
    qj *res = quadra_stage(x, S(r, "update_text"), 0, 0, 0, 0, 0, 0, 0);
    if (strcmp(S(res, "hash"), S(r, "edit_hash"))) {
      back_to_review(x, r, "Edits differ on latest", res);
      quadra_unlock_apply(x);
      return;
    }
  }
  quadra_buf b = {0};
  QJ_EACH(i, r, rows) quadra_buf_printf(&b, "%s%s", i ? " ;\n" : "", S(r, "update_text"));
  qj *res = quadra_stage(x, quadra_buf_take(&b, A_), 0, 1, 0, "workspace", obj1(x, "workspace", qj_int(A_, ws)), 0, 0);
  const char *name = S(Q1(x, "select name from workspace where id = $1", quadra_i(x, ws)), "name");
  X(x, "update workspace set status = 'applied', applied_version = $1 where id = $2", quadra_i(x, qj_gi(res, "version", 0)), quadra_i(x, ws));
  after_apply(x, rows, res, name, "change");
  quadra_unlock_apply(x);
}

static qj *propose_rule(quadra_ctx *x, const qj *params, const qj *person, const char *title, const char *note, const qj *origin) {
  qj *rid = qj_get(params, "id");
  qj *old = 0;
  if (!empty(rid)) {
    const char *rs = qj_s(rid) ? quadra_replace(A_, qj_s(rid), "R-", "") : quadra_i(x, qj_i(rid));
    old = Q1(x, "select * from approval_rule where id = $1", quadra_i(x, atoll(rs)));
    if (!old) quadra_raise(x, 404, "rule not found");
  }
  qj *f = qj_obj(A_);
  if (old) {
    for (int i = 0; RULE_COLS[i]; i++) qj_set(f, RULE_COLS[i], qj_get(old, RULE_COLS[i]));
  } else {
    qj_set(f, "name", qj_str(A_, ""));
    qj_set(f, "pattern", qj_str(A_, ""));
    qj_set(f, "change_class", qj_str(A_, "all"));
    qj_set(f, "writer_kinds", qj_arr(A_));
    qj_set(f, "writers", qj_arr(A_));
    qj_set(f, "review_required", qj_bool(A_, 1));
    qj_set(f, "approver_group", qj_null(A_));
    qj_set(f, "quorum", qj_int(A_, 1));
    qj *ch = qj_arr(A_);
    qj_push(ch, qj_str(A_, "shacl"));
    qj_push(ch, qj_str(A_, "rules"));
    qj_set(f, "checks", ch);
    qj_set(f, "predicates", qj_arr(A_));
    qj_set(f, "object_namespaces", qj_arr(A_));
    qj_set(f, "retire_share", qj_null(A_));
    qj_set(f, "active", qj_bool(A_, 1));
    qj_set(f, "agent_approvers", qj_arr(A_));
  }
  static const char *lists[] = {"writer_kinds", "writers", "checks", "predicates", "object_namespaces", "agent_approvers", 0};
  for (int i = 0; RULE_COLS[i]; i++) {
    qj *v = qj_get(params, RULE_COLS[i]);
    if (!v) continue;
    int islist = 0;
    for (int k = 0; lists[k]; k++)
      if (!strcmp(lists[k], RULE_COLS[i])) islist = 1;
    if (islist && v->t == QJ_STR) {
      qj *l = qj_arr(A_);
      char *d = quadra_strdup(A_, v->str.s), *save = 0;
      for (char *t = strtok_r(d, ",", &save); t; t = strtok_r(0, ",", &save)) {
        char *tt = quadra_trim(A_, t);
        if (*tt) qj_push(l, qj_str(A_, tt));
      }
      v = l;
    }
    qj_set(f, RULE_COLS[i], v);
  }
  if (!qj_truthy(qj_get(f, "name")) || !qj_truthy(qj_get(f, "pattern"))) quadra_raise(x, 400, "a rule needs a name and a graph pattern");
  const char *cc = S(f, "change_class");
  if (strcmp(cc, "all") && strcmp(cc, "additive") && strcmp(cc, "breaking") && strcmp(cc, "clear_or_drop"))
    quadra_raise(x, 400, "change class must be all, additive, breaking or clear_or_drop");
  if (qj_truthy(qj_get(f, "review_required")) && !qj_truthy(qj_get(f, "approver_group"))) quadra_raise(x, 400, "a rule that requires review needs an approver group");
  if (qj_truthy(qj_get(f, "approver_group")) && !qj_get(CFG->groups, S(f, "approver_group"))) quadra_raise(x, 400, "unknown group %s", S(f, "approver_group"));
  long long q = qj_gi(f, "quorum", 1);
  qj_set(f, "quorum", qj_int(A_, q < 1 ? 1 : q));
  qj *aa = qj_is(qj_get(f, "agent_approvers"), QJ_ARR) ? qj_get(f, "agent_approvers") : qj_arr(A_), *a;
  qj_set(f, "agent_approvers", aa);
  QJ_EACH(i, a, aa) {
    const char *s = S0(a);
    int ok = !strcmp(s, "*");
    qj *pp = quadra_cfg_person(CFG, s);
    if (pp && !strcmp(quadra_cfg_kind_of(CFG, pp), "agent")) ok = 1;
    if (!strcmp(S(qj_get(CFG->roles, s), "kind"), "agent")) ok = 1;
    if (!ok) quadra_raise(x, 400, "agent approvers must be agent ids or agent roles: %s", s);
  }
  qj *spec_ = qj_obj(A_);
  for (int i = 0; RULE_COLS[i]; i++) qj_set(spec_, RULE_COLS[i], qj_get(f, RULE_COLS[i]));
  long long base = quadra_head(x);
  qj *matched = qj_arr(A_), *lg = quadra_cfg_listed_graphs(CFG, A_);
  for (int i = 0; i < lg->n; i++)
    if (quadra_pattern_match(S(f, "pattern"), lg->k[i])) qj_push(matched, qj_str(A_, lg->k[i]));
  qj *req = qj_arr(A_), *r1 = qj_obj(A_);
  qj_set(r1, "group", qj_str(A_, CFG->board));
  qj_set(r1, "label", qj_str(A_, quadra_cfg_group_label(CFG, CFG->board)));
  qj_set(r1, "quorum", qj_int(A_, 1));
  qj_set(r1, "rules", qj_arr(A_));
  qj_push(req, r1);
  const char *now = quadra_now(x);
  const char *verb = old ? "Edit" : "New";
  const char *desc = !qj_truthy(qj_get(f, "review_required")) ? "no review" : quadra_printf(A_, "review by %s", quadra_cfg_group_label(CFG, S(f, "approver_group")));
  qj *pv = qj_obj(A_);
  qj_set(pv, "id", old ? qj_get(old, "id") : qj_null(A_));
  qj_set(pv, "rule", spec_);
  qj_set(pv, "previous", old ? quadra_rule_view(x, old, 0, 0, 0) : qj_null(A_));
  qj *row = Q1(x, "insert into cs (title, note, action, params, class, author, author_kind, origin, base_version, staged_head, status, graphs, required, gating, created, updated) "
                  "values ($1, $2, 'setRule', $3::jsonb, 'rule', $4, $5, $6::jsonb, $7, $7, 'proposed', $8::text[], $9::jsonb, '{}', $10::timestamptz, $10::timestamptz) returning id",
               title && *title ? title : quadra_printf(A_, "%s rule %s · %s", verb, S(f, "name"), desc), note ? note : "", qj_text(A_, pv), S(person, "id"),
               quadra_cfg_kind_of(CFG, person), qj_truthy(origin) ? qj_text(A_, origin) : 0, quadra_i(x, base), quadra_pg_array(A_, matched), qj_text(A_, req), now);
  long long id = qj_gi(row, "id", 0);
  quadra_event(x, "cs.proposed", id, 0);
  return quadra_cs_view(x, id, person, 1);
}

qj *quadra_cs_propose(quadra_ctx *x, const char *action, const qj *params, const qj *person, const char *title, const char *note, const qj *origin,
                      const qj *workspace, const qj *meta) {
  if (!quadra_cfg_can(CFG, person, "propose")) quadra_raise(x, 403, "this role cannot propose changes");
  const char *kind = quadra_cfg_kind_of(CFG, person);
  if (action && !strcmp(action, "sparqlUpdate") && !strcmp(kind, "agent") && !qj_gb(quadra_cfg_mcp_for(CFG, A_, person), "sparql_update"))
    quadra_raise(x, 403, "SPARQL Update is not enabled for this agent role");
  if (action && !strcmp(action, "setRule")) return propose_rule(x, params, person, title, note, origin);
  const char *c0, *t0;
  spec(x, action, &c0, &t0);
  quadra_built b = quadra_cs_build(x, action, params, person);
  long long base = quadra_head(x);
  quadra_eval ev = quadra_cs_evaluate(x, b.text, person, b.cls);
  qj *edits = qj_get(ev.res, "edits");
  if (!qj_len(edits)) quadra_raise_extra(x, 400, obj1(x, "edits", qj_int(A_, 0)), "the change has no effect");
  refuse(x, ev.checks, action);
  if (!strcmp(kind, "agent")) {
    qj *mods = qj_get(person, "modules"), *g, *bad = qj_arr(A_);
    QJ_EACH(i, g, ev.graphs) {
      qj *gr = quadra_cfg_graph(CFG, S0(g));
      if (!qj_has_str(mods, S(gr, "module"))) qj_push(bad, g);
    }
    if (qj_len(mods) && bad->n) {
      quadra_buf m = {0};
      QJ_EACH(i, g, bad) quadra_buf_printf(&m, "%s%s", i ? ", " : "", S0(g));
      quadra_raise(x, 403, "outside this agent's modules: %s", quadra_buf_take(&m, A_));
    }
  }
  const char *now = quadra_now(x);
  qj *d = quadra_cs_requirements(x, ev.graphs, ev.cls, person, edits, origin);
  qj *req = qj_get(d, "required");
  const char *rule = qj_gs(d, "auto");
  int gok = gate_ok(x, ev.checks, qj_get(d, "gating"));
  qj *row = Q1(x,
               "insert into cs (title, note, action, params, update_text, class, author, author_kind, model, prompt_hash, origin, workspace, base_version, staged_head, status, "
               "edits, adds, retires, edit_hash, graphs, subjects, checks, checks_ok, required, client_edits, standing_rule, ext_required, rules, gating, created, updated) "
               "values ($1, $2, $3, $4::jsonb, $5, $6, $7, $8, $9, $10, $11::jsonb, $12::bigint, $13, $13, 'proposed', $14::jsonb, $15, $16, $17, $18::text[], $19::text[], "
               "$20::jsonb, $21::boolean, $22::jsonb, $23::boolean, $24, $25::text[], $26::text[], $27::text[], $28::timestamptz, $28::timestamptz) returning id",
               title && *title ? title : b.title, note ? note : "", action, qj_text(A_, params ? params : qj_obj(A_)), b.text, ev.cls, S(person, "id"), kind,
               qj_gs(meta, "model"), qj_gs(meta, "prompt_hash"), qj_truthy(origin) ? qj_text(A_, origin) : 0,
               qj_truthy(workspace) ? quadra_i(x, qj_i(workspace)) : 0, quadra_i(x, base), qj_text(A_, edits), quadra_i(x, qj_gi(ev.res, "adds", 0)),
               quadra_i(x, qj_gi(ev.res, "retires", 0)), S(ev.res, "hash"), quadra_pg_array(A_, ev.graphs), quadra_pg_array(A_, ev.subjects), qj_text(A_, ev.checks),
               gok ? "true" : "false", qj_text(A_, req), !strcmp(action, "edits") ? "true" : "false", rule, quadra_pg_array(A_, qj_get(d, "external")),
               quadra_pg_array(A_, qj_get(d, "used")), quadra_pg_array(A_, qj_get(d, "gating")), now);
  long long id = qj_gi(row, "id", 0);
  quadra_event(x, "cs.proposed", id, 0);
  if (rule) {
    qj *groups = qj_arr(A_), *r;
    QJ_EACH(i, r, req) qj_push(groups, qj_get(r, "group"));
    X(x, "insert into cs_approval (cs, person, groups, decision, hash, note, at) values ($1, $2, $3::text[], 'approve', $4, $5, $6::timestamptz)", quadra_i(x, id),
      quadra_printf(A_, "rule:%s", rule), quadra_pg_array(A_, groups), S(ev.res, "hash"), quadra_printf(A_, "rule %s", rule), now);
  }
  progress(x, id);
  return quadra_cs_view(x, id, person, 1);
}

qj *quadra_cs_amend(quadra_ctx *x, long long cid, const qj *person, const qj *params, const char *title, const char *note) {
  qj *c = quadra_cs_row(x, cid);
  if (!c) quadra_raise(x, 404, "not found");
  if (strcmp(S(c, "author"), S(person, "id")) && !qj_gb(person, "_system")) quadra_raise(x, 403, "only the author can amend");
  if (strcmp(S(c, "status"), "proposed") && strcmp(S(c, "status"), "approved")) quadra_raise(x, 400, "cannot amend a %s change set", S(c, "status"));
  const qj *pr = params && params->t != QJ_NULL ? params : qj_get(c, "params");
  quadra_built b = quadra_cs_build(x, S(c, "action"), pr, person);
  quadra_eval ev = quadra_cs_evaluate(x, b.text, person, b.cls);
  refuse(x, ev.checks, S(c, "action"));
  long long base = quadra_head(x);
  qj *edits = qj_get(ev.res, "edits");
  qj *d = quadra_cs_requirements(x, ev.graphs, ev.cls, person, edits, qj_get(c, "origin"));
  const char *rule = qj_gs(d, "auto"), *id = quadra_i(x, cid);
  X(x, "update cs_approval set valid = false where cs = $1", id);
  X(x, "delete from cs_check where cs = $1", id);
  const char *ttl = title && *title ? title : qj_eq(pr, qj_get(c, "params")) ? S(c, "title") : b.title;
  X(x, "update cs set params = $1::jsonb, update_text = $2, title = $3, note = $4, class = $5, base_version = $6, staged_head = $6, status = 'proposed', edits = $7::jsonb, "
       "adds = $8, retires = $9, edit_hash = $10, graphs = $11::text[], subjects = $12::text[], checks = $13::jsonb, checks_ok = $14::boolean, required = $15::jsonb, "
       "standing_rule = $16, ext_required = $17::text[], rules = $18::text[], gating = $19::text[], review_note = '', updated = $20::timestamptz where id = $21",
    qj_text(A_, pr), b.text, ttl, note ? note : S(c, "note"), ev.cls, quadra_i(x, base), qj_text(A_, edits), quadra_i(x, qj_gi(ev.res, "adds", 0)),
    quadra_i(x, qj_gi(ev.res, "retires", 0)), S(ev.res, "hash"), quadra_pg_array(A_, ev.graphs), quadra_pg_array(A_, ev.subjects), qj_text(A_, ev.checks),
    gate_ok(x, ev.checks, qj_get(d, "gating")) ? "true" : "false", qj_text(A_, qj_get(d, "required")), rule, quadra_pg_array(A_, qj_get(d, "external")),
    quadra_pg_array(A_, qj_get(d, "used")), quadra_pg_array(A_, qj_get(d, "gating")), quadra_now(x), id);
  if (rule)
    X(x, "insert into cs_approval (cs, person, groups, decision, hash, note, at) values ($1, $2, '{}', 'approve', $3, $4, $5::timestamptz)", id,
      quadra_printf(A_, "rule:%s", rule), S(ev.res, "hash"), quadra_printf(A_, "rule %s", rule), quadra_now(x));
  quadra_event(x, "cs.amended", cid, 0);
  progress(x, cid);
  return quadra_cs_view(x, cid, person, 1);
}

qj *quadra_cs_withdraw(quadra_ctx *x, long long cid, const qj *person) {
  qj *c = quadra_cs_row(x, cid);
  if (!c) quadra_raise(x, 404, "not found");
  if (strcmp(S(c, "author"), S(person, "id"))) quadra_raise(x, 403, "only the author can withdraw");
  if (strcmp(S(c, "status"), "proposed") && strcmp(S(c, "status"), "approved")) quadra_raise(x, 400, "cannot withdraw a %s change set", S(c, "status"));
  X(x, "update cs set status = 'withdrawn', updated = $1::timestamptz where id = $2", quadra_now(x), quadra_i(x, cid));
  quadra_event(x, "cs.withdrawn", cid, 0);
  return quadra_cs_view(x, cid, person, 1);
}

long long quadra_cs_comment(quadra_ctx *x, const char *target, const qj *person, const char *body, int decided) {
  if (!decided && !strcmp(quadra_cfg_kind_of(CFG, person), "agent") && quadra_starts(target, "cs:")) {
    qj *c = quadra_cs_row(x, atoll(target + 3));
    if (!c || strcmp(S(c, "author"), S(person, "id"))) quadra_raise(x, 403, "agents comment only on their own change sets");
  }
  qj *r = Q1(x, "insert into comment (target, person, body, at) values ($1, $2, $3, $4::timestamptz) returning id", target, S(person, "id"), body, quadra_now(x));
  if (quadra_starts(target, "cs:")) quadra_event(x, "cs.comment", atoll(target + 3), 0);
  return qj_gi(r, "id", 0);
}

qj *quadra_cs_decide(quadra_ctx *x, long long cid, const qj *person, const char *decision, const char *note) {
  qj *c = quadra_cs_row(x, cid);
  if (!c) quadra_raise(x, 404, "not found");
  const char *kind = quadra_cfg_kind_of(CFG, person);
  if (strcmp(kind, "agent") && !quadra_cfg_can(CFG, person, "approve")) quadra_raise(x, 403, "this role cannot approve or reject");
  if (!strcmp(S(c, "author"), S(person, "id")) && !quadra_cfg_can(CFG, person, "approve_own"))
    quadra_raise(x, 403, "the author cannot approve or reject their own change set");
  if (strcmp(S(c, "status"), "proposed") && strcmp(S(c, "status"), "approved")) quadra_raise(x, 400, "change set is %s", S(c, "status"));
  qj *mine = qj_arr(A_), *r;
  const char *via = 0;
  if (!strcmp(kind, "agent")) {
    qj *rows = qj_obj(A_), *rr;
    QJ_EACH(i, rr, rule_rows(x)) qj_set(rows, quadra_rref(x, qj_gi(rr, "id", 0)), rr);
    qj *vias = qj_arr(A_), *ref;
    QJ_EACH(i, r, qj_get(c, "required")) QJ_EACH(k, ref, qj_get(r, "rules")) {
      qj *rule = qj_get(rows, S0(ref));
      if (rule && quadra_agent_may_decide(rule, person)) {
        qj_push(mine, qj_get(r, "group"));
        qj_push(vias, ref);
        break;
      }
    }
    if (!mine->n) {
      quadra_buf m = {0};
      qj *rl = qj_arr(A_);
      int n = 0;
      QJ_EACH(i, r, qj_get(c, "required")) QJ_EACH(k, ref, qj_get(r, "rules")) {
        qj_push(rl, ref);
        qj *rule = qj_get(rows, S0(ref));
        if (rule) quadra_buf_printf(&m, "%s%s %s", n++ ? "; " : "", S0(ref), S(rule, "name"));
      }
      const char *named = n ? quadra_buf_take(&m, A_) : (quadra_buf_free(&m), (char *)0);
      if (!strcmp(S(c, "action"), "setRule")) named = quadra_printf(A_, "rule changes need %s", quadra_cfg_group_label(CFG, CFG->board));
      quadra_raise_extra(x, 403, obj1(x, "rules", rl), "%s may not %s %s: %s does not list it as an agent approver", S(person, "id"), decision, quadra_cs_ref(x, cid),
                         named ? named : "no approval rule covers it");
    }
    quadra_buf vb = {0};
    qj *uniq = qj_arr(A_), *vv;
    QJ_EACH(i, vv, vias) if (!qj_has_str(uniq, S0(vv))) {
      qj_push(uniq, vv);
      quadra_buf_printf(&vb, "%s%s", uniq->n > 1 ? "," : "", S0(vv));
    }
    via = quadra_buf_take(&vb, A_);
  } else {
    qj *groups = qj_get(person, "groups");
    QJ_EACH(i, r, qj_get(c, "required")) if (qj_has_str(groups, S(r, "group"))) qj_push(mine, qj_get(r, "group"));
    if (!mine->n) quadra_raise(x, 403, "you are not an approver for this change set");
  }
  const char *id = quadra_i(x, cid);
  if (!strcmp(decision, "approve") &&
      Q1(x, "select 1 as x from cs_approval where cs = $1 and person = $2 and valid and decision = 'approve' and hash = $3", id, S(person, "id"), S(c, "edit_hash")))
    quadra_raise(x, 409, "you already approved %s", quadra_cs_ref(x, cid));
  const char *now = quadra_now(x);
  X(x, "insert into cs_approval (cs, person, groups, decision, hash, note, at, kind, rule) values ($1, $2, $3::text[], $4, $5, $6, $7::timestamptz, $8, $9)", id,
    S(person, "id"), quadra_pg_array(A_, mine), decision, S(c, "edit_hash"), note ? note : "", now, kind, via);
  if (note && *note) quadra_cs_comment(x, quadra_printf(A_, "cs:%lld", cid), person, note, 1);
  if (!strcmp(decision, "reject")) {
    X(x, "update cs set status = 'rejected', updated = $1::timestamptz where id = $2", now, id);
    quadra_event(x, "cs.rejected", cid, 0);
  } else {
    quadra_event(x, "cs.approval", cid, 0);
    progress(x, cid);
  }
  qj *v = quadra_cs_view(x, cid, person, 1);
  qj_set(v, "decided_via", via ? qj_str(A_, via) : qj_null(A_));
  return v;
}

qj *quadra_cs_return(quadra_ctx *x, long long cid, const qj *person, const char *note) {
  qj *c = quadra_cs_row(x, cid);
  if (!c) quadra_raise(x, 404, "not found");
  const char *id = quadra_i(x, cid);
  int owns = Q1(x, "select 1 as x from cs_check where cs = $1 and by = $2", id, S(person, "id")) != 0;
  int appr = 0;
  qj *r;
  QJ_EACH(i, r, qj_get(c, "required")) if (qj_has_str(qj_get(person, "groups"), S(r, "group"))) appr = 1;
  if (!owns && !appr) quadra_raise(x, 403, "only a check owner or an approver can return a change set");
  if (strcmp(S(c, "status"), "proposed") && strcmp(S(c, "status"), "approved")) quadra_raise(x, 400, "change set is %s", S(c, "status"));
  X(x, "update cs_approval set valid = false where cs = $1", id);
  X(x, "update cs set status = 'proposed', review_note = $1, updated = $2::timestamptz where id = $3", note && *note ? note : "Returned to review", quadra_now(x), id);
  if (note && *note) quadra_cs_comment(x, quadra_printf(A_, "cs:%lld", cid), person, note, 1);
  quadra_event(x, "cs.returned", cid, 0);
  return quadra_cs_view(x, cid, person, 1);
}

qj *quadra_cs_post_check(quadra_ctx *x, long long cid, const qj *person, const char *name, const char *state, const char *summary, const char *url) {
  if (!(quadra_cfg_can(CFG, person, "checks") || !strcmp(quadra_cfg_kind_of(CFG, person), "service"))) quadra_raise(x, 403, "this role cannot post checks");
  static const char *ok[] = {"pending", "running", "success", "failure", "neutral", 0};
  int good = 0;
  for (int i = 0; ok[i]; i++)
    if (state && !strcmp(state, ok[i])) good = 1;
  if (!good) quadra_raise(x, 400, "state must be pending, running, success, failure or neutral");
  if (!quadra_cs_row(x, cid)) quadra_raise(x, 404, "not found");
  X(x, "insert into cs_check (cs, name, state, summary, details_url, by, at) values ($1, $2, $3, $4, $5, $6, $7::timestamptz) on conflict (cs, name) do update set "
       "state = excluded.state, summary = excluded.summary, details_url = excluded.details_url, by = excluded.by, at = excluded.at",
    quadra_i(x, cid), name, state, summary ? summary : "", url ? url : "", S(person, "id"), quadra_now(x));
  qj *d = qj_obj(A_);
  qj_set(d, "name", qj_str(A_, name));
  qj_set(d, "state", qj_str(A_, state));
  quadra_event(x, "cs.check", cid, d);
  progress(x, cid);
  return quadra_cs_view(x, cid, person, 1);
}

long long quadra_workspace_new(quadra_ctx *x, const char *name, const qj *person) {
  return qj_gi(Q1(x, "insert into workspace (name, author, created) values ($1, $2, $3::timestamptz) returning id", name, S(person, "id"), quadra_now(x)), "id", 0);
}

qj *quadra_cs_attach(quadra_ctx *x, long long cid, const qj *person, const char *action, const qj *params, const char *title, const char *note) {
  if (!quadra_cfg_can(CFG, person, "attach")) quadra_raise(x, 403, "this role cannot attach derived change sets");
  qj *c = quadra_cs_row(x, cid);
  if (!c) quadra_raise(x, 404, "not found");
  if (strcmp(S(c, "status"), "proposed") && strcmp(S(c, "status"), "approved")) quadra_raise(x, 400, "change set is %s", S(c, "status"));
  long long ws = qj_gi(c, "workspace", 0);
  if (!ws) {
    ws = quadra_workspace_new(x, S(c, "title"), obj1(x, "id", qj_get(c, "author")));
    X(x, "update cs set workspace = $1 where id = $2", quadra_i(x, ws), quadra_i(x, cid));
  }
  qj *out = quadra_cs_propose(x, action, params, person, title, note, qj_get(c, "origin"), qj_int(A_, ws), 0);
  progress(x, cid);
  return out;
}

static qj *origin_view(quadra_ctx *x, const qj *o) {
  if (!qj_truthy(o)) return qj_null(A_);
  const char *app = qj_gs(o, "app");
  qj *oc = qj_get(CFG->origins, app ? app : "");
  const char *url = qj_gs(o, "url");
  if (!url || !*url) {
    const char *tpl = qj_gs(oc, "url");
    qj *cr = qj_get(o, "client_ref");
    const char *crs = qj_s(cr) ? qj_s(cr) : cr && cr->t != QJ_NULL ? qj_text(A_, cr) : "";
    url = tpl && *tpl ? quadra_replace(A_, tpl, "{client_ref}", crs) : "";
  }
  qj *v = qj_obj(A_);
  qj_set(v, "app", app ? qj_str(A_, app) : qj_null(A_));
  qj_set(v, "label", qj_gs(oc, "label") ? qj_get(oc, "label") : app ? qj_str(A_, app) : qj_null(A_));
  qj_set(v, "client_ref", qj_get(o, "client_ref") ? qj_get(o, "client_ref") : qj_null(A_));
  qj_set(v, "url", qj_str(A_, url));
  return v;
}

qj *quadra_cs_card(quadra_ctx *x, long long cid) {
  qj *c = Q1(x, "select id, title, status, author, required, edit_hash from cs where id = $1", quadra_i(x, cid));
  if (!c) return 0;
  int done;
  qj *aps;
  qj *reqs = approval_state(x, c, &done, &aps);
  qj *o = qj_obj(A_);
  qj_set(o, "id", qj_get(c, "id"));
  qj_set(o, "ref", qj_str(A_, quadra_cs_ref(x, cid)));
  qj_set(o, "title", qj_get(c, "title"));
  qj_set(o, "status", qj_get(c, "status"));
  qj_set(o, "author", qj_get(c, "author"));
  qj_set(o, "author_name", qj_str(A_, quadra_cfg_person_name(CFG, S(c, "author"))));
  qj_set(o, "required", reqs);
  qj_set(o, "approved", qj_bool(A_, done));
  return o;
}

qj *quadra_cs_view(quadra_ctx *x, long long cid, const qj *person, int full) {
  qj *c = quadra_cs_row(x, cid);
  if (!c) return 0;
  int done;
  qj *aps;
  qj *reqs = approval_state(x, c, &done, &aps);
  qj *ext = quadra_ext_checks(x, c);
  long long head = quadra_head(x);
  qj *ed = qj_get(c, "edits");
  qj *o = qj_obj(A_);
  qj_set(o, "id", qj_get(c, "id"));
  qj_set(o, "ref", qj_str(A_, quadra_cs_ref(x, cid)));
  qj_set(o, "title", qj_get(c, "title"));
  qj_set(o, "note", qj_get(c, "note"));
  qj_set(o, "action", qj_get(c, "action"));
  qj_set(o, "action_label", qj_str(A_, quadra_action_label(x, S(c, "action"))));
  qj_set(o, "params", qj_get(c, "params"));
  qj_set(o, "class", qj_get(c, "class"));
  qj_set(o, "author", qj_get(c, "author"));
  qj_set(o, "author_name", qj_str(A_, quadra_cfg_person_name(CFG, S(c, "author"))));
  qj_set(o, "author_kind", qj_get(c, "author_kind"));
  qj_set(o, "model", qj_get(c, "model"));
  qj_set(o, "prompt_hash", qj_get(c, "prompt_hash"));
  qj_set(o, "origin", origin_view(x, qj_get(c, "origin")));
  qj_set(o, "workspace", qj_get(c, "workspace"));
  qj_set(o, "base", qj_get(c, "base_version"));
  qj_set(o, "head", qj_int(A_, head));
  qj_set(o, "status", qj_get(c, "status"));
  qj_set(o, "review_note", qj_get(c, "review_note"));
  qj_set(o, "adds", qj_get(c, "adds"));
  qj_set(o, "retires", qj_get(c, "retires"));
  qj_set(o, "hash", qj_get(c, "edit_hash"));
  qj_set(o, "graphs", qj_get(c, "graphs"));
  qj *pf = qj_arr(A_), *e;
  QJ_EACH(i, e, ed) {
    if (i >= 5000) break;
    const char *s = E(e, 2);
    if (s[0] != '<') continue;
    const char *p = quadra_prefix_of(&quadra_cfg_reg(CFG)->prefixes, quadra_iri_of(A_, s));
    if (p && *p && !qj_has_str(pf, p)) qj_push(pf, qj_str(A_, p));
  }
  qj_sort(pf, qj_cmp_str);
  qj_set(o, "prefixes", qj_slice(A_, pf, 0, 4));
  qj_set(o, "checks", qj_get(c, "checks"));
  qj_set(o, "checks_ok", qj_get(c, "checks_ok"));
  qj_set(o, "external_checks", ext);
  qj_set(o, "required", reqs);
  qj_set(o, "approved", qj_bool(A_, done));
  qj_set(o, "standing_rule", qj_get(c, "standing_rule"));
  qj_set(o, "applied_version", qj_get(c, "applied_version"));
  qj_set(o, "created", qj_get(c, "created"));
  qj_set(o, "updated", qj_get(c, "updated"));
  qj_set(o, "waiting_on_checks", qj_bool(A_, !strcmp(S(c, "status"), "approved") && (!qj_gb(c, "checks_ok") || ext_blocking(ext))));
  qj *rv = qj_arr(A_);
  qj *rules = qj_get(c, "rules");
  if (qj_len(rules)) {
    qj *ids = qj_arr(A_), *r;
    QJ_EACH(i, r, rules) qj_push(ids, qj_int(A_, atoll(S0(r) + 2)));
    qj *rr = Q(x, "select * from approval_rule where id = any($1::bigint[])", quadra_pg_int_array(A_, ids));
    qj *order = qj_arr(A_);
    qj_push(order, qj_get(c, "standing_rule"));
    QJ_EACH(i, r, rules) qj_push(order, r);
    qj *views = qj_arr(A_);
    QJ_EACH(i, r, rr) qj_push(views, quadra_rule_view(x, r, 0, 0, 0));
    for (int pass = 0; pass < order->n; pass++) {
      const char *want = qj_s(order->v[pass]);
      qj *v;
      QJ_EACH(i, v, views) if (want && !strcmp(S(v, "ref"), want) && !qj_get(v, "_done")) {
        qj_set(v, "_done", qj_bool(A_, 1));
        qj_push(rv, v);
      }
    }
    qj *v;
    QJ_EACH(i, v, views) if (!qj_get(v, "_done")) qj_push(rv, v);
    QJ_EACH(i, v, rv) qj_del(v, "_done");
  }
  qj_set(o, "rule_views", rv);
  qj_set(o, "rule_approver", qj_str(A_, CFG->board));
  qj *a, *ad = 0;
  QJ_EACH(i, a, aps) if (!strcmp(S(a, "kind"), "agent") && !strcmp(S(a, "hash"), S(c, "edit_hash"))) ad = a;
  qj_set(o, "agent_decision", ad ? qj_get(ad, "decision") : qj_null(A_));
  int can = 0;
  if (person && !strcmp(quadra_cfg_kind_of(CFG, person), "agent")) {
    qj *rmap = qj_obj(A_), *rr;
    if (qj_len(rules)) QJ_EACH(i, rr, rule_rows(x)) qj_set(rmap, quadra_rref(x, qj_gi(rr, "id", 0)), rr);
    if (strcmp(S(c, "author"), S(person, "id")) && strcmp(S(c, "action"), "setRule")) {
      qj *r, *ref;
      QJ_EACH(i, r, qj_get(c, "required")) QJ_EACH(k, ref, qj_get(r, "rules")) {
        qj *rule = qj_get(rmap, S0(ref));
        if (rule && quadra_agent_may_decide(rule, person)) can = 1;
      }
    }
  } else if (person) {
    int own_ok = strcmp(S(c, "author"), S(person, "id")) || quadra_cfg_can(CFG, person, "approve_own");
    qj *r;
    int grp = 0;
    QJ_EACH(i, r, qj_get(c, "required")) if (qj_has_str(qj_get(person, "groups"), S(r, "group"))) grp = 1;
    can = own_ok && quadra_cfg_can(CFG, person, "approve") && grp;
  }
  qj_set(o, "can_decide", qj_bool(A_, can));
  int ia = 0;
  QJ_EACH(i, a, aps) if (person && !strcmp(S(a, "person"), S(person, "id")) && !strcmp(S(a, "decision"), "approve") && !strcmp(S(a, "hash"), S(c, "edit_hash"))) ia = 1;
  qj_set(o, "i_approved", qj_bool(A_, ia));
  int failing = !qj_gb(c, "checks_ok");
  QJ_EACH(i, e, ext) if (!strcmp(S(e, "state"), "failure")) failing = 1;
  qj_set(o, "checks_failing", qj_bool(A_, failing));
  if (!strcmp(S(c, "status"), "applied")) qj_set(o, "same_on_latest", qj_bool(A_, 1));
  else if (head == qj_gi(c, "base_version", 0)) qj_set(o, "same_on_latest", qj_null(A_));
  else qj_set(o, "same_on_latest", qj_bool(A_, qj_gi(c, "staged_head", -1) == head));
  qj *rel = qj_truthy(qj_get(c, "applied_version")) ? Q1(x, "select name from release where version >= $1 order by version limit 1", quadra_i(x, qj_gi(c, "applied_version", 0))) : 0;
  qj_set(o, "release", rel ? qj_get(rel, "name") : qj_null(A_));
  if (full) {
    qj_set(o, "update", qj_get(c, "update_text"));
    qj *eds = qj_arr(A_);
    QJ_EACH(i, e, ed) {
      if (i >= 2000) break;
      qj *v = qj_obj(A_);
      qj_set(v, "op", qj_at(e, 0));
      const char *g = E(e, 1);
      qj_set(v, "g", qj_str(A_, *g ? quadra_iri_of(A_, g) : ""));
      qj_set(v, "s", qj_str(A_, quadra_cfg_short(CFG, A_, E(e, 2))));
      qj_set(v, "p", qj_str(A_, quadra_cfg_short(CFG, A_, E(e, 3))));
      qj_set(v, "o", qj_str(A_, quadra_cfg_short(CFG, A_, E(e, 4))));
      qj_set(v, "nt", qj_slice(A_, e, 1, 5));
      qj_push(eds, v);
    }
    qj_set(o, "edits", eds);
    qj_set(o, "edits_total", qj_int(A_, qj_len(ed)));
    qj *apv = qj_arr(A_);
    QJ_EACH(i, a, aps) {
      qj *v = qj_obj(A_);
      qj_set(v, "person", qj_get(a, "person"));
      qj_set(v, "name", qj_str(A_, quadra_cfg_person_name(CFG, S(a, "person"))));
      qj_set(v, "decision", qj_get(a, "decision"));
      qj_set(v, "kind", qj_str(A_, quadra_starts(S(a, "person"), "rule:") ? "rule" : qj_gs(a, "kind") ? S(a, "kind") : "human"));
      qj_set(v, "rule", qj_get(a, "rule"));
      qj_set(v, "valid", qj_bool(A_, qj_gb(a, "valid") && !strcmp(S(a, "hash"), S(c, "edit_hash"))));
      qj_set(v, "note", qj_get(a, "note"));
      qj_set(v, "groups", qj_get(a, "groups"));
      qj_set(v, "at", qj_get(a, "at"));
      qj_push(apv, v);
    }
    qj_set(o, "approvals", apv);
    qj *cm = Q(x, "select * from comment where target = $1 order by at", quadra_printf(A_, "cs:%lld", cid)), *cv = qj_arr(A_), *m;
    QJ_EACH(i, m, cm) {
      qj *v = qj_obj(A_);
      qj_set(v, "person", qj_get(m, "person"));
      qj_set(v, "name", qj_str(A_, quadra_cfg_person_name(CFG, S(m, "person"))));
      qj *pp = quadra_cfg_person(CFG, S(m, "person"));
      qj_set(v, "kind", qj_str(A_, quadra_cfg_kind_of(CFG, pp ? pp : qj_obj(A_))));
      qj_set(v, "body", qj_get(m, "body"));
      qj_set(v, "at", qj_get(m, "at"));
      qj_push(cv, v);
    }
    qj_set(o, "comments", cv);
    if (qj_truthy(qj_get(c, "workspace"))) {
      qj *ws = Q(x, "select id, title, status from cs where workspace = $1 order by id", quadra_i(x, qj_gi(c, "workspace", 0))), *w, *wv = qj_arr(A_);
      QJ_EACH(i, w, ws) {
        qj *v = qj_obj(A_);
        qj_set(v, "ref", qj_str(A_, quadra_cs_ref(x, qj_gi(w, "id", 0))));
        qj_set(v, "id", qj_get(w, "id"));
        qj_set(v, "title", qj_get(w, "title"));
        qj_set(v, "status", qj_get(w, "status"));
        qj_push(wv, v);
      }
      qj_set(o, "workspace_members", wv);
    }
  }
  return o;
}

qj *quadra_cs_migrate(quadra_ctx *x, const qj *items, const qj *person, int record) {
  if (!quadra_cfg_board(CFG, person)) quadra_raise(x, 403, "board only");
  qj *out = qj_arr(A_), *it;
  qj *sp = qj_copy(A_, person);
  qj_set(sp, "_system", qj_bool(A_, 1));
  QJ_EACH(i, it, items) {
    qj *arts = qj_get(it, "artifacts");
    if (!qj_truthy(arts) && qj_gs(it, "artifact")) {
      arts = qj_arr(A_);
      qj_push(arts, qj_get(it, "artifact"));
    }
    const char *text, *action;
    if (qj_len(arts) && quadra_cfg_dynamic_key(CFG, qj_gs(it, "graph"))) {
      const char *gi = quadra_graph_param(x, qj_gs(it, "graph"), person);
      quadra_buf b = {0};
      qj *a;
      QJ_EACH(k, a, arts) quadra_buf_printf(&b, "%sLOAD <file://%s> INTO GRAPH <%s>", k ? " ;\n" : "", quadra_artifact_path(x, S0(a)), gi);
      text = quadra_buf_take(&b, A_);
      action = "importRdf";
    } else if (qj_len(arts)) {
      const char *dv = qj_gs(it, "derived") ? qj_gs(it, "derived") : "exclude";
      int both = !strcmp(dv, "include");
      quadra_buf b = {0};
      qj *a;
      int n = 0;
      QJ_EACH(k, a, arts) for (int m = 0; m < (both ? 2 : 1); m++) {
        const char *mode = both ? (m ? "only" : "exclude") : dv;
        quadra_buf_printf(&b, "%s%s", n++ ? " ;\n" : "", route_import(x, quadra_artifact_path(x, S0(a)), qj_gs(it, "graph"), mode));
      }
      text = quadra_buf_take(&b, A_);
      action = "importRdf";
    } else {
      text = S(it, "update");
      action = "sparqlUpdate";
    }
    if (quadra_ontology_active(x->app)) {
      quadra_eval ev = quadra_cs_evaluate(x, text, sp, "additive");
      qj *bad = qj_arr(A_), *c;
      QJ_EACH(k, c, ev.checks) if (!strcmp(S(c, "state"), "failure")) qj_push(bad, c);
      if (bad->n) {
        quadra_buf m = {0};
        QJ_EACH(k, c, bad) {
          quadra_buf_printf(&m, "%s%s: ", k ? "; " : "", S(c, "summary"));
          qj *d;
          QJ_EACH(j, d, qj_get(c, "details")) {
            if (j >= 5) break;
            quadra_buf_printf(&m, "%s%s", j ? "; " : "", S(d, "message"));
          }
        }
        quadra_raise_extra(x, 400, obj1(x, "checks", bad), "%s: %s", qj_gs(it, "message") ? qj_gs(it, "message") : "import", quadra_buf_take(&m, A_));
      }
    }
    quadra_lock_apply(x);
    qj *res = quadra_stage(x, text, 0, 1, 0, "migration", 0, 0, 0);
    quadra_unlock_apply(x);
    quadra_eval ev = {0};
    analyse(x, res, text, "additive", &ev);
    const char *now = qj_gs(it, "at") ? qj_gs(it, "at") : quadra_now(x);
    const char *author = qj_gs(it, "author") ? qj_gs(it, "author") : S(person, "id");
    const char *msg = qj_gs(it, "message") ? qj_gs(it, "message") : "Import";
    long long v = qj_gi(res, "version", 0);
    if (v > 0) {
      X(x, "insert into import_version (version) select $1::bigint where not exists (select 1 from quad_hist h where h.added_in = $1::bigint and h.retired_in = $1::bigint) "
           "on conflict do nothing",
        quadra_i(x, v));
      X(x, "delete from edit e using import_version i where i.version = $1::bigint and e.version = i.version", quadra_i(x, v));
    }
    if (!record) {
      X(x, "insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, at) values ($1, null, $2, $3, $4, 'migration', $5::text[], $6, $7, $8::timestamptz)",
        quadra_i(x, v), msg, author, action, quadra_pg_array(A_, ev.graphs), quadra_i(x, qj_gi(res, "adds", 0)), quadra_i(x, qj_gi(res, "retires", 0)), now);
      qj *o = qj_obj(A_);
      qj_set(o, "version", qj_int(A_, v));
      qj_set(o, "adds", qj_get(res, "adds"));
      qj_push(out, o);
      continue;
    }
    qj *pr = qj_obj(A_);
    static const char *pk[] = {"artifact", "graph", "filename", 0};
    for (int k = 0; pk[k]; k++)
      if (qj_get(it, pk[k])) qj_set(pr, pk[k], qj_get(it, pk[k]));
    qj *row = Q1(x, "insert into cs (title, note, action, params, update_text, class, author, author_kind, base_version, staged_head, status, edits, adds, retires, edit_hash, "
                    "graphs, subjects, created, updated, applied_version) values ($1, '', $2, $3::jsonb, $4, $5, $6, 'human', $7, $7, 'approved', '[]', $8, $9, $10, $11::text[], '{}', "
                    "$12::timestamptz, $12::timestamptz, $13) returning id, title",
                 msg, action, qj_text(A_, pr), text, ev.cls, author, quadra_i(x, v - 1), quadra_i(x, qj_gi(res, "adds", 0)), quadra_i(x, qj_gi(res, "retires", 0)),
                 S(res, "hash"), quadra_pg_array(A_, ev.graphs), now, quadra_i(x, v));
    long long id = qj_gi(row, "id", 0);
    X(x, "insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, at) values ($1, $2, $3, $4, $5, 'migration', $6::text[], $7, $8, $9::timestamptz)",
      quadra_i(x, v), quadra_i(x, id), S(row, "title"), author, action, quadra_pg_array(A_, ev.graphs), quadra_i(x, qj_gi(res, "adds", 0)),
      quadra_i(x, qj_gi(res, "retires", 0)), now);
    X(x, "update cs set status = 'applied' where id = $1", quadra_i(x, id));
    quadra_event(x, "head.moved", id, obj1(x, "version", qj_int(A_, v)));
    qj *o = qj_obj(A_);
    qj_set(o, "version", qj_int(A_, v));
    qj_set(o, "adds", qj_get(res, "adds"));
    qj_set(o, "changeset", qj_str(A_, quadra_cs_ref(x, id)));
    qj_push(out, o);
  }
  quadra_tids_clear(x->app->tids);
  quadra_ix_catch_up(x);
  quadra_head_changed(x->app);
  quadra_publish(x);
  return out;
}

static const char *POST_SQL =
    "with k as (select coalesce(m.value, pm.key, t.lex) as key, m.value is null and pm.key is not null as fresh "
    "from (select distinct g from ld_q where g <> 0) x join term t on t.id = x.g left join jsonb_each_text($6::jsonb) m on m.key = t.lex "
    "left join lateral (select p.value || '/' || substr(t.lex, length(p.key) + 1) as key from jsonb_each_text($13::jsonb) p "
    "where starts_with(t.lex, p.key) order by length(p.key) desc limit 1) pm on m.value is null), "
    "g as (select coalesce(array_agg(distinct key), '{}') as keys from k), "
    "d as (insert into data_graph (key, kind, created_by, at) select key, split_part(key, '/', 1), $9::text, $12::timestamptz from k where fresh on conflict do nothing), "
    "c as (insert into cs (title, action, params, author, author_kind, base_version, status, adds, retires, edit_hash, graphs, checks, applied_version, gating, created, updated) "
    "select $7::text, 'bulkLoad', $8::jsonb || jsonb_build_object('statements', $5::bigint, 'hash', $4::text), $9::text, $10::text, $1::bigint - 1, 'applied', $2::int, "
    "$3::int, $4::text, g.keys, $11::jsonb, $1::bigint, '{shacl}', $12::timestamptz, $12::timestamptz from g returning id, graphs) "
    "insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, config, at) "
    "select $1::bigint, c.id, $7::text, $9::text, 'bulkLoad', 'load', c.graphs, $2::int, $3::int, (select max(id) from app_config), $12::timestamptz from c";

typedef struct {
  const char *vals[13];
} postctx;

static int load_post(void *ctx, PGconn *db, long long v, long long adds, long long rets, const char *hash, long long st, quadra_err *e) {
  postctx *p = ctx;
  char b[5][32];
  snprintf(b[0], 32, "%lld", v);
  snprintf(b[1], 32, "%lld", adds);
  snprintf(b[2], 32, "%lld", rets);
  snprintf(b[4], 32, "%lld", st);
  const char *vals[13] = {b[0], b[1], b[2], hash, b[4], p->vals[5], p->vals[6], p->vals[7], p->vals[8], p->vals[9], p->vals[10], p->vals[11], p->vals[12]};
  return quadra_exec_cmd(db, POST_SQL, 13, vals, 0, e);
}

qj *quadra_bulk_load(quadra_ctx *x, const qj *paths, const qj *person, const char *graph, int replace, const char *syntax, const char *title, const qj *params) {
  if (!(quadra_cfg_board(CFG, person) || qj_gb(person, "_system"))) quadra_raise(x, 403, "bulk loads need the ontology board");
  const char *syn = 0;
  if (syntax && *syntax) {
    const char *s = quadra_lower(A_, syntax[0] == '.' ? syntax + 1 : syntax);
    static const char *m[][2] = {{"ttl", "ttl"}, {"turtle", "ttl"}, {"nt", "nt"}, {"ntriples", "nt"}, {"nq", "nq"}, {"nquads", "nq"}, {"trig", "trig"}, {0, 0}};
    for (int i = 0; m[i][0]; i++)
      if (!strcmp(m[i][0], s)) syn = m[i][1];
    if (!syn) quadra_raise(x, 400, "unknown syntax %s; use ttl, nt, nq or trig", syntax);
  }
  const char *gi = graph && *graph ? quadra_graph_param(x, graph, person) : 0;
  qj *gg = gi ? quadra_cfg_graph_by_iri(CFG, gi) : 0;
  if (gg && (qj_gb(gg, "read_only") || qj_gb(gg, "ontology"))) quadra_raise(x, 403, "graph %s is read-only", graph);
  qj *writable = qj_obj(A_);
  quadra_reg *rg = quadra_cfg_reg(CFG);
  for (int i = 0; i < rg->graphs->n; i++) {
    qj *g = rg->graphs->v[i];
    if (qj_gs(g, "iri") && !qj_gb(g, "read_only") && !qj_gb(g, "ontology") && !quadra_cfg_prefix_graph(CFG, rg->graphs->k[i])) qj_set(writable, S(g, "iri"), qj_get(g, "key"));
  }
  qj *prefixes = qj_obj(A_), *gp;
  QJ_EACH(i, gp, CFG->graph_prefixes) if (!qj_gb(qj_get(CFG->modules, qj_s(qj_at(gp, 1))), "read_only")) qj_set(prefixes, qj_s(qj_at(gp, 0)), qj_at(gp, 1));
  const char *ttl = title && *title ? title : gi ? quadra_printf(A_, "Bulk load into %s", S(gg, "key")) : "Bulk load";
  qj *pv = params ? qj_copy(A_, params) : qj_obj(A_);
  qj_set(pv, "graph", gi ? qj_str(A_, gi) : qj_null(A_));
  qj_set(pv, "replace", qj_bool(A_, replace));
  qj_set(pv, "files", qj_int(A_, qj_len(paths)));
  if (!qj_gs(pv, "source")) {
    quadra_buf sb = {0};
    if (qj_gs(pv, "filename") && *qj_gs(pv, "filename")) quadra_buf_put(&sb, qj_gs(pv, "filename"));
    else
      for (int i = 0; i < qj_len(paths) && sb.n < 500; i++) {
        const char *f = S0(paths->v[i]), *sl = strrchr(f, '/');
        quadra_buf_printf(&sb, "%s%s", i ? ", " : "", sl ? sl + 1 : f);
      }
    qj_set(pv, "source", qj_str(A_, quadra_buf_take(&sb, A_)));
  }
  qj *checks = qj_arr(A_), *ck = qj_obj(A_);
  qj_set(ck, "name", qj_str(A_, "SHACL"));
  qj_set(ck, "state", qj_str(A_, "success"));
  qj_set(ck, "summary", qj_str(A_, "SHACL 0/0"));
  qj_set(ck, "details", qj_arr(A_));
  qj_set(ck, "label", qj_str(A_, "SHACL 0/0"));
  qj_push(checks, ck);
  postctx pc = {{0}};
  pc.vals[5] = qj_text(A_, writable);
  pc.vals[6] = ttl;
  pc.vals[7] = qj_text(A_, pv);
  pc.vals[8] = S(person, "id");
  pc.vals[9] = quadra_cfg_kind_of(CFG, person);
  pc.vals[11] = quadra_now(x);
  pc.vals[12] = qj_text(A_, prefixes);
  quadra_load_req r = {0};
  int nf = qj_len(paths);
  const char **files = quadra_alloc(A_, sizeof *files * (size_t)(nf + 1));
  for (int i = 0; i < nf; i++) files[i] = S0(paths->v[i]);
  r.files = files;
  r.nfiles = nf;
  r.graph = gi;
  r.syntax = syn;
  const char **gs = quadra_alloc(A_, sizeof *gs * (size_t)(writable->n + 1));
  for (int i = 0; i < writable->n; i++) gs[i] = writable->k[i];
  r.graphs = gs;
  r.ngraphs = writable->n;
  const char **gpre = quadra_alloc(A_, sizeof *gpre * (size_t)(prefixes->n + 1));
  for (int i = 0; i < prefixes->n; i++) gpre[i] = prefixes->k[i];
  r.graph_prefixes = gpre;
  r.nprefixes = prefixes->n;
  r.replace = replace;
  r.params = qj_text(A_, pv);
  r.validator = x->app->validator.check ? &x->app->validator : 0;
  r.post = load_post;
  r.post_ctx = &pc;
  pc.vals[10] = qj_text(A_, checks);
  quadra_lock_apply(x);
  quadra_err e = {0};
  qj *res = quadra_load(quadra_wr(x), &r, A_, &e);
  if (!res) {
    quadra_unlock_apply(x);
    quadra_raise(x, 400, "%s", e.msg[0] ? e.msg : "load failed");
  }
  if (!qj_gb(res, "applied")) {
    quadra_unlock_apply(x);
    qj *chk = qj_get(res, "check"), *v = qj_get(chk, "violations");
    if (!v) {
      v = qj_arr(A_);
      qj *ev = qj_obj(A_);
      qj_set(ev, "shape", qj_null(A_));
      qj_set(ev, "kind", qj_str(A_, "shacl"));
      qj_set(ev, "error", qj_get(chk, "error"));
      qj_push(v, ev);
    }
    int n = (int)qj_gi(chk, "shapes", 0), nv = qj_len(v);
    qj *vx;
    QJ_EACH(i, vx, v) quadra_violation_finish(x, vx, qj_arr(A_));
    qj *keys = qj_arr(A_), *vv;
    QJ_EACH(i, vv, v) {
      const char *k = quadra_printf(A_, "%s\x1f%s\x1f%s", S(vv, "shape"), S(vv, "kind"), S(vv, "path"));
      if (!qj_has_str(keys, k)) qj_push(keys, qj_str(A_, k));
    }
    qj *extra = qj_obj(A_), *cl = qj_arr(A_), *fc = check(x, "SHACL", 1, quadra_printf(A_, "SHACL %d/%d", n - keys->n, n), v);
    qj_push(cl, fc);
    qj_set(extra, "checks", cl);
    qj_set(extra, "statements", qj_get(res, "statements"));
    qj_set(extra, "ms", qj_get(res, "ms"));
    quadra_raise_extra(x, 422, extra, "%d shape violation%s · load rolled back", nv, nv != 1 ? "s" : "");
  }
  long long v = qj_gi(res, "version", 0);
  qj *vrow = Q1(x, "select m.cs, c.graphs from vmeta m join cs c on c.id = m.cs where m.version = $1", quadra_i(x, v)), *gk;
  long long cid = qj_gi(vrow, "cs", 0);
  qj *addg = qj_arr(A_);
  QJ_EACH(i, gk, qj_get(vrow, "graphs")) if (!quadra_cfg_graph(CFG, qj_s(gk)) && quadra_cfg_dynamic_key(CFG, qj_s(gk))) qj_push(addg, gk);
  quadra_cfg_add_graphs(CFG, addg);
  qj_set(res, "graphs", qj_int(A_, qj_len(qj_get(vrow, "graphs"))));
  double t = quadra_now_ms();
  quadra_tids_clear(x->app->tids);
  quadra_ix_catch_up(x);
  qj_set(qj_get(res, "ms"), "index", qj_int(A_, (long long)(quadra_now_ms() - t + 0.5)));
  quadra_unlock_apply(x);
  quadra_event(x, "cs.applied", cid, obj1(x, "version", qj_int(A_, v)));
  quadra_event(x, "head.moved", cid, obj1(x, "version", qj_int(A_, v)));
  quadra_head_changed(x->app);
  quadra_publish(x);
  qj_set(res, "changeset", qj_str(A_, quadra_cs_ref(x, cid)));
  qj_set(res, "id", qj_int(A_, cid));
  qj_set(res, "checks", checks);
  qj_del(res, "check");
  return res;
}

qj *quadra_imports(quadra_ctx *x, const char *kind, long long page) {
  const char *k = kind && *kind ? kind : "";
  if (*k && strcmp(k, "quads") && strcmp(k, "vectors")) quadra_raise(x, 400, "kind must be quads or vectors");
  const char *src = "select 'quads' as kind, m.version as id, m.cs, m.title, m.author, m.at, m.graphs, m.adds::bigint as adds, m.retires::bigint as retires, "
                    "null::text as model, coalesce(c.params->>'source', '') as source, null::bigint as received, null::bigint as inserted, null::bigint as updated, "
                    "null::bigint as unchanged, null::bigint as rejected from vmeta m join import_version i on i.version = m.version left join cs c on c.id = m.cs "
                    "union all select 'vectors', v.id, null, null, v.author, v.at, '{}'::text[], null, null, v.model, v.source, v.received, v.inserted, v.updated, "
                    "v.unchanged, v.rejected from vec_import v";
  qj *n = Q1(x, quadra_printf(A_, "select count(*) as n from (%s) z where $1 = '' or z.kind = $1", src), k);
  qj *rows = Q(x, quadra_printf(A_, "select * from (%s) z where $1 = '' or z.kind = $1 order by z.at desc, z.id desc limit 50 offset $2", src), k,
               quadra_i(x, (page - 1) * 50));
  qj *items = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) {
    qj *o = qj_obj(A_);
    const char *kd = S(r, "kind");
    long long id = qj_gi(r, "id", 0);
    qj_set(o, "kind", qj_str(A_, kd));
    qj_set(o, "id", qj_int(A_, id));
    qj_set(o, "author", qj_get(r, "author"));
    qj_set(o, "at", qj_get(r, "at"));
    qj_set(o, "source", qj_get(r, "source"));
    if (!strcmp(kd, "quads")) {
      qj_set(o, "version", qj_int(A_, id));
      qj_set(o, "changeset", qj_gi(r, "cs", 0) ? qj_str(A_, quadra_cs_ref(x, qj_gi(r, "cs", 0))) : qj_null(A_));
      qj_set(o, "title", qj_get(r, "title"));
      qj_set(o, "graphs", qj_get(r, "graphs"));
      qj_set(o, "adds", qj_get(r, "adds"));
      qj_set(o, "retires", qj_get(r, "retires"));
      qj_set(o, "rows", qj_strf(A_, "/api/diff?from=%lld&to=%lld", id - 1, id));
    } else {
      static const char *ks[] = {"model", "received", "inserted", "updated", "unchanged", "rejected", 0};
      for (int j = 0; ks[j]; j++) qj_set(o, ks[j], qj_get(r, ks[j]));
      qj_set(o, "rows", qj_strf(A_, "/api/imports/rows?id=%lld", id));
    }
    qj_push(items, o);
  }
  qj *out = qj_obj(A_);
  qj_set(out, "total", qj_int(A_, qj_gi(n, "n", 0)));
  qj_set(out, "page", qj_int(A_, page));
  qj_set(out, "items", items);
  return out;
}

qj *quadra_import_rows(quadra_ctx *x, long long id, const char *after, long long size) {
  qj *imp = Q1(x, "select id, model from vec_import where id = $1", quadra_i(x, id));
  if (!imp) quadra_raise(x, 404, "no vector import %lld", id);
  qj *rows = Q(x, "select v.term, t.lex as node, v.h as hash from node_vec v join term t on t.id = v.term where v.imp = $1 and ($2::bigint is null or v.term > $2::bigint) "
                  "order by v.term limit $3",
               quadra_i(x, id), after && *after ? after : 0, quadra_i(x, size));
  qj *items = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) {
    qj *o = qj_obj(A_);
    qj_set(o, "node", qj_get(r, "node"));
    qj_set(o, "hash", qj_get(r, "hash"));
    qj_push(items, o);
  }
  qj *out = qj_obj(A_);
  qj_set(out, "id", qj_int(A_, id));
  qj_set(out, "model", qj_get(imp, "model"));
  qj_set(out, "items", items);
  qj_set(out, "next", qj_len(rows) == size ? qj_strf(A_, "%lld", qj_gi(rows->v[rows->n - 1], "term", 0)) : qj_null(A_));
  return out;
}
