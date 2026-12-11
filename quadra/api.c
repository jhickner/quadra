#include "api.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "assets.h"
#include "gz.h"
#include "auth.h"
#include "catalog.h"
#include "changes.h"
#include "counts.h"
#include "ix.h"
#include "links.h"
#include "mcp.h"
#include "ontology.h"
#include "rules.h"
#include "endpoint.h"
#include "gview.h"
#include "store.h"
#include "vectors.h"

#define CFG (x->app->cfg)

typedef struct {
  quadra_ctx *x;
  quadra_req *r;
  qj *p;
  qj *body;
  const char *id, *act, *sha;
  int status;
  const char *headers, *audit_rule, *audit_target, *audit_detail, *csrf;
} call;

typedef qj *(*api_fn)(call *c);

static const char *S(const qj *o, const char *k) {
  const char *s = qj_gs(o, k);
  return s ? s : "";
}

static const char *qp(call *c, const char *k) { return quadra_req_param(c->r, k); }

static qj *body(call *c) {
  if (c->body) return c->body;
  quadra_ctx *x = c->x;
  quadra_err e = {0};
  if (quadra_req_body(c->r, A_, &e)) quadra_raise(x, e.status, "%s", e.msg);
  qj *b = c->r->body_len ? qj_parse(A_, c->r->body, c->r->body_len, &e) : 0;
  c->body = b && b->t == QJ_OBJ ? b : qj_obj(A_);
  return c->body;
}

static long long qint(call *c, const char *k, long long def) {
  const char *v = qp(c, k);
  if (!v || !*v) return def;
  char *e;
  long long n = strtoll(v, &e, 10);
  if (*e) quadra_raise(c->x, 400, "invalid literal for int() with base 10: '%s'", v);
  return n;
}

static long long clamp(long long v, long long lo, long long hi) { return v < lo ? lo : v > hi ? hi : v; }

static int vis_key_ok(const char *k) {
  if (!k || !*k) return 0;
  for (; *k; k++)
    if (*k == ',' || *k == ' ' || *k == '\t' || *k == '\n' || *k == '\r' || *k == '\f' || *k == '\v') return 0;
  return 1;
}

static void add_keys(quadra_ctx *x, qj *out, const char *v) {
  if (!v) return;
  char *d = quadra_strdup(A_, v), *save = 0;
  for (char *t = strtok_r(d, " ,\t\n\r", &save); t; t = strtok_r(0, " ,\t\n\r", &save))
    if (!qj_has_str(out, t)) qj_push(out, qj_str(A_, t));
}

static void set_vis(quadra_ctx *x, quadra_req *r) {
  int sp = !strcmp(r->path, "/sparql");
  quadra_err e = {0};
  const char *a = quadra_vis_time(x, quadra_req_header(r, "x-quadra-asof"), &e);
  if (!a && !e.msg[0] && sp) a = quadra_vis_time(x, quadra_req_param(r, "asof"), &e);
  if (e.msg[0]) {
    x->vis_bad = 1;
    x->vis_err = e;
    return;
  }
  x->vis_asof = a;
  qj *h = qj_arr(A_);
  add_keys(x, h, quadra_req_header(r, "x-quadra-hide"));
  if (sp) add_keys(x, h, quadra_req_param(r, "hide"));
  qj_sort(h, qj_cmp_str);
  x->vis_hide = h;
}

static const char *const ROUTE_GROUPS[][12] = {
    {"session", "/api/session", "/api/me", "/api/auth", "/api/login", "/api/logout", "/api/setup", "/api/index/status", 0},
    {"sparql", "/sparql", "/api/query", "/api/typed-query", 0},
    {"graph", "/api/graph/", 0},
    {"search", "/api/search", 0},
    {"similar", "/api/similar", 0},
    {"facts", "/api/terms/facts", 0},
    {"terms", "/api/terms", "/api/resolve", "/api/impact", 0},
    {"schema", "/api/schema", "/api/ontology", "/api/graphs", "/api/catalog", "/api/deprecations", "/api/config", 0},
    {"vectors", "/api/vectors", "/api/embeddings", "/api/imports", 0},
    {"changes", "/api/changesets", "/api/validate", "/api/comments", "/api/watch", "/api/events", "/api/workspaces", "/api/rules", "/api/queries", "/api/artifacts",
     "/api/load", 0},
    {"versions", "/api/versions", "/api/diff", "/api/releases", 0},
    {"admin", "/api/admin", "/api/audit", "/api/users", "/api/tokens", "/api/roles", "/api/sessions", 0},
    {0}};

static const char *const CUT_ROUTES[] = {"/api/session", "/api/me", "/api/auth", "/api/index/status", "/sparql", "/api/query", "/api/query/explain",
                                         "/api/query/cancel", "/api/query/catalog", "/api/typed-query", "/api/search", "/api/similar", "/api/terms", "/api/terms/facts",
                                         "/api/terms/preview", "/api/terms/thread", "/api/terms/count", "/api/graph/node", "/api/graph/nb", "/api/graph/reach", "/api/graph/uses", "/api/graph/classes",
                                         "/api/graph/schema", "/api/graph/insts", "/api/graph/facet",
                                         "/api/schema", "/api/ontology", "/api/embeddings", "/api/config", 0};

static const char *route_group(const char *path) {
  if (!strcmp(path, "/api/queries")) return "sparql";
  for (int i = 0; ROUTE_GROUPS[i][0]; i++)
    for (int j = 1; ROUTE_GROUPS[i][j]; j++) {
      const char *x = ROUTE_GROUPS[i][j];
      size_t n = strlen(x);
      if (!strncmp(path, x, n) && (!path[n] || x[n - 1] == '/' || path[n] == '/')) return ROUTE_GROUPS[i][0];
    }
  return "other";
}

static void route_gate(quadra_ctx *x, quadra_req *r, const qj *p) {
  const char *g = route_group(r->path);
  if (!strcmp(g, "session")) return;
  qj *rs = qj_arr(A_), *v;
  if (qj_gb(p, "_user")) {
    QJ_EACH(i, v, qj_get(p, "roles")) {
      qj *rc = qj_s(v) ? qj_get(CFG->roles, qj_s(v)) : 0;
      qj_push(rs, rc ? rc : qj_obj(A_));
    }
    if (!rs->n) qj_push(rs, qj_obj(A_));
  } else qj_push(rs, (qj *)quadra_cfg_role_of(CFG, p));
  int open = 0, need = 0, ok = 0;
  QJ_EACH(i, v, rs) {
    qj *rl = qj_get(v, "routes");
    if (!qj_is(rl, QJ_ARR)) open = 1;
    else if (qj_has_str(rl, g)) ok = 1;
    if (qj_gs(v, "asof") && !strcmp(qj_gs(v, "asof"), "required")) need = 1;
  }
  if (!open && !ok) quadra_raise(x, 403, "this token may not call %s (route group %s)", r->path, g);
  if (x->vis_bad) return;
  if (need && !x->vis_asof) quadra_raise(x, 400, "this token must send X-Quadra-Asof");
  if (x->vis_asof || qj_len(x->vis_hide)) {
    int cut = !strcmp(r->path, "/api/queries") && !strcmp(r->method, "GET");
    for (int i = 0; !cut && CUT_ROUTES[i]; i++) cut = !strcmp(CUT_ROUTES[i], r->path);
    if (!cut) quadra_raise(x, 400, "%s does not apply X-Quadra-Asof or X-Quadra-Hide; call it without them", r->path);
  }
}

static qj *who(quadra_ctx *x, quadra_req *r, int *st, const char **csrf) {
  const char *ck = 0;
  *st = 401;
  *csrf = 0;
  qj *pp = quadra_auth_identify(x, r, &ck);
  if (!pp) return 0;
  if (ck && !quadra_auth_csrf_ok(x, r, ck) && strcmp(r->path, "/api/login") && strcmp(r->path, "/api/logout")) {
    *st = 403;
    return 0;
  }
  if (ck) *csrf = quadra_auth_csrf_for(A_, ck);
  set_vis(x, r);
  qj *p = qj_copy(A_, pp);
  route_gate(x, r, p);
  if (!strcmp(quadra_cfg_kind_of(CFG, p), "agent")) {
    qj_set(p, "_model", qj_sorn(A_, quadra_req_header(r, "x-onto-model")));
    qj_set(p, "_prompt_hash", qj_sorn(A_, quadra_req_header(r, "x-onto-prompt-hash")));
  }
  return p;
}

static const char *unauth_msg(int st) { return st == 403 ? "CSRF token missing or wrong" : "sign in required"; }

static void audit_d(quadra_ctx *x, const qj *p, const char *action, const char *target, const char *result, const char *error, const char *rule, const char *detail) {
  char err[501];
  snprintf(err, sizeof err, "%s", error ? error : "");
  const char *d = detail ? detail : "";
  if (strlen(d) > 2000) d = quadra_strndup(A_, d, 2000);
  X(x, "insert into audit (at, person, kind, model, prompt_hash, action, target, base_version, result, error, rule, detail) values ($1::timestamptz, $2, $3, $4, $5, $6, $7, "
       "(select max(id) from version), $8, $9, $10, $11)",
    quadra_now(x), p ? S(p, "id") : "", p ? quadra_cfg_kind_of(CFG, p) : "", qj_gs(p, "_model"), qj_gs(p, "_prompt_hash"), action, target ? target : "", result, err, rule, d);
}

static void audit(quadra_ctx *x, const qj *p, const char *action, const char *target, const char *result, const char *error, const char *rule) {
  audit_d(x, p, action, target, result, error, rule, "");
}

static void audit_quiet(quadra_ctx *x, const qj *p, const char *action, const char *target, const char *result, const char *error, const char *rule) {
  jmp_buf jb, *old = x->jb;
  x->jb = &jb;
  if (!setjmp(jb)) audit(x, p, action, target, result, error, rule);
  x->jb = old;
}

static long long ver(call *c) {
  quadra_ctx *x = c->x;
  const char *v = qp(c, "version");
  if (!v || !*v || !strcmp(v, "latest") || !strcmp(v, "head")) return -1;
  int dig = 1;
  for (const char *p = v; *p; p++)
    if (!isdigit((unsigned char)*p)) dig = 0;
  if (dig) return atoll(v);
  qj *r = Q1(x, "select version from release where name = $1", v);
  if (!r) quadra_raise(x, 404, "unknown version or release %s", v);
  return qj_gi(r, "version", 0);
}

static long long ver_of(call *c, const qj *v) {
  quadra_ctx *x = c->x;
  if (!v || v->t == QJ_NULL) return -1;
  if (v->t == QJ_INT) return v->i;
  const char *s = qj_s(v);
  if (!s || !*s || !strcmp(s, "latest") || !strcmp(s, "head")) return -1;
  if (quadra_is_int(s)) return atoll(s);
  qj *r = Q1(x, "select version from release where name = $1", s);
  if (!r) quadra_raise(x, 404, "unknown version or release %s", s);
  return qj_gi(r, "version", 0);
}

static qj *lst(call *c, const char *k) {
  qj *v = quadra_req_params(c->r, k), *o = qj_arr(c->x->a.head ? &c->x->a : &c->x->a), *i;
  QJ_EACH(n, i, v) if (qj_s(i) && *qj_s(i)) qj_push(o, i);
  return o;
}

static qj *lst_blank(call *c, const char *k) {
  qj *v = quadra_req_params(c->r, k), *o = qj_arr(&c->x->a), *i;
  QJ_EACH(n, i, v) if (qj_s(i)) qj_push(o, i);
  return o;
}

static qj *obj(quadra_ctx *x) { return qj_obj(A_); }

static qj *person_view(quadra_ctx *x, const qj *p) {
  qj *o = obj(x), *gl = qj_arr(A_), *g;
  qj_set(o, "id", qj_get(p, "id"));
  qj_set(o, "name", qj_str(A_, qj_gs(p, "name") ? qj_gs(p, "name") : S(p, "id")));
  qj_set(o, "title", qj_str(A_, S(p, "title")));
  qj_set(o, "role", qj_get(p, "role") ? qj_get(p, "role") : qj_null(A_));
  qj_set(o, "roles", quadra_auth_roles_of(x, p));
  qj_set(o, "admin", qj_bool(A_, qj_gb(p, "admin")));
  qj_set(o, "kind", qj_str(A_, quadra_cfg_kind_of(CFG, p)));
  qj_set(o, "via", qj_sorn(A_, qj_gs(p, "_via")));
  qj *groups = qj_get(p, "groups") ? qj_get(p, "groups") : qj_arr(A_);
  qj_set(o, "groups", groups);
  QJ_EACH(i, g, groups) qj_push(gl, qj_str(A_, quadra_cfg_group_label(CFG, qj_s(g))));
  qj_set(o, "group_labels", gl);
  int board = quadra_cfg_board(CFG, p);
  qj_set(o, "board", qj_bool(A_, board));
  qj *can = qj_copy(A_, qj_get(quadra_cfg_role_of(CFG, p), "can"));
  if (!qj_is(can, QJ_ARR)) can = qj_arr(A_);
  if (board) qj_push(can, qj_str(A_, "approve"));
  qj_set(o, "can", can);
  return o;
}

static const char *needs_me(quadra_ctx *x, const qj *p, quadra_params *pr) {
  if (!strcmp(quadra_cfg_kind_of(CFG, p), "agent")) {
    qj *al = qj_arr(A_);
    qj_push(al, qj_get(p, "id"));
    qj_push(al, qj_str(A_, S(p, "role")));
    qj_push(al, qj_str(A_, "*"));
    return quadra_printf(A_, "status = 'proposed' and author <> %s and action <> 'setRule' and exists (select 1 from jsonb_array_elements(required) x "
                             "cross join lateral jsonb_array_elements_text(coalesce(x->'rules', '[]'::jsonb)) rr join approval_rule ar on rr = 'R-' || lpad(ar.id::text, 3, '0') "
                             "where ar.active and ar.agent_approvers && %s::text[])",
                         quadra_param(pr, S(p, "id")), quadra_param(pr, quadra_pg_array(A_, al)));
  }
  return quadra_printf(A_, "status = 'proposed' and author <> %s and exists (select 1 from jsonb_array_elements(required) x where x->>'group' = any(%s::text[]))",
                       quadra_param(pr, S(p, "id")), quadra_param(pr, quadra_pg_array(A_, qj_get(p, "groups") ? qj_get(p, "groups") : qj_arr(A_))));
}

static qj *counts(quadra_ctx *x, const qj *p) {
  quadra_params pr = {.a = A_};
  const char *f = needs_me(x, p, &pr);
  qj *nm = quadra_count_cap(x, quadra_printf(A_, "select 1 from cs where status = 'proposed' and %s", f), pr.n, pr.v, 0);
  qj *ncs = quadra_count_cap(x, "select 1 from cs", 0, 0, 0);
  qj *nws = quadra_count_cap(x, "select 1 from workspace", 0, 0, 0);
  qj *npr = quadra_count_cap(x, "select 1 from cs where status in ('proposed', 'approved') and action = 'promote'", 0, 0, 0);
  const char *ms = quadra_pg_array(A_, quadra_cfg_readable_markings(CFG, A_, p));
  qj *dc = quadra_count_cap(x, "select 1 from ix where status = 'deprecated' and marking = any($1::text[])", 1, (const char *[]){ms}, 0);
  qj *o = obj(x);
  qj_set(o, "rules", qj_get(Q10(x, "select count(*) as n from approval_rule where active"), "n"));
  qj_set(o, "needs_me", qj_at(nm, 0));
  qj_set(o, "needs_me_capped", qj_at(nm, 1));
  qj_set(o, "changesets", qj_at(ncs, 0));
  qj_set(o, "changesets_capped", qj_at(ncs, 1));
  qj_set(o, "workspaces", qj_at(nws, 0));
  qj_set(o, "workspaces_capped", qj_at(nws, 1));
  qj_set(o, "promotions", qj_at(npr, 0));
  qj_set(o, "promotions_capped", qj_at(npr, 1));
  qj_set(o, "deprecations", qj_at(dc, 0));
  qj_set(o, "deprecations_capped", qj_at(dc, 1));
  return o;
}

static qj *h_session(call *c) {
  quadra_ctx *x = c->x;
  qj *o = obj(x);
  qj_set(o, "person", person_view(x, c->p));
  qj_set(o, "instance", quadra_cfg_public(CFG, A_));
  qj_set(o, "head", qj_int(A_, quadra_head(x)));
  qj_set(o, "now", qj_str(A_, quadra_now(x)));
  qj_set(o, "mcp", quadra_cfg_mcp_for(CFG, A_, c->p));
  qj_set(o, "counts", counts(x, c->p));
  qj_set(o, "auth", qj_str(A_, x->au.mode));
  qj_set(o, "source", qj_str(A_, x->au.source));
  qj_set(o, "csrf", qj_sorn(A_, c->csrf));
  return o;
}

static qj *h_search(call *c) {
  quadra_ctx *x = c->x;
  qj *f = obj(x);
  qj_set(f, "q", qj_str(A_, qp(c, "q") ? qp(c, "q") : ""));
  static const char *ks[] = {"prefix", "type", "status", "owner", "graph", 0};
  for (int i = 0; ks[i]; i++) qj_set(f, ks[i], strcmp(ks[i], "type") ? lst_blank(c, ks[i]) : lst(c, ks[i]));
  long long page = qint(c, "page", 1);
  if (page < 1) page = 1;
  long long size = qint(c, "size", qj_gi(CFG->limits, "search_page", 50));
  if (size > 200) size = 200;
  if (size < 1) size = 1;
  qj *r = quadra_ix_search(x, f, c->p, page, size, qp(c, "sort") ? qp(c, "sort") : "relevance");
  if (quadra_ix_rebuilding(x->app)) qj_set(r, "index", qj_str(A_, "rebuilding"));
  return r;
}

static qj *h_similar(call *c) { return quadra_ix_similar(c->x, qp(c, "text") ? qp(c, "text") : "", c->p, qint(c, "limit", 10)); }

static const char *term_iri(call *c) {
  quadra_ctx *x = c->x;
  const char *iri = qp(c, "iri");
  if (!iri) iri = "";
  if (strchr(iri, ':') && !quadra_starts(iri, "urn:") && !quadra_starts(iri, "http:") && !quadra_starts(iri, "https:"))
    iri = quadra_expand(A_, &quadra_cfg_reg(CFG)->prefixes, iri);
  return iri;
}

static qj *term_or_redirect(call *c, const char *iri, qj *t) {
  quadra_ctx *x = c->x;
  if (!t) {
    qj *r = quadra_resolve(x, iri, -1);
    if (strcmp(S(r, "iri"), iri)) {
      qj *o = obj(x);
      qj_set(o, "redirect", r);
      return o;
    }
    quadra_raise(x, 404, "not found");
  }
  if (qj_gb(t, "forbidden")) quadra_raise(x, 403, "restricted");
  return 0;
}

static int watching(quadra_ctx *x, const char *iri, const qj *p) { return Q1(x, "select 1 as x from watch where person = $1 and target = $2", S(p, "id"), iri) != 0; }

static qj *h_term(call *c) {
  quadra_ctx *x = c->x;
  const char *iri = term_iri(c);
  long long v = ver(c);
  qj *t = quadra_term(x, iri, c->p, v, clamp(qint(c, "size", 50), 1, 200));
  qj *bad = term_or_redirect(c, iri, t);
  if (bad) return bad;
  qj *oc = x->vis_asof || qj_len(x->vis_hide) ? 0 : Q1(x, "with m as materialized (select id, status from cs where subjects @> array[$1]::text[]) "
                                                       "select id from m where status in ('proposed', 'approved') order by id desc limit 1", iri);
  qj *card = oc ? quadra_cs_card(x, qj_gi(oc, "id", 0)) : 0;
  qj_set(t, "open_changeset", card ? card : qj_null(A_));
  qj_set(t, "watching", qj_bool(A_, watching(x, iri, c->p)));
  qj *one = qj_arr(A_);
  qj_push(one, qj_str(A_, iri));
  qj *l = qj_get(quadra_links_resolve(x, one, c->p, v), iri);
  qj_set(t, "link", l ? l : qj_null(A_));
  return t;
}

static qj *h_preview(call *c) {
  quadra_ctx *x = c->x;
  const char *iri = term_iri(c);
  qj *t = quadra_term_preview(x, iri, c->p, ver(c));
  qj *bad = term_or_redirect(c, iri, t);
  if (bad) return bad;
  qj_set(t, "watching", qj_bool(A_, watching(x, iri, c->p)));
  return t;
}

static qj *source_preds(quadra_ctx *x) {
  qj *o = qj_arr(A_), *sp = qj_get(CFG->raw, "source_predicates"), *s;
  qj_push(o, qj_str(A_, Q_DERIVED));
  if (qj_truthy(sp)) QJ_EACH(i, s, sp) qj_push(o, s);
  else qj_push(o, qj_str(A_, "https://example.org/lifecycle/referencesDoc"));
  return o;
}

static qj *h_facts(call *c) {
  quadra_ctx *x = c->x;
  long long v = ver(c);
  const char *kind = qp(c, "set");
  qj *preds = kind && !strcmp(kind, "sources") ? source_preds(x) : kind && !strcmp(kind, "mappings") ? quadra_skos_match(x) : 0;
  if (!preds) {
    qj *l = lst(c, "pred");
    preds = qj_len(l) ? l : 0;
  }
  qj *r = quadra_facts(x, term_iri(c), c->p, v, qp(c, "dir") ? qp(c, "dir") : "out", preds, qp(c, "after"), clamp(qint(c, "size", 50), 1, 500), 0);
  if (kind && !strcmp(kind, "sources")) quadra_links_attach(x, qj_get(r, "items"), c->p, v);
  return r;
}

static qj *h_history(call *c) { return quadra_history(c->x, term_iri(c), qp(c, "before"), clamp(qint(c, "size", 50), 1, 200)); }

static qj *h_resolve(call *c) {
  if (!qp(c, "iri")) quadra_raise(c->x, 400, "'iri'");
  return quadra_resolve(c->x, qp(c, "iri"), ver(c));
}

static qj *h_term_changesets(call *c) {
  quadra_ctx *x = c->x;
  const char *iri = term_iri(c);
  long long size = clamp(qint(c, "size", 50), 1, 200);
  const char *before = qp(c, "before");
  qj *rows = Q(x, "with m as materialized (select id from cs where subjects @> array[$1]::text[] and id < $2::bigint) "
                  "select c.id, c.title, c.status, c.author, c.action, c.updated from cs c join (select id from m order by id desc limit $3) z using (id) order by c.id desc", iri,
               before && *before ? before : QUADRA_VMAX, quadra_i(x, size + 1));
  qj *items = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) {
    if (i >= size) break;
    qj *o = obj(x);
    qj_set(o, "ref", qj_str(A_, quadra_cs_ref(x, qj_gi(r, "id", 0))));
    qj_set(o, "id", qj_get(r, "id"));
    qj_set(o, "title", qj_get(r, "title"));
    qj_set(o, "status", qj_get(r, "status"));
    qj_set(o, "action", qj_get(r, "action"));
    qj_set(o, "author", qj_get(r, "author"));
    qj_set(o, "author_name", qj_str(A_, quadra_cfg_person_name(CFG, S(r, "author"))));
    qj_set(o, "updated", qj_get(r, "updated"));
    qj_push(items, o);
  }
  qj *o = obj(x);
  qj_set(o, "items", items);
  qj_set(o, "next", qj_len(rows) > size ? qj_get(rows->v[size - 1], "id") : qj_null(A_));
  return o;
}

static qj *cur_dec(quadra_ctx *x, const char *s) {
  if (!s || !*s) return obj(x);
  size_t n;
  char *d = quadra_b64url_dec(A_, s, &n);
  quadra_err e;
  qj *v = d ? qj_parse(A_, d, n, &e) : 0;
  return v && v->t == QJ_OBJ ? v : obj(x);
}

static qj *git_grep(quadra_ctx *x, const char *root, const qj *globs, const qj *needles) {
  const char *argv[64];
  int k = 0;
  argv[k++] = "git";
  argv[k++] = "-C";
  argv[k++] = root;
  argv[k++] = "grep";
  argv[k++] = "-l";
  argv[k++] = "-F";
  argv[k++] = "-I";
  qj *n;
  QJ_EACH(i, n, needles) if (qj_s(n) && *qj_s(n) && k < 40) {
    argv[k++] = "-e";
    argv[k++] = qj_s(n);
  }
  argv[k++] = "--";
  QJ_EACH(i, n, globs) if (k < 62) argv[k++] = qj_s(n);
  argv[k] = 0;
  char *out = 0;
  qj *hits = qj_arr(A_);
  if (quadra_run(A_, argv, 0, 0, &out, 0, 0) > 1 || !out) return hits;
  char *save = 0;
  for (char *l = strtok_r(out, "\n", &save); l && hits->n < 50; l = strtok_r(0, "\n", &save)) qj_push(hits, qj_str(A_, l));
  return hits;
}

static const char *expand_home(quadra_ctx *x, const char *p) {
  char *h = getenv("HOME");
  return p && p[0] == '~' && h ? quadra_printf(A_, "%s%s", h, p + 1) : p ? p : "";
}

static qj *consumers_page(quadra_ctx *x, const char *iri, const qj *p, const char *after, const char **next) {
  long long t = quadra_tid(x, iri);
  const char *gids = quadra_pg_int_array(A_, quadra_readable_gids(x, p));
  qj *cur = cur_dec(x, after), *nxt = obj(x), *cons = qj_arr(A_);
  *next = 0;
  if (t < 0) return cons;
  long long ty = quadra_tid(x, Q_RDF_TYPE);
  qj *dl = obj(x);
  for (int i = 0; i < qj_len(CFG->consumers); i++)
    if (!strcmp(S(CFG->consumers->v[i], "adapter"), "data-links")) qj_set(dl, CFG->consumers->k[i], CFG->consumers->v[i]);
  int scan = 500, size = 200;
  if (dl->n && ty >= 0) {
    qj *cands = qj_arr(A_);
    for (int d = 0; d < 2; d++) {
      const char *dk = d ? "i" : "o", *col = d ? "o" : "s", *other = d ? "s" : "o";
      const char *kl = d ? "q.s, q.p, q.g" : "q.p, q.o, q.g";
      const char *cv = qj_gs(cur, dk);
      if (cv && !strcmp(cv, "-")) {
        qj_set(nxt, dk, qj_str(A_, "-"));
        continue;
      }
      const char *w = quadra_printf(A_, "q.%s = %lld and q.g = any('%s'::bigint[])", col, t, gids);
      if (cv && *cv) {
        long long a1 = 0, a2 = 0, a3 = 0;
        sscanf(cv, "%lld.%lld.%lld", &a1, &a2, &a3);
        w = quadra_printf(A_, "%s and (%s) > (%lld, %lld, %lld)", w, kl, a1, a2, a3);
      }
      qj *rows = Q0(x, quadra_printf(A_, "select q.%s as x, array[%s] as k from quad_head q where %s order by %s limit %d", other, kl, w, kl, scan + 1)), *r;
      if (qj_len(rows) > scan) {
        rows = qj_slice(A_, rows, 0, scan);
        qj *k = qj_get(rows->v[scan - 1], "k");
        qj_set(nxt, dk, qj_strf(A_, "%lld.%lld.%lld", qj_i(qj_at(k, 0)), qj_i(qj_at(k, 1)), qj_i(qj_at(k, 2))));
      } else qj_set(nxt, dk, qj_str(A_, "-"));
      QJ_EACH(i, r, rows) qj_push(cands, qj_get(r, "x"));
    }
    qj *cids = obj(x);
    for (int i = 0; i < dl->n; i++) {
      long long cid = quadra_tid(x, S(dl->v[i], "class"));
      if (cid >= 0) qj_set(cids, dl->k[i], qj_int(A_, cid));
    }
    if (cands->n && cids->n) {
      qj *cl = qj_arr(A_);
      for (int i = 0; i < cids->n; i++) qj_push(cl, cids->v[i]);
      qj *rows = Q(x, "select distinct x.id, t.lex, k.c from unnest($1::bigint[]) x(id) cross join unnest($2::bigint[]) k(c) join term t on t.id = x.id "
                      "where exists (select 1 from quad_head y where y.s = x.id and y.p = $3 and y.o = k.c) order by t.lex limit $4",
                   quadra_pg_int_array(A_, cands), quadra_pg_int_array(A_, cl), quadra_i(x, ty), quadra_i(x, size)),
         *r;
      QJ_EACH(i, r, rows) {
        const char *k = 0;
        for (int j = 0; j < cids->n; j++)
          if (qj_i(cids->v[j]) == qj_gi(r, "c", -1)) k = cids->k[j];
        qj *o = obj(x);
        qj_set(o, "kind", qj_str(A_, k));
        qj_set(o, "label", qj_str(A_, qj_gs(qj_get(dl, k), "label") ? qj_gs(qj_get(dl, k), "label") : k));
        qj_set(o, "iri", qj_get(r, "lex"));
        const char *q = quadra_cfg_qname(CFG, A_, S(r, "lex"));
        qj_set(o, "qname", q ? qj_str(A_, q) : qj_null(A_));
        qj_set(o, "name", qj_null(A_));
        qj_push(cons, o);
      }
    }
  }
  for (int i = 0; i < qj_len(CFG->consumers); i++) {
    const char *k = CFG->consumers->k[i];
    qj *ck = CFG->consumers->v[i];
    const char *ad = S(ck, "adapter");
    if (!strcmp(ad, "derived-graph")) {
      const char *dk = quadra_printf(A_, "d:%s", k), *cv = qj_gs(cur, dk);
      qj *g = quadra_cfg_graph(CFG, S(ck, "graph"));
      long long gi = g ? quadra_tid(x, S(g, "iri")) : -1;
      if ((cv && !strcmp(cv, "-")) || gi < 0) {
        qj_set(nxt, dk, qj_str(A_, "-"));
        continue;
      }
      qj *rows = Q(x, "select distinct q.s, sp_ntid(q.s) as nt from quad_head q where q.o = $1 and q.g = $2 and q.s > $3 order by q.s limit $4", quadra_i(x, t),
                   quadra_i(x, gi), cv && *cv ? cv : "-1", quadra_i(x, size + 1)),
         *r;
      qj_set(nxt, dk, qj_len(rows) > size ? qj_strf(A_, "%lld", qj_gi(rows->v[size - 1], "s", 0)) : qj_str(A_, "-"));
      QJ_EACH(j, r, rows) {
        if (j >= size) break;
        qj *o = obj(x);
        qj_set(o, "kind", qj_str(A_, k));
        qj_set(o, "label", qj_str(A_, qj_gs(ck, "label") ? qj_gs(ck, "label") : k));
        qj_set(o, "iri", qj_str(A_, quadra_iri_of(A_, S(r, "nt"))));
        qj_set(o, "qname", qj_str(A_, quadra_cfg_short(CFG, A_, S(r, "nt"))));
        qj_set(o, "name", qj_null(A_));
        qj_push(cons, o);
      }
    } else if (!strcmp(ad, "git-scan") && !(after && *after)) {
      const char *root = expand_home(x, S(ck, "path"));
      if (quadra_is_dir(root)) {
        qj *needles = qj_arr(A_), *globs = qj_get(ck, "globs");
        if (!globs) {
          globs = qj_arr(A_);
          qj_push(globs, qj_str(A_, "*"));
        }
        qj_push(needles, qj_str(A_, iri));
        const char *qn = quadra_cfg_qname(CFG, A_, iri);
        if (qn) qj_push(needles, qj_str(A_, qn));
        qj *h;
        QJ_EACH(j, h, git_grep(x, root, globs, needles)) {
          qj *o = obj(x);
          qj_set(o, "kind", qj_str(A_, k));
          qj_set(o, "label", qj_str(A_, qj_gs(ck, "label") ? qj_gs(ck, "label") : k));
          qj_set(o, "iri", qj_null(A_));
          qj_set(o, "name", h);
          qj_push(cons, o);
        }
      }
    }
  }
  qj *iris = qj_arr(A_), *o;
  QJ_EACH(i, o, cons) if (qj_gs(o, "iri")) qj_push(iris, qj_get(o, "iri"));
  qj *lab = quadra_labels(x, iris);
  QJ_EACH(i, o, cons) if (qj_gs(o, "iri")) qj_set(o, "name", qj_get(lab, qj_gs(o, "iri")) ? qj_get(lab, qj_gs(o, "iri")) : qj_get(o, "qname"));
  int more = 0;
  for (int i = 0; i < nxt->n; i++)
    if (strcmp(S(nxt, nxt->k[i]), "-")) more = 1;
  if (more) {
    const char *t2 = qj_text(A_, nxt);
    *next = quadra_b64url_enc(A_, t2, strlen(t2));
  }
  return cons;
}

static qj *consumers_count(quadra_ctx *x, const char *iri, const qj *p) {
  long long t = quadra_tid(x, iri), cap = QCAP(x), n = 0;
  int capped = 0;
  qj *o = qj_arr(A_);
  if (t < 0) {
    qj_push(o, qj_int(A_, 0));
    qj_push(o, qj_bool(A_, 0));
    return o;
  }
  const char *gids = quadra_pg_int_array(A_, quadra_readable_gids(x, p));
  long long ty = quadra_tid(x, Q_RDF_TYPE);
  qj *cids = qj_arr(A_);
  for (int i = 0; i < qj_len(CFG->consumers); i++)
    if (!strcmp(S(CFG->consumers->v[i], "adapter"), "data-links")) {
      long long c = quadra_tid(x, S(CFG->consumers->v[i], "class"));
      if (c >= 0) qj_push(cids, qj_int(A_, c));
    }
  if (cids->n && ty >= 0) {
    qj *r = Q1(x, quadra_printf(A_, "with o as (select q.o as x from quad_head q where q.s = $1 and q.g = any($2::bigint[]) limit %lld), "
                                    "i as (select q.s as x from quad_head q where q.o = $1 and q.g = any($2::bigint[]) limit %lld) "
                                    "select (select count(*) from o) > %lld or (select count(*) from i) > %lld as cut, "
                                    "(select count(*) from (select distinct z.x, k.c from (select x from o union select x from i) z cross join unnest($3::bigint[]) k(c) "
                                    "where exists (select 1 from quad_head y where y.s = z.x and y.p = $4 and y.o = k.c)) w) as n",
                                cap + 1, cap + 1, cap, cap),
               quadra_i(x, t), gids, quadra_pg_int_array(A_, cids), quadra_i(x, ty));
    n += qj_gi(r, "n", 0);
    capped = capped || qj_gb(r, "cut");
  }
  for (int i = 0; i < qj_len(CFG->consumers); i++) {
    qj *ck = CFG->consumers->v[i];
    if (!strcmp(S(ck, "adapter"), "derived-graph")) {
      qj *g = quadra_cfg_graph(CFG, S(ck, "graph"));
      long long gi = g ? quadra_tid(x, S(g, "iri")) : -1;
      if (gi >= 0) {
        qj *cc = quadra_count_cap(x, "select distinct q.s from quad_head q where q.o = $1 and q.g = $2", 2, (const char *[]){quadra_i(x, t), quadra_i(x, gi)}, 0);
        n += qj_i(qj_at(cc, 0));
        capped = capped || qj_truthy(qj_at(cc, 1));
      }
    } else if (!strcmp(S(ck, "adapter"), "git-scan")) {
      const char *root = expand_home(x, S(ck, "path"));
      if (quadra_is_dir(root)) {
        qj *needles = qj_arr(A_), *globs = qj_get(ck, "globs");
        if (!globs) {
          globs = qj_arr(A_);
          qj_push(globs, qj_str(A_, "*"));
        }
        qj_push(needles, qj_str(A_, iri));
        const char *qn = quadra_cfg_qname(CFG, A_, iri);
        if (qn) qj_push(needles, qj_str(A_, qn));
        n += qj_len(git_grep(x, root, globs, needles));
      }
    }
  }
  qj_push(o, qj_int(A_, n < cap ? n : cap));
  qj_push(o, qj_bool(A_, capped || n > cap));
  return o;
}

static qj *h_term_count(call *c) {
  quadra_ctx *x = c->x;
  const char *iri = term_iri(c), *tab = qp(c, "tab") ? qp(c, "tab") : "facts";
  static const char *tabs[] = {"facts", "links", "sources", "mappings", "history", "changesets", "consumers", "comments", 0};
  int ok = 0;
  for (int i = 0; tabs[i]; i++)
    if (!strcmp(tabs[i], tab)) ok = 1;
  if (!ok) quadra_raise(x, 400, "unknown tab");
  if ((x->vis_asof || qj_len(x->vis_hide)) && (!strcmp(tab, "changesets") || !strcmp(tab, "comments") || !strcmp(tab, "history") || !strcmp(tab, "consumers")))
    quadra_raise(x, 400, "the %s tab does not apply X-Quadra-Asof or X-Quadra-Hide", tab);
  qj *nc;
  if (!strcmp(tab, "consumers")) nc = consumers_count(x, iri, c->p);
  else {
    long long v = ver(c);
    qj *preds = !strcmp(tab, "sources") ? source_preds(x) : !strcmp(tab, "mappings") ? quadra_skos_match(x) : 0;
    nc = quadra_tab_count(x, iri, c->p, tab, v, preds);
  }
  qj *o = obj(x);
  qj_set(o, "tab", qj_str(A_, tab));
  qj_set(o, "n", qj_at(nc, 0));
  qj_set(o, "capped", qj_at(nc, 1));
  qj_set(o, "cap", qj_int(A_, QCAP(x)));
  return o;
}

#define THREAD_SQL \
  "with c as (select distinct x.id from (" \
  "  select q.o as id from quad_head q join term p on p.id = q.p join term o on o.id = q.o " \
  "   where q.s = $1 and q.g = any($2::bigint[]) and o.kind = 1 and p.lex ~* '[#/:](has_?)?comments?$' " \
  "  union all " \
  "  select z.s from (select q.s from quad_head q where q.o = $1 and q.p <> $3 and q.g = any($2::bigint[]) limit 5000) z " \
  "   where exists (select 1 from quad_head ty join term k on k.id = ty.o where ty.s = z.s and ty.p = $3 and k.lex ~* '[#/:][a-z_]*comment$')) x), " \
  "d as (select n.lex as iri, " \
  "  (select o.lex from quad_head q join term p on p.id = q.p join term o on o.id = q.o where q.s = c.id and o.kind = 3 and q.g = any($2::bigint[]) " \
  "     and (q.p = any($4::bigint[]) or p.lex ~* '[#/:](body|text|content|description|comment|value)$') order by length(o.lex) desc, o.lex limit 1) as body, " \
  "  (select array[o.kind::text, o.lex] from quad_head q join term p on p.id = q.p join term o on o.id = q.o where q.s = c.id and q.g = any($2::bigint[]) " \
  "     and o.kind in (1, 3) and p.lex ~* '[#/:](author|creator|created_?by|reporter|user)$' order by o.kind, o.lex limit 1) as author, " \
  "  (select o.lex from quad_head q join term p on p.id = q.p join term o on o.id = q.o where q.s = c.id and o.kind = 3 and q.g = any($2::bigint[]) " \
  "     and p.lex ~* '[#/:](created|created_?at|date_?created|date|timestamp|issued)$' order by o.lex limit 1) as created " \
  "  from c join term n on n.id = c.id) " \
  "select iri, body, author, created, count(*) over () as total from d order by created nulls last, iri limit $5 offset $6"

static qj *h_term_thread(call *c) {
  quadra_ctx *x = c->x;
  long long t = quadra_tid(x, term_iri(c)), size = qint(c, "size", 20), off = qint(c, "after", 0);
  if (size < 1) size = 1;
  if (size > 100) size = 100;
  if (off < 0) off = 0;
  qj *rows = t < 0 ? qj_arr(A_)
                   : Q(x, THREAD_SQL, quadra_i(x, t), quadra_pg_int_array(A_, quadra_readable_gids(x, c->p)), quadra_i(x, quadra_tid(x, Q_RDF_TYPE)),
                       quadra_pg_int_array(A_, quadra_tids_of(x, CFG->def_preds)), quadra_i(x, size), quadra_i(x, off));
  qj *iris = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) {
    qj *au = qj_get(r, "author");
    if (qj_len(au) == 2 && !strcmp(qj_s(qj_at(au, 0)), "1")) qj_push(iris, qj_at(au, 1));
  }
  qj *lab = quadra_labels(x, iris), *items = qj_arr(A_);
  long long total = 0;
  QJ_EACH(i, r, rows) {
    total = qj_gi(r, "total", 0);
    qj *it = obj(x), *au = qj_get(r, "author");
    int iri = qj_len(au) == 2 && !strcmp(qj_s(qj_at(au, 0)), "1");
    const char *av = qj_len(au) == 2 ? qj_s(qj_at(au, 1)) : 0;
    const char *al = iri ? (qj_gs(lab, av) ? qj_gs(lab, av) : quadra_local_name(A_, av)) : av;
    qj_set(it, "iri", qj_get(r, "iri"));
    qj_set(it, "body", qj_str(A_, qj_gs(r, "body") ? qj_gs(r, "body") : ""));
    qj_set(it, "author", al ? qj_str(A_, al) : qj_null(A_));
    qj_set(it, "author_iri", iri ? qj_str(A_, av) : qj_null(A_));
    qj_set(it, "created", qj_get(r, "created") ? qj_get(r, "created") : qj_null(A_));
    qj_push(items, it);
  }
  qj *o = obj(x);
  qj_set(o, "items", items);
  qj_set(o, "total", qj_int(A_, total));
  qj_set(o, "next", off + rows->n < total ? qj_strf(A_, "%lld", off + rows->n) : qj_null(A_));
  return o;
}

static qj *h_term_consumers(call *c) {
  quadra_ctx *x = c->x;
  const char *next;
  qj *items = consumers_page(x, term_iri(c), c->p, qp(c, "after"), &next);
  qj *o = obj(x);
  qj_set(o, "items", items);
  qj_set(o, "next", next ? qj_str(A_, next) : qj_null(A_));
  return o;
}

static qj *impact_of(quadra_ctx *x, const char *iri, const qj *p, const char *after) {
  long long t = quadra_tid(x, iri);
  const char *gids = quadra_pg_int_array(A_, quadra_readable_gids(x, p));
  qj *inc = quadra_count_cap(x, "select 1 from quad_head where o = $1 and g = any($2::bigint[])", 2, (const char *[]){quadra_i(x, t >= 0 ? t : -1), gids}, 0);
  qj *oc = Q(x, "with m as materialized (select id, status from cs where subjects @> array[$1]::text[]) "
                "select c.id, c.title, c.status from cs c join (select id from m where status in ('proposed', 'approved') order by id desc limit 50) z using (id) order by c.id desc", iri), *r;
  qj *ocl = qj_arr(A_);
  QJ_EACH(i, r, oc) {
    qj *o = obj(x);
    qj_set(o, "ref", qj_str(A_, quadra_cs_ref(x, qj_gi(r, "id", 0))));
    qj_set(o, "id", qj_get(r, "id"));
    qj_set(o, "title", qj_get(r, "title"));
    qj_set(o, "status", qj_get(r, "status"));
    qj_push(ocl, o);
  }
  const char *next;
  qj *cons = consumers_page(x, iri, p, after, &next);
  qj *o = obj(x);
  qj_set(o, "iri", qj_str(A_, iri));
  qj_set(o, "incoming", qj_at(inc, 0));
  qj_set(o, "incoming_capped", qj_at(inc, 1));
  qj_set(o, "open_changesets", ocl);
  qj_set(o, "consumers", cons);
  qj_set(o, "next", next ? qj_str(A_, next) : qj_null(A_));
  return o;
}

static qj *h_impact(call *c) {
  quadra_ctx *x = c->x;
  if (qp(c, "changeset") && *qp(c, "changeset")) {
    qj *cs = quadra_cs_row(x, atoll(quadra_replace(A_, qp(c, "changeset"), "CS-", "")));
    if (!cs) quadra_raise(x, 404, "not found");
    qj *out = obj(x), *cons = qj_arr(A_), *ocs = qj_arr(A_), *seen = qj_arr(A_), *s;
    long long inc = 0;
    int capped = 0, more = 0, n = 0;
    QJ_EACH(i, s, qj_get(cs, "subjects")) {
      if (!quadra_cfg_graph_key_for(CFG, A_, qj_s(s))) continue;
      if (n++ >= 20) break;
      qj *im = impact_of(x, qj_s(s), c->p, 0), *v;
      inc += qj_gi(im, "incoming", 0);
      capped = capped || qj_gb(im, "incoming_capped");
      more = more || qj_truthy(qj_get(im, "next"));
      QJ_EACH(k, v, qj_get(im, "consumers")) {
        const char *key = quadra_printf(A_, "%s\x1f%s\x1f%s", S(v, "kind"), S(v, "iri"), S(v, "name"));
        if (qj_has_str(seen, key)) continue;
        qj_push(seen, qj_str(A_, key));
        qj_push(cons, v);
      }
      QJ_EACH(k, v, qj_get(im, "open_changesets")) {
        if (qj_gi(v, "id", 0) == qj_gi(cs, "id", -1)) continue;
        int dup = 0;
        qj *y;
        QJ_EACH(j, y, ocs) if (qj_gi(y, "id", 0) == qj_gi(v, "id", 0)) dup = 1;
        if (!dup) qj_push(ocs, v);
      }
    }
    qj_set(out, "changeset", qj_str(A_, quadra_cs_ref(x, qj_gi(cs, "id", 0))));
    qj_set(out, "consumers", cons);
    qj_set(out, "open_changesets", ocs);
    qj_set(out, "incoming", qj_int(A_, inc));
    if (n) {
      qj_set(out, "incoming_capped", qj_bool(A_, capped));
      qj_set(out, "consumers_more", qj_bool(A_, more));
    }
    return out;
  }
  if (!qp(c, "iri")) quadra_raise(x, 400, "'iri'");
  return impact_of(x, qp(c, "iri"), c->p, qp(c, "after"));
}

static int cmp_qn(const void *a, const void *b) {
  const qj *x = *(qj *const *)a, *y = *(qj *const *)b;
  const char *p = qj_gs(x, "qname") ? qj_gs(x, "qname") : qj_gs(x, "iri"), *q = qj_gs(y, "qname") ? qj_gs(y, "qname") : qj_gs(y, "iri");
  return strcmp(p, q);
}

static qj *h_schema(call *c) {
  quadra_ctx *x = c->x;
  const char *mod = qp(c, "module");
  long long v = ver(c);
  const char *q = "SELECT ?c ?kind ?label WHERE { GRAPH ?g { ?c a ?kind . OPTIONAL { ?c <http://www.w3.org/2000/01/rdf-schema#label> ?label } } "
                  "FILTER(?kind IN (<http://www.w3.org/2002/07/owl#Class>, <http://www.w3.org/2000/01/rdf-schema#Class>, <http://www.w3.org/2002/07/owl#ObjectProperty>, "
                  "<http://www.w3.org/2002/07/owl#DatatypeProperty>, <http://www.w3.org/1999/02/22-rdf-syntax-ns#Property>)) }";
  qj *r = quadra_app_query(x, q, c->p, v, 20000, 0);
  qj *cl = qj_arr(A_), *pr = qj_arr(A_), *seen = qj_arr(A_), *row;
  QJ_EACH(i, row, qj_get(r, "rows")) {
    const char *cc = qj_s(qj_at(row, 0)), *kind = qj_s(qj_at(row, 1)), *label = qj_s(qj_at(row, 2));
    const char *iri = quadra_iri_of(A_, cc);
    if (!iri) continue;
    const char *g = quadra_cfg_graph_key_for(CFG, A_, iri);
    if (mod && *mod && strcmp(S(quadra_cfg_graph(CFG, g ? g : ""), "module"), mod)) continue;
    if (qj_has_str(seen, iri)) continue;
    qj_push(seen, qj_str(A_, iri));
    qj *e = obj(x);
    qj_set(e, "iri", qj_str(A_, iri));
    const char *qn = quadra_cfg_qname(CFG, A_, iri);
    qj_set(e, "qname", qn ? qj_str(A_, qn) : qj_null(A_));
    qj_set(e, "label", qj_str(A_, label ? quadra_term_value(A_, label) : quadra_local_name(A_, iri)));
    qj_push(quadra_ends(kind, "Class>") ? cl : pr, e);
  }
  qj_sort(cl, cmp_qn);
  qj_sort(pr, cmp_qn);
  qj *o = obj(x);
  qj_set(o, "classes", cl);
  qj_set(o, "properties", pr);
  return o;
}

static qj *h_ui_query(call *c) {
  quadra_ctx *x = c->x;
  qj *b = body(c);
  const char *text = qj_gs(b, "query") ? qj_gs(b, "query") : "";
  long long page = qj_gi(b, "page", 1), size = qj_gi(b, "size", 100);
  if (page < 1) page = 1;
  if (size > 1000) size = 1000;
  if (size < 1) size = 1;
  long long v = ver_of(c, qj_get(b, "version"));
  qj *r;
  if (qj_truthy(qj_get(b, "changeset"))) {
    qj *cv = qj_get(b, "changeset");
    const char *s = qj_s(cv) ? qj_s(cv) : quadra_i(x, qj_i(cv));
    qj *cs = quadra_cs_row(x, atoll(quadra_replace(A_, s, "CS-", "")));
    if (!cs) quadra_raise(x, 404, "not found");
    qj *checks = qj_arr(A_);
    qj_push(checks, qj_str(A_, text));
    qj *res = quadra_stage(x, S(cs, "update_text"), checks, 0, 0, 0, 0, 0, 0);
    r = qj_at(qj_get(res, "checks"), 0);
    if (qj_gs(r, "error")) quadra_raise(x, 400, "%s", qj_gs(r, "error"));
    qj_set(r, "ms", qj_int(A_, 0));
  } else {
    const char *run = qj_gs(b, "run");
    r = quadra_app_query_page(x, text, c->p, v, run && *run ? quadra_printf(A_, "%s:%s", S(c->p, "id"), run) : 0, page, size);
  }
  int pre = qj_get(r, "total") != 0;
  qj *o = obj(x);
  qj_set(o, "form", qj_get(r, "form"));
  qj_set(o, "ms", qj_get(r, "ms") ? qj_get(r, "ms") : qj_null(A_));
  qj_set(o, "cost", qj_get(r, "cost") ? qj_get(r, "cost") : qj_null(A_));
  qj_set(o, "truncated", qj_bool(A_, qj_gb(r, "truncated")));
  const char *form = S(r, "form");
  if (!strcmp(form, "ask")) qj_set(o, "boolean", qj_get(r, "boolean"));
  else {
    int sel = !strcmp(form, "select");
    qj *rows = qj_get(r, sel ? "rows" : "triples");
    qj_set(o, "vars", sel ? qj_get(r, "vars") : qj_get(qj_parse(A_, "{\"v\":[\"subject\",\"predicate\",\"object\"]}", 41, &x->err), "v"));
    qj_set(o, "total", pre ? qj_get(r, "total") : qj_int(A_, qj_len(rows)));
    qj *sl = pre ? rows : qj_slice(A_, rows, (int)((page - 1) * size), (int)(page * size)), *row, *iris = qj_arr(A_), *cell;
    if (sel) QJ_EACH(i, row, sl) QJ_EACH(k, cell, row) if (qj_s(cell) && qj_s(cell)[0] == '<') qj_push(iris, qj_str(A_, quadra_iri_of(A_, qj_s(cell))));
    qj *lab = sel ? quadra_labels(x, iris) : 0, *out = qj_arr(A_);
    QJ_EACH(i, row, sl) {
      qj *vr = qj_arr(A_);
      QJ_EACH(k, cell, row) qj_push(vr, qj_s(cell) ? quadra_term_view(x, qj_s(cell), lab) : qj_null(A_));
      qj_push(out, vr);
    }
    qj_set(o, "rows", out);
  }
  qj_set(o, "page", qj_int(A_, page));
  qj_set(o, "size", qj_int(A_, size));
  return o;
}

static qj *h_cnt_catalog(call *c) {
  qj *b = body(c);
  quadra_cnt_opts o = {.ns = qj_gs(b, "ns"), .q = qj_gs(b, "q"), .section = qj_gs(b, "section"), .unused = qj_gb(b, "unused"), .off = qj_gi(b, "off", 0), .size = qj_gi(b, "size", 5)};
  return quadra_counts_catalog(c->x, &o, c->p, ver_of(c, qj_get(b, "version")));
}

static qj *h_ui_query_cancel(call *c) {
  quadra_ctx *x = c->x;
  qj *b = body(c);
  int hit = quadra_cancel_run(x->app, quadra_printf(A_, "%s:%s", S(c->p, "id"), S(b, "run")));
  qj *o = obj(x);
  qj_set(o, "cancelled", qj_bool(A_, 1));
  qj_set(o, "was_running", qj_bool(A_, hit));
  return o;
}

static qj *h_explain(call *c) {
  quadra_ctx *x = c->x;
  qj *b = body(c);
  if (!qj_truthy(qj_get(b, "query"))) quadra_raise(x, 400, "query required");
  return quadra_app_explain(x, qj_gs(b, "query"), c->p, ver_of(c, qj_get(b, "version")), qj_gb(b, "analyze"));
}

static qj *h_typed(call *c) {
  quadra_ctx *x = c->x;
  qj *b = body(c);
  const char *kind = S(b, "kind");
  long long v = ver_of(c, qj_get(b, "version"));
  if (!strcmp(kind, "term")) {
    qj *t = quadra_term(x, S(b, "iri"), c->p, v, 50);
    return t ? t : qj_null(A_);
  }
  if (!strcmp(kind, "links")) {
    qj *preds = 0;
    if (qj_truthy(qj_get(b, "predicate"))) {
      preds = qj_arr(A_);
      qj_push(preds, qj_get(b, "predicate"));
    }
    return quadra_facts(x, S(b, "iri"), c->p, v, qj_gs(b, "direction") ? qj_gs(b, "direction") : "out", preds, qj_gs(b, "after"), clamp(qj_gi(b, "size", 100), 1, 500), 0);
  }
  if (!strcmp(kind, "instances")) {
    const char *cls = S(b, "class");
    qj *r = quadra_app_query(x, quadra_printf(A_, "SELECT DISTINCT ?i WHERE { GRAPH ?g { ?i a <%s> } }", cls), c->p, v, 0, 0);
    qj *items = qj_arr(A_), *row;
    QJ_EACH(i, row, qj_get(r, "rows")) if (!qj_has_str(items, qj_s(qj_at(row, 0)))) qj_push(items, qj_at(row, 0));
    jmp_buf jb, *old = x->jb;
    x->jb = &jb;
    if (!setjmp(jb)) {
      qj *r2 = quadra_app_query(x, quadra_printf(A_, "SELECT DISTINCT ?i WHERE { GRAPH ?g { ?i a ?c } GRAPH ?h { ?c <" Q_RDFS "subClassOf>* <%s> } }", cls), c->p, v, 0, 0);
      QJ_EACH(i, row, qj_get(r2, "rows")) if (!qj_has_str(items, qj_s(qj_at(row, 0)))) qj_push(items, qj_at(row, 0));
    }
    x->jb = old;
    qj *out = qj_arr(A_), *it;
    QJ_EACH(i, it, items) if (qj_s(it)) qj_push(out, qj_str(A_, quadra_iri_of(A_, qj_s(it))));
    qj_sort(out, qj_cmp_str);
    qj *o = obj(x);
    qj_set(o, "items", out);
    return o;
  }
  if (!strcmp(kind, "closure")) {
    const char *pred = S(b, "predicate"), *iri = S(b, "iri");
    const char *q = !qj_gs(b, "direction") || !strcmp(qj_gs(b, "direction"), "out") ? quadra_printf(A_, "SELECT DISTINCT ?x WHERE { <%s> <%s>+ ?x }", iri, pred)
                                                                                    : quadra_printf(A_, "SELECT DISTINCT ?x WHERE { ?x <%s>+ <%s> }", pred, iri);
    qj *r = quadra_app_query(x, q, c->p, v, 0, 0), *row, *out = qj_arr(A_);
    QJ_EACH(i, row, qj_get(r, "rows")) if (qj_s(qj_at(row, 0))) qj_push(out, qj_str(A_, quadra_iri_of(A_, qj_s(qj_at(row, 0)))));
    qj_sort(out, qj_cmp_str);
    qj *o = obj(x);
    qj_set(o, "items", out);
    return o;
  }
  if (!strcmp(kind, "select")) {
    quadra_buf q = {0};
    quadra_buf_put(&q, "SELECT * WHERE { ");
    qj *p, *f;
    QJ_EACH(i, p, qj_get(b, "patterns")) quadra_buf_printf(&q, "%s%s", i ? " . " : "", qj_s(p));
    quadra_buf_put(&q, " ");
    QJ_EACH(i, f, qj_get(b, "filters")) quadra_buf_printf(&q, " FILTER(%s)", qj_s(f));
    quadra_buf_put(&q, " }");
    return quadra_sparql_json(x, quadra_app_query(x, quadra_buf_take(&q, A_), c->p, v, 0, 0));
  }
  quadra_raise(x, 400, "kind must be term, links, instances, closure or select");
}

static const char *cs_filters(call *c, const char *state, quadra_params *pr) {
  quadra_ctx *x = c->x;
  quadra_buf w = {0};
  quadra_buf_put(&w, "true");
  const char *st = state ? state : qp(c, "state") ? qp(c, "state") : "";
  if (!strcmp(st, "needs_me")) quadra_buf_printf(&w, " and %s", needs_me(x, c->p, pr));
  else if (!strcmp(st, "failing"))
    quadra_buf_put(&w, " and status in ('proposed', 'approved') and (not checks_ok or exists (select 1 from cs_check k where k.cs = cs.id and k.state = 'failure'))");
  else if (!strcmp(st, "proposed") || !strcmp(st, "approved") || !strcmp(st, "applied") || !strcmp(st, "rejected") || !strcmp(st, "withdrawn"))
    quadra_buf_printf(&w, " and status = %s", quadra_param(pr, st));
  else if (!strcmp(st, "auto")) quadra_buf_put(&w, " and status = 'applied' and standing_rule is not null");
  else if (!strcmp(st, "open")) quadra_buf_put(&w, " and status in ('proposed', 'approved')");
  if (qp(c, "author") && *qp(c, "author")) quadra_buf_printf(&w, " and author = %s", quadra_param(pr, qp(c, "author")));
  if (qp(c, "action") && *qp(c, "action")) quadra_buf_printf(&w, " and action = %s", quadra_param(pr, qp(c, "action")));
  if (qp(c, "kind") && *qp(c, "kind")) quadra_buf_printf(&w, " and author_kind = %s", quadra_param(pr, qp(c, "kind")));
  if (qp(c, "origin") && *qp(c, "origin")) quadra_buf_printf(&w, " and origin->>'app' = %s", quadra_param(pr, qp(c, "origin")));
  if (qp(c, "prefix") && *qp(c, "prefix")) {
    const char *pf = qp(c, "prefix"), *ns = 0;
    qj *n;
    QJ_EACH(i, n, CFG->namespaces) if (!ns && !strcmp(S(n, "prefix"), pf)) ns = S(n, "iri");
    quadra_buf_printf(&w, " and exists (select 1 from unnest(subjects) s where s like %s)", quadra_param(pr, quadra_printf(A_, "%s%%", ns ? ns : pf)));
  }
  if (qp(c, "graph") && *qp(c, "graph")) quadra_buf_printf(&w, " and %s = any(graphs)", quadra_param(pr, qp(c, "graph")));
  if (qp(c, "rule") && *qp(c, "rule")) quadra_buf_printf(&w, " and %s = any(rules)", quadra_param(pr, qp(c, "rule")));
  if (qp(c, "workspace") && *qp(c, "workspace")) quadra_buf_printf(&w, " and workspace = %s::bigint", quadra_param(pr, quadra_i(x, qint(c, "workspace", 0))));
  if (qp(c, "q") && *qp(c, "q")) {
    const char *l = quadra_param(pr, quadra_printf(A_, "%%%s%%", qp(c, "q")));
    quadra_buf_printf(&w, " and (title ilike %s or ('CS-' || id) ilike %s)", l, l);
  }
  return quadra_buf_take(&w, A_);
}

static qj *h_cs_list(call *c) {
  quadra_ctx *x = c->x;
  quadra_params pr = {.a = A_};
  const char *w = cs_filters(c, 0, &pr);
  long long page = qint(c, "page", 1), size = qint(c, "size", 25);
  if (page < 1) page = 1;
  if (size > 100) size = 100;
  if (size < 1) size = 1;
  const char *st = qp(c, "state") ? qp(c, "state") : "";
  const char *age = qp(c, "age") ? qp(c, "age") : "oldest";
  int oldest = !strcmp(age, "oldest") && (!strcmp(st, "needs_me") || !strcmp(st, "proposed") || !strcmp(st, "approved") || !strcmp(st, "failing") || !strcmp(st, "open"));
  long long total = qj_gi(qj_at(quadra_qp(x, quadra_printf(A_, "select count(*) as n from cs where %s", w), &pr), 0), "n", 0);
  const char *lim = quadra_param(&pr, quadra_i(x, size)), *off = quadra_param(&pr, quadra_i(x, (page - 1) * size));
  qj *rows = quadra_qp(x, quadra_printf(A_, "select id from cs where %s order by %s limit %s offset %s", w, oldest ? "created asc, id asc" : "id desc", lim, off), &pr), *r;
  qj *items = qj_arr(A_);
  QJ_EACH(i, r, rows) qj_push(items, quadra_cs_view(x, qj_gi(r, "id", 0), c->p, 0));
  qj *o = obj(x);
  qj_set(o, "total", qj_int(A_, total));
  qj_set(o, "page", qj_int(A_, page));
  qj_set(o, "size", qj_int(A_, size));
  qj_set(o, "items", items);
  return o;
}

static qj *h_cs_counts(call *c) {
  quadra_ctx *x = c->x;
  static const char *states[] = {"needs_me", "proposed", "failing", "approved", "applied", "auto", "rejected", "withdrawn", 0};
  qj *out = obj(x);
  for (int i = 0; states[i]; i++) {
    quadra_params pr = {.a = A_};
    const char *w = cs_filters(c, states[i], &pr);
    qj_set(out, states[i], qj_get(qj_at(quadra_qp(x, quadra_printf(A_, "select count(*) as n from cs where %s", w), &pr), 0), "n"));
  }
  qj *o = obj(x), *r, *l;
  qj_set(o, "states", out);
  l = qj_arr(A_);
  QJ_EACH(i, r, Q0(x, "select author, count(*) as n from cs group by author order by n desc")) {
    qj *e = obj(x);
    qj_set(e, "id", qj_get(r, "author"));
    qj_set(e, "name", qj_str(A_, quadra_cfg_person_name(CFG, S(r, "author"))));
    qj_set(e, "n", qj_get(r, "n"));
    qj_push(l, e);
  }
  qj_set(o, "authors", l);
  l = qj_arr(A_);
  QJ_EACH(i, r, Q0(x, "select action, count(*) as n from cs group by action order by n desc")) {
    qj *e = obj(x);
    qj_set(e, "action", qj_get(r, "action"));
    qj_set(e, "label", qj_str(A_, quadra_action_label(x, S(r, "action"))));
    qj_set(e, "n", qj_get(r, "n"));
    qj_push(l, e);
  }
  qj_set(o, "actions", l);
  l = qj_arr(A_);
  QJ_EACH(i, r, Q0(x, "select origin->>'app' as o, count(*) as n from cs where origin is not null group by 1 order by n desc")) {
    qj *e = obj(x);
    qj_set(e, "app", qj_get(r, "o"));
    qj_set(e, "n", qj_get(r, "n"));
    qj_push(l, e);
  }
  qj_set(o, "origins", l);
  qj *names = obj(x);
  QJ_EACH(i, r, Q0(x, "select id, name from approval_rule")) qj_set(names, quadra_rref(x, qj_gi(r, "id", 0)), qj_get(r, "name"));
  l = qj_arr(A_);
  QJ_EACH(i, r, Q0(x, "select r, count(*) as n from cs, unnest(rules) r group by r order by r")) {
    qj *e = obj(x);
    qj_set(e, "ref", qj_get(r, "r"));
    qj_set(e, "name", qj_get(names, S(r, "r")) ? qj_get(names, S(r, "r")) : qj_get(r, "r"));
    qj_set(e, "n", qj_get(r, "n"));
    qj_push(l, e);
  }
  qj_set(o, "rules", l);
  return o;
}

static long long cid(call *c) { return atoll(quadra_replace(&c->x->a, c->id, "CS-", "")); }

static qj *h_cs_get(call *c) {
  quadra_ctx *x = c->x;
  qj *v = quadra_cs_view(x, cid(c), c->p, 1);
  if (!v) quadra_raise(x, 404, "not found");
  qj_set(v, "watching", qj_bool(A_, Q1(x, "select 1 as x from watch where target = $1 and person = $2", quadra_printf(A_, "cs:%lld", qj_gi(v, "id", 0)), S(c->p, "id")) != 0));
  return v;
}

static qj *h_cs_propose(call *c) {
  quadra_ctx *x = c->x;
  qj *b = body(c);
  qj *meta = obj(x);
  qj_set(meta, "model", qj_get(c->p, "_model") && qj_truthy(qj_get(c->p, "_model")) ? qj_get(c->p, "_model") : qj_get(b, "model"));
  qj_set(meta, "prompt_hash", qj_get(c->p, "_prompt_hash") && qj_truthy(qj_get(c->p, "_prompt_hash")) ? qj_get(c->p, "_prompt_hash") : qj_get(b, "prompt_hash"));
  const char *action = qj_gs(b, "action");
  qj *params = qj_is(qj_get(b, "params"), QJ_OBJ) ? qj_get(b, "params") : obj(x);
  if ((action && !strcmp(action, "edits")) || qj_truthy(qj_get(b, "edits"))) {
    action = "edits";
    qj *p2 = obj(x);
    qj_set(p2, "edits", qj_truthy(qj_get(b, "edits")) ? qj_get(b, "edits") : qj_get(params, "edits"));
    qj_set(p2, "title", qj_get(b, "title") ? qj_get(b, "title") : qj_null(A_));
    params = p2;
  }
  c->status = 201;
  return quadra_cs_propose(x, action, params, c->p, qj_gs(b, "title"), qj_gs(b, "note") ? qj_gs(b, "note") : "", qj_get(b, "origin"), qj_get(b, "workspace"), meta);
}

static qj *h_validate(call *c) {
  quadra_ctx *x = c->x;
  qj *b = body(c);
  quadra_built bt = quadra_cs_build(x, qj_gs(b, "action"), qj_is(qj_get(b, "params"), QJ_OBJ) ? qj_get(b, "params") : obj(x), c->p);
  quadra_eval ev = quadra_cs_evaluate(x, bt.text, c->p, bt.cls);
  qj *d = quadra_cs_requirements(x, ev.graphs, ev.cls, c->p, qj_get(ev.res, "edits"), qj_get(b, "origin"));
  qj *o = obj(x), *e, *eds = qj_arr(A_);
  qj_set(o, "title", qj_str(A_, bt.title));
  qj_set(o, "class", qj_str(A_, ev.cls));
  qj_set(o, "graphs", ev.graphs);
  qj_set(o, "adds", qj_get(ev.res, "adds"));
  qj_set(o, "retires", qj_get(ev.res, "retires"));
  qj_set(o, "checks", ev.checks);
  qj_set(o, "required", qj_get(d, "required"));
  qj_set(o, "auto_rule", qj_get(d, "auto"));
  qj_set(o, "external_checks", qj_get(d, "external"));
  QJ_EACH(i, e, qj_get(ev.res, "edits")) {
    if (i >= 500) break;
    qj *v = obj(x);
    qj_set(v, "op", qj_at(e, 0));
    qj_set(v, "s", qj_str(A_, quadra_cfg_short(CFG, A_, qj_s(qj_at(e, 2)))));
    qj_set(v, "p", qj_str(A_, quadra_cfg_short(CFG, A_, qj_s(qj_at(e, 3)))));
    qj_set(v, "o", qj_str(A_, quadra_cfg_short(CFG, A_, qj_s(qj_at(e, 4)))));
    qj_push(eds, v);
  }
  qj_set(o, "edits", eds);
  return o;
}

static qj *h_cs_action(call *c) {
  quadra_ctx *x = c->x;
  long long i = cid(c);
  qj *b = body(c);
  const char *act = c->act;
  if (!strcmp(act, "approve") || !strcmp(act, "reject")) {
    qj *v = quadra_cs_decide(x, i, c->p, act, S(b, "note"));
    c->audit_rule = qj_gs(v, "decided_via");
    qj_del(v, "decided_via");
    return v;
  }
  if (!strcmp(act, "amend")) return quadra_cs_amend(x, i, c->p, qj_get(b, "params"), qj_gs(b, "title"), qj_gs(b, "note"));
  if (!strcmp(act, "withdraw")) return quadra_cs_withdraw(x, i, c->p);
  if (!strcmp(act, "return")) return quadra_cs_return(x, i, c->p, S(b, "note"));
  if (!strcmp(act, "comment")) {
    if (!qj_gs(b, "body")) quadra_raise(x, 400, "'body'");
    quadra_cs_comment(x, quadra_printf(A_, "cs:%lld", i), c->p, qj_gs(b, "body"), 0);
    return quadra_cs_view(x, i, c->p, 1);
  }
  if (!strcmp(act, "checks")) {
    if (!qj_gs(b, "name") || !qj_gs(b, "state")) quadra_raise(x, 400, "'name'");
    return quadra_cs_post_check(x, i, c->p, qj_gs(b, "name"), qj_gs(b, "state"), S(b, "summary"), S(b, "details_url"));
  }
  if (!strcmp(act, "derived")) {
    c->status = 201;
    return quadra_cs_attach(x, i, c->p, qj_gs(b, "action"), qj_is(qj_get(b, "params"), QJ_OBJ) ? qj_get(b, "params") : obj(x), qj_gs(b, "title"), S(b, "note"));
  }
  if (!strcmp(act, "revert")) {
    qj *p = obj(x);
    qj_set(p, "changeset", qj_int(A_, i));
    c->status = 201;
    return quadra_cs_propose(x, "revert", p, c->p, 0, "", 0, 0, 0);
  }
  quadra_raise(x, 404, "unknown action");
}

static qj *h_upload(call *c) {
  quadra_ctx *x = c->x;
  quadra_err e = {0};
  if (quadra_req_body(c->r, A_, &e)) quadra_raise(x, e.status, "%s", e.msg);
  if (!c->r->body_len) quadra_raise(x, 400, "empty body");
  qj *o = obj(x);
  qj_set(o, "artifact", qj_str(A_, quadra_put_artifact(x, c->r->body, c->r->body_len)));
  qj_set(o, "bytes", qj_int(A_, (long long)c->r->body_len));
  c->status = 201;
  return o;
}

static qj *h_load(call *c) {
  quadra_ctx *x = c->x;
  const char *syn = qp(c, "syntax");
  if (!syn || !*syn) {
    const char *ct = quadra_req_header(c->r, "content-type");
    char t[128] = "";
    if (ct) {
      snprintf(t, sizeof t, "%s", ct);
      char *sc = strchr(t, ';');
      if (sc) *sc = 0;
    }
    char *tt = quadra_trim(A_, t);
    syn = !strcmp(tt, "text/turtle") ? "ttl" : !strcmp(tt, "application/n-triples") ? "nt" : !strcmp(tt, "application/n-quads") ? "nq" : !strcmp(tt, "application/trig") ? "trig" : "ttl";
  }
  const char *path, *h;
  if (qp(c, "artifact") && *qp(c, "artifact")) {
    h = qp(c, "artifact");
    path = quadra_artifact_path(x, h);
  } else {
    const char *tmp = quadra_printf(A_, "%s/.load-%d-%lld", x->app->adir, (int)getpid(), (long long)(quadra_now_ms() * 1000));
    FILE *f = fopen(tmp, "wb");
    if (!f) quadra_raise(x, 500, "cannot write %s", tmp);
    quadra_sha256 s;
    quadra_sha256_init(&s);
    char buf[65536];
    long k, n = 0;
    while ((k = quadra_req_read(c->r, buf, sizeof buf)) > 0) {
      quadra_sha256_add(&s, buf, (size_t)k);
      fwrite(buf, 1, (size_t)k, f);
      n += k;
    }
    fclose(f);
    if (k < 0 || !n) {
      unlink(tmp);
      quadra_raise(x, 400, k < 0 ? "request body cut short" : "empty body");
    }
    unsigned char d[32];
    char hex[65];
    quadra_sha256_end(&s, d);
    quadra_hex(d, 32, hex);
    h = quadra_strdup(A_, hex);
    path = quadra_printf(A_, "%s/%s", x->app->adir, hex);
    if (rename(tmp, path)) {
      unlink(tmp);
      quadra_raise(x, 500, "cannot store %s", path);
    }
  }
  qj *paths = qj_arr(A_), *params = obj(x);
  qj_push(paths, qj_str(A_, path));
  qj_set(params, "artifact", qj_str(A_, h));
  const char *fn = qp(c, "filename") ? qp(c, "filename") : "";
  const char *sl = strrchr(fn, '/');
  qj_set(params, "filename", qj_str(A_, sl ? sl + 1 : fn));
  const char *rp = qp(c, "replace");
  c->status = 201;
  return quadra_bulk_load(x, paths, c->p, qp(c, "graph"), rp && (!strcmp(rp, "1") || !strcmp(rp, "true")), syn, qp(c, "title"), params);
}

static long body_next(void *ctx, char *buf, size_t n) { return quadra_req_read(((call *)ctx)->r, buf, n); }

static qj *h_vectors(call *c) {
  quadra_ctx *x = c->x;
  if (!quadra_vectors_on(x->app)) quadra_raise(x, 404, "embeddings are off in the config");
  const char *model = qp(c, "model") && *qp(c, "model") ? qp(c, "model") : quadra_vectors_model(x->app);
  if (!strcmp(c->r->method, "GET")) {
    qj *o = obj(x);
    if (!qp(c, "model") || !*qp(c, "model")) {
      qj_set(o, "default", qj_str(A_, quadra_vectors_model(x->app)));
      qj_set(o, "dim", qj_int(A_, quadra_vectors_dim(x->app)));
      qj_set(o, "models", quadra_vectors_models(x));
      return o;
    }
    long long size = clamp(qint(c, "size", 1000), 1, 10000);
    qj *items = quadra_vectors_hashes(x, model, qp(c, "after"), size);
    qj_set(o, "model", qj_str(A_, model));
    qj_set(o, "items", items);
    qj_set(o, "next", qj_len(items) == size ? qj_get(items->v[items->n - 1], "node") : qj_null(A_));
    return o;
  }
  if (!(quadra_cfg_board(CFG, c->p) || quadra_cfg_can(CFG, c->p, "vectors"))) quadra_raise(x, 403, "loading vectors needs the ontology board or the vectors permission");
  if (!strcmp(c->r->method, "DELETE")) {
    qj *b = body(c), *o = obj(x);
    qj_set(o, "model", qj_str(A_, model));
    qj_set(o, "deleted", qj_int(A_, quadra_vectors_drop(x, model, qj_get(b, "nodes"))));
    return o;
  }
  int ch = qp(c, "chunks") && strcmp(qp(c, "chunks"), "0") && strcmp(qp(c, "chunks"), "false");
  qj *res = (ch ? quadra_chunks_load_lines : quadra_vectors_load_lines)(x, model, S(c->p, "id"), qp(c, "source") ? qp(c, "source") : "api", body_next, c);
  c->status = qj_gi(res, "rejected", 0) ? 207 : 201;
  return res;
}

static qj *h_engines(call *c) {
  quadra_ctx *x = c->x;
  if (!quadra_cfg_board(CFG, c->p)) quadra_raise(x, 403, "board only");
  qj *o = obj(x);
  const char *sql = "select current_user as user, current_setting('transaction_read_only') = 'on' as read_only, coalesce(current_setting('sp.ro', true), '') = 'on' as ro";
  quadra_err e = {0};
  qj *w = quadra_exec(A_, quadra_wr(x)->pg, sql, 0, 0, &e), *r = quadra_exec(A_, quadra_ro(x)->pg, sql, 0, 0, &e);
  if (!w || !r) quadra_raise(x, 500, "%s", e.msg);
  qj *wo = obj(x), *ro = obj(x);
  qj_set(wo, "user", qj_path(w, "0.user") ? qj_get(qj_at(w, 0), "user") : qj_null(A_));
  qj_set(wo, "user", qj_get(qj_at(w, 0), "user"));
  qj_set(wo, "read_only", qj_get(qj_at(w, 0), "read_only"));
  qj_set(wo, "engine_read_only", qj_bool(A_, 0));
  qj_set(ro, "user", qj_get(qj_at(r, 0), "user"));
  qj_set(ro, "read_only", qj_get(qj_at(r, 0), "read_only"));
  qj_set(ro, "engine_read_only", qj_bool(A_, 1));
  qj_set(o, "writer", wo);
  qj_set(o, "reader", ro);
  qj *st = obj(x);
  qj_set(st, "user", qj_get(qj_at(r, 0), "user"));
  qj_set(st, "read_only", qj_get(qj_at(r, 0), "read_only"));
  qj_set(st, "ro", qj_get(qj_at(r, 0), "ro"));
  qj_set(o, "stream", st);
  qj_set(o, "role", qj_sorn(A_, x->app->reader_role));
  qj_set(o, "workers", qj_int(A_, x->app->workers));
  return o;
}

static void send_file_resp(call *c, const char *path, const char *ctype, const char *headers) {
  quadra_ctx *x = c->x;
  FILE *f = fopen(path, "rb");
  if (!f) quadra_raise(x, 404, "artifact not found");
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  quadra_resp_start(c->r, 200, ctype, headers, n);
  char buf[65536];
  size_t k;
  while ((k = fread(buf, 1, sizeof buf, f)) > 0)
    if (quadra_resp_write(c->r, buf, k)) break;
  fclose(f);
}

static const char *mime_of(const char *name) {
  const char *d = strrchr(name, '.');
  if (!d) return 0;
  static const char *m[][2] = {{".html", "text/html; charset=utf-8"},
                               {".js", "text/javascript; charset=utf-8"},
                               {".css", "text/css; charset=utf-8"},
                               {".json", "application/json"},
                               {".pdf", "application/pdf"},
                               {".ttl", "text/turtle"},
                               {".txt", "text/plain; charset=utf-8"},
                               {".png", "image/png"},
                               {".svg", "image/svg+xml"},
                               {".ico", "image/x-icon"},
                               {".woff2", "font/woff2"},
                               {".csv", "text/csv"},
                               {".zip", "application/zip"},
                               {".yaml", "application/yaml"},
                               {".c", "text/x-c"},
                               {".h", "text/x-c"},
                               {0, 0}};
  for (int i = 0; m[i][0]; i++)
    if (!strcasecmp(d, m[i][0])) return m[i][1];
  return 0;
}

static qj *h_artifact(call *c) {
  quadra_ctx *x = c->x;
  const char *path = quadra_artifact_path(x, c->sha);
  const char *name = qp(c, "name");
  if (name && *name) {
    const char *sl = strrchr(name, '/');
    name = quadra_replace(A_, sl ? sl + 1 : name, "\"", "");
  }
  if (name && *name) {
    const char *mt = mime_of(name);
    send_file_resp(c, path, mt ? mt : "application/octet-stream",
                   quadra_printf(A_, "Content-Disposition: attachment; filename=\"%s\"\r\nX-Content-Type-Options: nosniff\r\n", name));
    return 0;
  }
  FILE *f = fopen(path, "rb");
  unsigned char head[65536];
  size_t n = f ? fread(head, 1, sizeof head, f) : 0;
  if (f) fclose(f);
  const char *mt;
  if (n >= 5 && !memcmp(head, "%PDF-", 5)) mt = "application/pdf";
  else {
    int text = !memchr(head, 0, n);
    size_t i = 0;
    while (text && i < n) {
      unsigned char ch = head[i];
      int len = ch < 0x80 ? 1 : (ch >> 5) == 6 ? 2 : (ch >> 4) == 14 ? 3 : (ch >> 3) == 30 ? 4 : 0;
      if (!len) {
        text = 0;
        break;
      }
      if (i + (size_t)len > n) {
        text = n - i < 4;
        break;
      }
      for (int k = 1; k < len; k++)
        if ((head[i + (size_t)k] & 0xC0) != 0x80) text = 0;
      i += (size_t)len;
    }
    mt = text ? "text/plain; charset=utf-8" : "application/octet-stream";
  }
  send_file_resp(c, path, mt, "X-Content-Type-Options: nosniff\r\nContent-Disposition: inline\r\n");
  return 0;
}

static qj *h_versions(call *c) {
  long long page = qint(c, "page", 1), size = clamp(qint(c, "size", 50), 1, 200);
  const char *rel = qp(c, "releases"), *br = qp(c, "breaking");
  return quadra_versions(c->x, page < 1 ? 1 : page, size, rel && !strcmp(rel, "1"), qp(c, "prefix"), br && !strcmp(br, "1"));
}

static qj *h_head(call *c) {
  quadra_ctx *x = c->x;
  const char *after = qp(c, "wait_after");
  double timeout = qp(c, "timeout") ? atof(qp(c, "timeout")) : 10;
  if (timeout > 30) timeout = 30;
  long long h = quadra_head(x);
  if (after && *after && h <= atoll(after)) {
    double end = quadra_now_ms() + timeout * 1000;
    long long seq = -1;
    while (h <= atoll(after) && quadra_now_ms() < end) {
      quadra_wait_seq(x->app, &seq, 1, end - quadra_now_ms(), 0);
      h = quadra_head(x);
    }
  }
  qj *rels = qj_arr(A_), *r;
  QJ_EACH(i, r, Q(x, "select name from release where version = $1", quadra_i(x, h))) qj_push(rels, qj_get(r, "name"));
  qj *o = obj(x);
  qj_set(o, "version", qj_int(A_, h));
  qj_set(o, "releases", rels);
  qj_set(o, "ready", qj_bool(A_, !after || !*after || h > atoll(after)));
  return o;
}

static long long pint(call *c, const char *name, long long def, int has_def, long long lo, long long hi, int has_hi) {
  quadra_ctx *x = c->x;
  const char *v = qp(c, name);
  qj *ex = obj(x);
  qj_set(ex, "param", qj_str(A_, name));
  if (!v || !*v) {
    if (!has_def) quadra_raise_extra(x, 400, ex, "%s is required", name);
    return def;
  }
  char *e;
  long long n = strtoll(v, &e, 10);
  if (*e || e == v) quadra_raise_extra(x, 400, ex, "%s must be an integer", name);
  if (n < lo || (has_hi && n > hi)) {
    if (has_hi) quadra_raise_extra(x, 400, ex, "%s must be between %lld and %lld", name, lo, hi);
    quadra_raise_extra(x, 400, ex, "%s must be at least %lld", name, lo);
  }
  return n;
}

static qj *h_diff(call *c) {
  quadra_ctx *x = c->x;
  long long h = quadra_head(x);
  long long a = pint(c, "from", 0, 0, 0, h, 1), b = pint(c, "to", 0, 0, 0, h, 1);
  long long size = pint(c, "size", 200, 1, 1, 1000, 1);
  const char *after = qp(c, "after");
  if (after && *after) {
    int parts = 1, ok = 1;
    for (const char *p = after; *p; p++) {
      if (*p == '.') parts++;
      else if (!isdigit((unsigned char)*p)) ok = 0;
    }
    if (strstr(after, "..") || after[0] == '.' || after[strlen(after) - 1] == '.') ok = 0;
    if (parts != 4 || !ok) {
      qj *ex = obj(x);
      qj_set(ex, "param", qj_str(A_, "after"));
      quadra_raise_extra(x, 400, ex, "after must be a next key from a previous page");
    }
  } else after = 0;
  return quadra_diff(x, a, b, c->p, after, size);
}

static qj *h_diff_count(call *c) {
  quadra_ctx *x = c->x;
  long long h = quadra_head(x);
  long long a = pint(c, "from", 0, 0, 0, h, 1), b = pint(c, "to", 0, 0, 0, h, 1);
  return quadra_diff_count(x, a, b, c->p);
}

static qj *h_imports(call *c) {
  quadra_ctx *x = c->x;
  return quadra_imports(x, qp(c, "kind"), pint(c, "page", 1, 1, 1, 1000000, 1));
}

static qj *h_import_rows(call *c) {
  quadra_ctx *x = c->x;
  const char *after = qp(c, "after");
  if (after && *after)
    for (const char *p = after; *p; p++)
      if (!isdigit((unsigned char)*p)) quadra_raise(x, 400, "after must be a next key from a previous page");
  return quadra_import_rows(x, pint(c, "id", 0, 0, 1, 9223372036854775807LL, 1), after, pint(c, "size", 1000, 1, 1, 10000, 1));
}


static qj *h_release(call *c) {
  quadra_ctx *x = c->x;
  if (!quadra_cfg_can(CFG, c->p, "release")) quadra_raise(x, 403, "this role cannot name releases");
  qj *b = body(c);
  if (!qj_gs(b, "name")) quadra_raise(x, 400, "'name'");
  long long v = qj_truthy(qj_get(b, "version")) ? qj_gi(b, "version", 0) : quadra_head(x);
  X(x, "insert into release (name, version, by, at) values ($1, $2, $3, $4::timestamptz)", qj_gs(b, "name"), quadra_i(x, v), S(c->p, "id"), quadra_now(x));
  qj *d = obj(x);
  qj_set(d, "name", qj_get(b, "name"));
  qj_set(d, "version", qj_int(A_, v));
  quadra_event(x, "release", 0, d);
  c->status = 201;
  return d;
}

static qj *h_deprecations(call *c) {
  quadra_ctx *x = c->x;
  long long page = qint(c, "page", 1), cap = QCAP(x);
  if (page < 1) page = 1;
  const char *ms = quadra_pg_array(A_, quadra_cfg_readable_markings(CFG, A_, c->p));
  qj *tc = quadra_count_cap(x, "select 1 from ix where status = 'deprecated' and marking = any($1::text[])", 1, (const char *[]){ms}, 0);
  qj *rows = Q(x, quadra_printf(A_, "select i.*, (select count(*) from (select 1 from quad_head q where q.o = i.term limit %lld) z) as uses from ix i "
                                    "where status = 'deprecated' and marking = any($1::text[]) order by label limit 50 offset $2", cap + 1),
               ms, quadra_i(x, (page - 1) * 50));
  qj *rb = qj_arr(A_), *r;
  QJ_EACH(i, r, rows) qj_push(rb, qj_get(r, "replaced_by"));
  qj *lab = quadra_labels(x, rb), *items = qj_arr(A_);
  QJ_EACH(i, r, rows) {
    qj *it = quadra_item(x, r, 0);
    long long u = qj_gi(r, "uses", 0);
    qj_set(it, "uses", qj_int(A_, u < cap ? u : cap));
    qj_set(it, "uses_capped", qj_bool(A_, u > cap));
    qj *l = qj_get(lab, S(r, "replaced_by"));
    qj_set(it, "replaced_by_label", l ? l : qj_null(A_));
    qj_push(items, it);
  }
  qj *o = obj(x);
  qj_set(o, "total", qj_at(tc, 0));
  qj_set(o, "total_capped", qj_at(tc, 1));
  qj_set(o, "page", qj_int(A_, page));
  qj_set(o, "items", items);
  return o;
}

static qj *h_audit(call *c) {
  quadra_ctx *x = c->x;
  long long page = qint(c, "page", 1);
  if (page < 1) page = 1;
  quadra_params pr = {.a = A_};
  quadra_buf w = {0};
  quadra_buf_put(&w, "true");
  static const char *ks[] = {"person", "result", "kind", "action", "rule", 0};
  for (int i = 0; ks[i]; i++)
    if (qp(c, ks[i]) && *qp(c, ks[i])) quadra_buf_printf(&w, " and %s = %s", ks[i], quadra_param(&pr, qp(c, ks[i])));
  const char *wh = quadra_buf_take(&w, A_);
  long long total = qj_gi(qj_at(quadra_qp(x, quadra_printf(A_, "select count(*) as n from audit where %s", wh), &pr), 0), "n", 0);
  const char *off = quadra_param(&pr, quadra_i(x, (page - 1) * 50));
  qj *rows = quadra_qp(x, quadra_printf(A_, "select * from audit where %s order by id desc limit 50 offset %s", wh, off), &pr);
  qj *o = obj(x);
  qj_set(o, "total", qj_int(A_, total));
  qj_set(o, "page", qj_int(A_, page));
  qj_set(o, "items", rows);
  return o;
}

static qj *h_workspaces(call *c) {
  quadra_ctx *x = c->x;
  if (!strcmp(c->r->method, "POST")) {
    qj *b = body(c), *o = obj(x);
    qj_set(o, "id", qj_int(A_, quadra_workspace_new(x, qj_gs(b, "name") ? qj_gs(b, "name") : "Workspace", c->p)));
    c->status = 201;
    return o;
  }
  long long page = qint(c, "page", 1);
  if (page < 1) page = 1;
  qj *o = obj(x);
  qj_set(o, "total", qj_get(Q10(x, "select count(*) as n from workspace"), "n"));
  qj_set(o, "page", qj_int(A_, page));
  qj_set(o, "items", Q(x, "select w.*, (select count(*) from cs where cs.workspace = w.id) as members, (select count(*) from cs where cs.workspace = w.id and status = 'approved') "
                          "as approved from workspace w order by id desc limit 50 offset $1",
                       quadra_i(x, (page - 1) * 50)));
  return o;
}

static int sort_graph, sort_name;
static int cmp_rule(const void *a, const void *b) {
  const qj *x = *(qj *const *)a, *y = *(qj *const *)b;
  if (sort_graph) return strcmp(qj_gs(x, "pattern"), qj_gs(y, "pattern"));
  if (sort_name) return strcasecmp(qj_gs(x, "name"), qj_gs(y, "name"));
  return qj_len(qj_get(y, "graphs")) - qj_len(qj_get(x, "graphs"));
}

static void stable(qj *arr, int (*cmp)(const void *, const void *)) {
  for (int i = 1; i < qj_len(arr); i++) {
    qj *t = arr->v[i];
    int j = i - 1;
    while (j >= 0 && cmp(&arr->v[j], &t) > 0) {
      arr->v[j + 1] = arr->v[j];
      j--;
    }
    arr->v[j + 1] = t;
  }
}

static qj *h_rules(call *c) {
  quadra_ctx *x = c->x;
  qj *rows = Q0(x, "select * from approval_rule where active order by id");
  qj *pend = Q0(x, "select id, params from cs where action = 'setRule' and status in ('proposed', 'approved')"), *r;
  qj *pending = obj(x), *newp = qj_arr(A_);
  QJ_EACH(i, r, pend) {
    qj *pid = qj_path(r, "params.id");
    if (qj_truthy(pid)) qj_set(pending, quadra_i(x, qj_i(pid)), qj_str(A_, quadra_cs_ref(x, qj_gi(r, "id", 0))));
    else qj_push(newp, qj_str(A_, quadra_cs_ref(x, qj_gi(r, "id", 0))));
  }
  qj *applied = obj(x);
  QJ_EACH(i, r, Q0(x, "select standing_rule as rule, count(*) as n from cs where standing_rule like 'R-%' and status = 'applied' group by 1")) qj_set(applied, S(r, "rule"), qj_get(r, "n"));
  qj *items = qj_arr(A_);
  QJ_EACH(i, r, rows) {
    qj *a = qj_get(applied, quadra_rref(x, qj_gi(r, "id", 0)));
    qj_push(items, quadra_rule_view(x, r, 0, a ? a : qj_int(A_, 0), qj_get(pending, quadra_i(x, qj_gi(r, "id", 0)))));
  }
  int nrev = 0, nno = 0, np = 0;
  qj *it;
  QJ_EACH(i, it, items) {
    if (qj_gb(it, "review_required")) nrev++;
    else nno++;
    if (qj_truthy(qj_get(it, "pending"))) np++;
  }
  qj *cnt = obj(x);
  qj_set(cnt, "all", qj_int(A_, items->n));
  qj_set(cnt, "review", qj_int(A_, nrev));
  qj_set(cnt, "no_review", qj_int(A_, nno));
  qj_set(cnt, "pending", qj_int(A_, np + newp->n));
  const char *q = quadra_lower(A_, qp(c, "q") ? qp(c, "q") : "");
  const char *st = qp(c, "state") ? qp(c, "state") : "all", *ns = qp(c, "namespace"), *wr = qp(c, "writer"), *ap = qp(c, "approver"), *cl = qp(c, "class");
  qj *keep = qj_arr(A_);
  QJ_EACH(i, it, items) {
    if (*q) {
      quadra_buf hb = {0};
      quadra_buf_printf(&hb, "%s %s %s", S(it, "name"), S(it, "pattern"), S(it, "approver_label"));
      qj *g;
      QJ_EACH(k, g, qj_get(it, "graphs")) quadra_buf_printf(&hb, " %s", qj_s(g));
      char *hay = quadra_lower(A_, quadra_buf_take(&hb, A_));
      if (!strstr(hay, q)) continue;
    }
    if (!strcmp(st, "review") && !qj_gb(it, "review_required")) continue;
    if (!strcmp(st, "no_review") && qj_gb(it, "review_required")) continue;
    if (!strcmp(st, "pending") && !qj_truthy(qj_get(it, "pending"))) continue;
    if (ns && *ns) {
      int hit = 0;
      qj *g;
      QJ_EACH(k, g, qj_get(it, "graphs")) if (!strcmp(qj_s(g), ns) || (quadra_starts(qj_s(g), ns) && qj_s(g)[strlen(ns)] == '/')) hit = 1;
      if (!hit) continue;
    }
    if (wr && *wr) {
      qj *wk = qj_get(it, "writer_kinds");
      int ok = qj_len(wk) ? qj_has_str(wk, wr) : (!strcmp(wr, "human") || !strcmp(wr, "agent") || !strcmp(wr, "service"));
      if (!ok && !qj_has_str(qj_get(it, "writers"), wr)) continue;
    }
    if (ap && *ap && strcmp(S(it, "approver_group"), ap)) continue;
    if (cl && *cl && strcmp(S(it, "change_class"), cl)) continue;
    qj_push(keep, it);
  }
  const char *sort = qp(c, "sort") ? qp(c, "sort") : "graph";
  sort_graph = !strcmp(sort, "graph");
  sort_name = !strcmp(sort, "name");
  stable(keep, cmp_rule);
  long long page = qint(c, "page", 1), size = qint(c, "size", 25);
  if (page < 1) page = 1;
  if (size > 100) size = 100;
  if (size < 1) size = 1;
  qj *lg = quadra_cfg_listed_graphs(CFG, A_), *keys = qj_arr(A_), *k, *graphs = qj_arr(A_);
  for (int i = 0; i < lg->n; i++) qj_push(keys, qj_str(A_, lg->k[i]));
  qj_sort(keys, qj_cmp_str);
  QJ_EACH(i, k, keys) {
    qj *g = qj_get(lg, qj_s(k)), *o = obj(x), *rr = qj_arr(A_);
    qj_set(o, "key", k);
    qj_set(o, "iri", qj_get(g, "iri"));
    qj_set(o, "steward", qj_get(g, "steward"));
    qj_set(o, "steward_label", qj_str(A_, quadra_cfg_group_label(CFG, S(g, "steward"))));
    qj_set(o, "marking", qj_get(g, "marking"));
    qj_set(o, "read_only", qj_get(g, "read_only"));
    qj_set(o, "derived", qj_bool(A_, qj_gb(g, "derived")));
    QJ_EACH(j, r, rows) if (quadra_pattern_match(qj_gs(r, "pattern"), qj_s(k))) qj_push(rr, qj_str(A_, quadra_rref(x, qj_gi(r, "id", 0))));
    qj_set(o, "rules", rr);
    qj_push(graphs, o);
  }
  qj *groups = qj_arr(A_), *agents = qj_arr(A_);
  for (int i = 0; i < qj_len(CFG->groups); i++) {
    qj *o = obj(x);
    qj_set(o, "id", qj_str(A_, CFG->groups->k[i]));
    qj_set(o, "label", qj_str(A_, quadra_cfg_group_label(CFG, CFG->groups->k[i])));
    qj_push(groups, o);
  }
  for (int i = 0; i < qj_len(CFG->roles); i++)
    if (!strcmp(S(CFG->roles->v[i], "kind"), "agent")) {
      qj *o = obj(x);
      qj_set(o, "id", qj_str(A_, CFG->roles->k[i]));
      qj_set(o, "label", qj_strf(A_, "%s (role)", CFG->roles->k[i]));
      qj_push(agents, o);
    }
  for (int i = 0; i < qj_len(CFG->people); i++)
    if (!strcmp(quadra_cfg_kind_of(CFG, CFG->people->v[i]), "agent")) {
      qj *o = obj(x);
      qj_set(o, "id", qj_str(A_, CFG->people->k[i]));
      qj_set(o, "label", qj_str(A_, quadra_cfg_person_name(CFG, CFG->people->k[i])));
      qj_push(agents, o);
    }
  qj *o = obj(x), *ra = obj(x);
  qj_set(o, "counts", cnt);
  qj_set(o, "total", qj_int(A_, keep->n));
  qj_set(o, "page", qj_int(A_, page));
  qj_set(o, "size", qj_int(A_, size));
  qj_set(o, "items", qj_slice(A_, keep, (int)((page - 1) * size), (int)(page * size)));
  qj_set(o, "graphs", graphs);
  qj_set(o, "pending_new", newp);
  qj_set(o, "groups", groups);
  qj_set(o, "agents", agents);
  qj_set(ra, "group", qj_str(A_, CFG->board));
  qj_set(ra, "label", qj_str(A_, quadra_cfg_group_label(CFG, CFG->board)));
  qj_set(o, "rule_approver", ra);
  return o;
}

static qj *h_rule_get(call *c) {
  quadra_ctx *x = c->x;
  long long rid = atoll(quadra_replace(A_, c->id, "R-", ""));
  qj *r = Q1(x, "select * from approval_rule where id = $1", quadra_i(x, rid));
  if (!r) quadra_raise(x, 404, "not found");
  const char *rr = quadra_rref(x, rid);
  qj *ap = Q(x, "select id, title, adds, retires, applied_version, updated from cs where standing_rule = $1 and status = 'applied' order by id desc limit 20", rr);
  qj *n = qj_get(Q1(x, "select count(*) as n from cs where standing_rule = $1 and status = 'applied'", rr), "n");
  qj *pend = Q1(x, "select id from cs where action = 'setRule' and status in ('proposed', 'approved') and (params->>'id')::int = $1", quadra_i(x, rid));
  qj *v = quadra_rule_view(x, r, 0, n, pend ? qj_str(A_, quadra_cs_ref(x, qj_gi(pend, "id", 0))) : 0);
  qj *items = qj_arr(A_), *a;
  QJ_EACH(i, a, ap) {
    qj *o = obj(x);
    qj_set(o, "ref", qj_str(A_, quadra_cs_ref(x, qj_gi(a, "id", 0))));
    qj_set(o, "id", qj_get(a, "id"));
    qj_set(o, "title", qj_get(a, "title"));
    qj_set(o, "facts", qj_int(A_, qj_gi(a, "adds", 0) + qj_gi(a, "retires", 0)));
    qj_set(o, "version", qj_get(a, "applied_version"));
    qj_set(o, "at", qj_get(a, "updated"));
    qj_push(items, o);
  }
  qj_set(v, "applied_items", items);
  qj_set(v, "last_change", qj_truthy(qj_get(r, "cs")) ? qj_str(A_, quadra_cs_ref(x, qj_gi(r, "cs", 0))) : qj_null(A_));
  return v;
}

static qj *h_ontology(call *c) { return quadra_ontology_view(c->x); }

static qj *h_ontology_check(call *c) {
  quadra_ctx *x = c->x;
  if (!quadra_cfg_can(CFG, c->p, "release")) quadra_raise(x, 403, "this role cannot recheck the ontology pin");
  if (!quadra_ontology_on(x->app)) quadra_raise(x, 404, "the config pins no ontology");
  qj *b = body(c);
  quadra_pinned *cand = quadra_ontology_resolve(x, qj_gs(b, "tag"));
  qj *r = quadra_ontology_recheck(x, cand, 200);
  qj *pins = qj_arr(A_), *p;
  QJ_EACH(i, p, quadra_pinned_view(x, cand)) {
    qj *o = obj(x);
    static const char *ks[] = {"name", "ref", "commit", "upper", 0};
    for (int k = 0; ks[k]; k++) qj_set(o, ks[k], qj_get(p, ks[k]));
    qj_push(pins, o);
  }
  qj_set(r, "pins", pins);
  return r;
}

static int cmp_key(const void *a, const void *b) { return strcmp(qj_gs(*(qj *const *)a, "key"), qj_gs(*(qj *const *)b, "key")); }

static qj *h_graphs(call *c) {
  quadra_ctx *x = c->x;
  quadra_sync_graphs(x);
  qj *ms = quadra_cfg_readable_markings(CFG, A_, c->p);
  qj *lg = quadra_cfg_listed_graphs(CFG, A_), *gs = qj_arr(A_);
  for (int i = 0; i < lg->n; i++)
    if (qj_has_str(ms, S(lg->v[i], "marking"))) qj_push(gs, lg->v[i]);
  qj *ids = qj_arr(A_), *idk = obj(x), *g, *n = obj(x), *ng = obj(x);
  QJ_EACH(i, g, gs) {
    if (qj_gs(g, "prefix")) continue;
    long long t = quadra_tid(x, S(g, "iri"));
    if (t >= 0) {
      qj_push(ids, qj_int(A_, t));
      qj_set(idk, quadra_i(x, t), qj_get(g, "key"));
    }
  }
  qj *r;
  quadra_buf ck = {0};
  quadra_buf_printf(&ck, "graphs:%lld:", quadra_head(x));
  QJ_EACH(i, g, gs) quadra_buf_printf(&ck, "%s\x1f", S(g, "key"));
  const char *gkey = quadra_buf_take(&ck, A_);
  qj *hit = quadra_qcache_get(x->app, gkey, A_);
  if (hit) {
    n = qj_get(hit, "n");
    ng = qj_get(hit, "ng");
  } else {
    if (ids->n) QJ_EACH(i, r, Q(x, "select g, count(*) as n from quad_head where g = any($1::bigint[]) group by g", quadra_pg_int_array(A_, ids))) qj_set(n, S(idk, quadra_i(x, qj_gi(r, "g", 0))), qj_get(r, "n"));
    QJ_EACH(i, g, gs) if (qj_gs(g, "prefix")) {
      qj_set(ng, S(g, "key"), qj_get(Q1(x, "select count(*) as n from data_graph where kind = $1", S(g, "module")), "n"));
      qj_set(n, S(g, "key"), qj_get(Q1(x, "select count(*) as n from quad_head q join term t on t.id = q.g where t.kind = 1 and starts_with(t.lex, $1)", S(g, "prefix")), "n"));
    }
    qj *keep = obj(x);
    qj_set(keep, "n", n);
    qj_set(keep, "ng", ng);
    quadra_qcache_put(x->app, gkey, keep);
  }
  qj_sort(gs, cmp_key);
  const char *kind = qp(c, "kind");
  qj *out = qj_arr(A_);
  QJ_EACH(i, g, gs) {
    const char *k = qj_gb(g, "ontology") ? "ontology" : qj_gs(g, "module") ? qj_gs(g, "module") : S(g, "key");
    if (kind && *kind && strcmp(k, kind)) continue;
    const char *key = S(g, "key"), *sl = strchr(key, '/');
    qj *o = obj(x);
    qj_set(o, "key", qj_str(A_, key));
    qj_set(o, "iri", qj_get(g, "iri"));
    qj_set(o, "kind", qj_str(A_, k));
    qj_set(o, "kind_label", qj_str(A_, qj_gb(g, "ontology") ? "Ontology" : quadra_cfg_kind_label(CFG, k)));
    const char *label = qj_gs(g, "label") ? qj_gs(g, "label")
                                          : sl && strcmp(k, key) && !qj_gs(g, "prefix") ? quadra_printf(A_, "%s %s", quadra_cfg_kind_label(CFG, k), sl + 1) : quadra_cfg_kind_label(CFG, k);
    qj_set(o, "label", qj_str(A_, label));
    qj_set(o, "read_only", qj_bool(A_, qj_gb(g, "read_only") || qj_gb(g, "ontology")));
    qj_set(o, "triples", qj_get(n, key) ? qj_get(n, key) : qj_int(A_, 0));
    if (qj_gs(g, "prefix")) {
      qj_set(o, "prefix", qj_get(g, "prefix"));
      qj_set(o, "graphs", qj_get(ng, key));
    }
    qj_push(out, o);
  }
  qj *kinds = qj_arr(A_);
  for (int i = 0; i < qj_len(CFG->kinds); i++) {
    qj *o = obj(x);
    qj_set(o, "kind", qj_str(A_, CFG->kinds->k[i]));
    qj_set(o, "label", qj_str(A_, quadra_cfg_kind_label(CFG, CFG->kinds->k[i])));
    qj_set(o, "multiple", qj_bool(A_, quadra_cfg_is_multi(CFG, CFG->kinds->k[i])));
    qj_push(kinds, o);
  }
  qj *o = obj(x);
  qj_set(o, "items", out);
  qj_set(o, "kinds", kinds);
  return o;
}

static qj *validity_graph(call *c, const char *k) {
  quadra_ctx *x = c->x;
  qj *g = quadra_cfg_graph(CFG, k);
  if (!g) g = quadra_cfg_graph_by_iri(CFG, k);
  const char *key = 0;
  if (!g) key = quadra_cfg_prefix_graph(CFG, k) && quadra_cfg_dynamic_key(CFG, k) ? k : quadra_cfg_dynamic_key_for_iri(CFG, A_, k);
  if (!g && key && quadra_cfg_prefix_graph(CFG, key)) {
    g = obj(x);
    qj_set(g, "key", qj_str(A_, key));
    qj_set(g, "iri", qj_str(A_, quadra_cfg_graph_iri(CFG, A_, key)));
    char *kind = quadra_strdup(A_, key);
    *strchr(kind, '/') = 0;
    const char *mk = qj_gs(qj_get(CFG->modules, kind), "marking");
    qj_set(g, "marking", qj_str(A_, mk ? mk : ""));
  }
  if (!g) quadra_raise(x, 404, "unknown graph %.200s", k);
  return g;
}

static int cmp_graphkey(const void *a, const void *b) { return strcmp(qj_gs(*(qj *const *)a, "key"), qj_gs(*(qj *const *)b, "key")); }

static qj *h_validity(call *c) {
  quadra_ctx *x = c->x;
  if (!strcmp(c->r->method, "GET")) {
    qj *gs = lst(c, "graph");
    if (!gs->n) quadra_raise(x, 400, "graph required");
    qj *list = qj_arr(A_), *g, *iris = qj_arr(A_);
    QJ_EACH(i, g, gs) {
      if (i >= 1000) break;
      qj_push(list, validity_graph(c, qj_s(g)));
    }
    quadra_sync_graph_meta(x);
    QJ_EACH(i, g, list) qj_push(iris, qj_get(g, "iri"));
    qj *rows = Q(x, "select iri, key, valid_from, valid_to, keys from graph_meta where iri = any($1::text[])", quadra_pg_array(A_, iris)), *byi = obj(x), *r;
    QJ_EACH(i, r, rows) qj_set(byi, S(r, "iri"), r);
    qj_sort(list, cmp_graphkey);
    qj *items = qj_arr(A_);
    QJ_EACH(i, g, list) {
      qj *row = qj_get(byi, S(g, "iri")), *o = obj(x);
      qj_set(o, "graph", qj_get(g, "key"));
      qj_set(o, "iri", qj_get(g, "iri"));
      qj_set(o, "valid_from", row && qj_gs(row, "valid_from") ? qj_get(row, "valid_from") : qj_null(A_));
      qj_set(o, "valid_to", row && qj_gs(row, "valid_to") ? qj_get(row, "valid_to") : qj_null(A_));
      qj_set(o, "keys", row && qj_is(qj_get(row, "keys"), QJ_ARR) ? qj_get(row, "keys") : qj_arr(A_));
      qj_push(items, o);
    }
    qj *o = obj(x);
    qj_set(o, "items", items);
    return o;
  }
  if (!(quadra_cfg_board(CFG, c->p) || !strcmp(quadra_cfg_kind_of(CFG, c->p), "service"))) quadra_raise(x, 403, "graph validity needs the ontology board");
  qj *b = body(c), *items = qj_arr(A_), *it;
  QJ_EACH(i, it, qj_get(b, "graphs")) {
    if (!qj_is(it, QJ_OBJ) || !qj_truthy(qj_get(it, "graph"))) quadra_raise(x, 400, "each entry needs graph");
    qj *keys = qj_get(it, "keys") ? qj_get(it, "keys") : qj_arr(A_), *k;
    if (keys->t == QJ_NULL) keys = qj_arr(A_);
    if (!qj_is(keys, QJ_ARR)) quadra_raise(x, 400, "keys must be a list of strings without spaces or commas");
    QJ_EACH(j, k, keys) if (!vis_key_ok(qj_s(k))) quadra_raise(x, 400, "keys must be a list of strings without spaces or commas");
    quadra_err e = {0};
    const char *f = quadra_vis_time(x, qj_gs(it, "valid_from"), &e);
    if (e.msg[0]) quadra_raise(x, 400, "%s", e.msg);
    const char *t = quadra_vis_time(x, qj_gs(it, "valid_to"), &e);
    if (e.msg[0]) quadra_raise(x, 400, "%s", e.msg);
    long long fu, tu;
    if (f && t && !quadra_parse_iso(f, &fu) && !quadra_parse_iso(t, &tu) && fu >= tu) quadra_raise(x, 400, "valid_from must be before valid_to for %s", qj_gs(it, "graph"));
    qj *g = validity_graph(c, qj_gs(it, "graph"));
    qj *ks = qj_arr(A_);
    QJ_EACH(j, k, keys) if (!qj_has_str(ks, qj_s(k))) qj_push(ks, k);
    qj_sort(ks, qj_cmp_str);
    qj *o = obj(x);
    qj_set(o, "iri", qj_get(g, "iri"));
    qj_set(o, "key", qj_get(g, "key"));
    qj_set(o, "marking", qj_str(A_, S(g, "marking")));
    qj_set(o, "valid_from", qj_sorn(A_, f));
    qj_set(o, "valid_to", qj_sorn(A_, t));
    qj_set(o, "keys", ks);
    qj_push(items, o);
  }
  if (!items->n) quadra_raise(x, 400, "graphs required");
  quadra_sync_graph_meta(x);
  long long n = X(x, "insert into graph_meta (gid, iri, key, marking, valid_from, valid_to, keys) select sp_intern(row(1, u->>'iri', '', '')::rt), u->>'iri', u->>'key', u->>'marking', "
                     "(u->>'valid_from')::timestamptz, (u->>'valid_to')::timestamptz, coalesce((select array_agg(e) from jsonb_array_elements_text(u->'keys') e), '{}') "
                     "from jsonb_array_elements($1::jsonb) u on conflict (gid) do update set valid_from = excluded.valid_from, valid_to = excluded.valid_to, keys = excluded.keys",
                  qj_text(A_, items));
  quadra_qcache_clear(x->app);
  qj *gi = qj_arr(A_), *g;
  QJ_EACH(i, g, items) qj_push(gi, qj_get(g, "iri"));
  quadra_ix_reindex_graphs(x, gi);
  qj *o = obj(x);
  qj_set(o, "updated", qj_int(A_, n));
  return o;
}

static qj *h_catalog(call *c) { return quadra_catalog_status(c->x); }

static qj *h_config(call *c) {
  quadra_ctx *x = c->x;
  if (!quadra_cfg_board(CFG, c->p)) quadra_raise(x, 403, "board only");
  qj *o = obj(x);
  qj_set(o, "versions", Q0(x, "select id, hash, by, at, yaml from app_config order by id desc limit 20"));
  return o;
}

static qj *h_comments(call *c) {
  quadra_ctx *x = c->x;
  if (!strcmp(c->r->method, "POST")) {
    qj *b = body(c);
    if (!qj_gs(b, "target") || !qj_gs(b, "body")) quadra_raise(x, 400, "'target'");
    quadra_cs_comment(x, qj_gs(b, "target"), c->p, qj_gs(b, "body"), 0);
  }
  const char *t = qp(c, "target");
  if (!t) t = qj_gs(body(c), "target");
  long long lim = clamp(qint(c, "limit", 100), 1, 200);
  const char *bf = qp(c, "before");
  qj *rows = Q(x, "select * from comment where target = $1 and id < $2::bigint order by id desc limit $3", t, bf && *bf ? bf : QUADRA_VMAX, quadra_i(x, lim));
  qj *out = qj_arr(A_);
  for (int i = qj_len(rows); i-- > 0;) {
    qj *r = rows->v[i], *o = obj(x);
    qj_set(o, "id", qj_get(r, "id"));
    qj_set(o, "person", qj_get(r, "person"));
    qj_set(o, "name", qj_str(A_, quadra_cfg_person_name(CFG, S(r, "person"))));
    qj *pp = quadra_cfg_person(CFG, S(r, "person"));
    qj_set(o, "kind", qj_str(A_, quadra_cfg_kind_of(CFG, pp ? pp : obj(x))));
    qj_set(o, "body", qj_get(r, "body"));
    qj_set(o, "at", qj_get(r, "at"));
    qj_push(out, o);
  }
  return out;
}

static qj *h_watch(call *c) {
  quadra_ctx *x = c->x;
  qj *b = body(c);
  const char *t = qj_gs(b, "target");
  if (!t) quadra_raise(x, 400, "'target'");
  int on = qj_get(b, "on") ? qj_truthy(qj_get(b, "on")) : 1;
  if (on) X(x, "insert into watch values ($1, $2) on conflict do nothing", S(c->p, "id"), t);
  else X(x, "delete from watch where person = $1 and target = $2", S(c->p, "id"), t);
  qj *o = obj(x);
  qj_set(o, "target", qj_str(A_, t));
  qj_set(o, "watching", qj_bool(A_, on));
  return o;
}

static const char *query_form(quadra_ctx *x, const char *text) {
  quadra_buf b = {0};
  for (const char *p = text; *p; p++) {
    if (*p == '#') {
      while (*p && *p != '\n') p++;
      if (!*p) break;
    }
    quadra_buf_putc(&b, *p);
  }
  char *t = quadra_buf_take(&b, A_);
  for (;;) {
    while (isspace((unsigned char)*t)) t++;
    if (!strncasecmp(t, "PREFIX", 6) || !strncasecmp(t, "BASE", 4)) {
      char *nl = strchr(t, '\n');
      if (!nl) {
        t += strlen(t);
        break;
      }
      t = nl + 1;
      continue;
    }
    break;
  }
  static const char *forms[] = {"SELECT", "CONSTRUCT", "ASK", "DESCRIBE", "INSERT", "DELETE", 0};
  for (int i = 0; forms[i]; i++)
    if (!strncasecmp(t, forms[i], strlen(forms[i]))) return forms[i];
  return "SELECT";
}

static qj *h_queries(call *c) {
  quadra_ctx *x = c->x;
  if (!strcmp(c->r->method, "POST")) {
    qj *b = body(c);
    if (!qj_gs(b, "name") || !qj_gs(b, "body")) quadra_raise(x, 400, "'name'");
    qj *r = Q1(x, "insert into saved_query (name, body, owner, owner_kind, scope, created) values ($1, $2, $3, $4, $5, $6::timestamptz) returning id", qj_gs(b, "name"),
               qj_gs(b, "body"), S(c->p, "id"), quadra_cfg_kind_of(CFG, c->p), S(b, "scope"), quadra_now(x));
    c->status = 201;
    qj *o = obj(x);
    qj_set(o, "id", qj_get(r, "id"));
    return o;
  }
  const char *sc = qp(c, "scope") ? qp(c, "scope") : "mine";
  quadra_params pr = {.a = A_};
  quadra_buf w = {0};
  quadra_buf_put(&w, "true");
  if (!strcmp(sc, "mine")) quadra_buf_printf(&w, " and owner = %s", quadra_param(&pr, S(c->p, "id")));
  else if (!strcmp(sc, "team")) quadra_buf_printf(&w, " and owner <> %s and owner_kind = 'human'", quadra_param(&pr, S(c->p, "id")));
  else if (!strcmp(sc, "agents")) quadra_buf_put(&w, " and owner_kind = 'agent'");
  if (qp(c, "q") && *qp(c, "q")) quadra_buf_printf(&w, " and name ilike %s", quadra_param(&pr, quadra_printf(A_, "%%%s%%", qp(c, "q"))));
  qj *cnt = Q1(x, "select count(*) filter (where owner = $1) as mine, count(*) filter (where owner <> $1 and owner_kind = 'human') as team, "
                  "count(*) filter (where owner_kind = 'agent') as agents, count(*) as total from saved_query",
               S(c->p, "id"));
  qj *rows = quadra_qp(x, quadra_printf(A_, "select * from saved_query where %s order by name limit 200", quadra_buf_take(&w, A_)), &pr), *r;
  QJ_EACH(i, r, rows) qj_set(r, "form", qj_str(A_, query_form(x, S(r, "body"))));
  qj *o = obj(x);
  qj_set(o, "counts", cnt);
  qj_set(o, "items", rows);
  return o;
}

static qj *fetch_events(call *c, long long after) {
  quadra_ctx *x = c->x;
  quadra_params pr = {.a = A_};
  quadra_buf w = {0};
  quadra_buf_printf(&w, "e.id > %s::bigint", quadra_param(&pr, quadra_i(x, after)));
  const char *csf = qp(c, "cs"), *origin = qp(c, "origin");
  if (csf && *csf) quadra_buf_printf(&w, " and e.cs = %s::bigint", quadra_param(&pr, quadra_replace(A_, csf, "CS-", "")));
  if (origin && *origin) quadra_buf_printf(&w, " and (e.origin_app = %s or e.kind = 'head.moved')", quadra_param(&pr, origin));
  qj *rows = quadra_qp(x, quadra_printf(A_, "select e.*, c.status as cs_status, c.origin as cs_origin from event e left join cs c on c.id = e.cs where %s order by e.id limit 500",
                                        quadra_buf_take(&w, A_)),
                       &pr),
     *r, *out = qj_arr(A_);
  QJ_EACH(i, r, rows) {
    qj *e = obj(x);
    qj_set(e, "id", qj_get(r, "id"));
    qj_set(e, "at", qj_get(r, "at"));
    qj_set(e, "kind", qj_get(r, "kind"));
    qj_set(e, "version", qj_get(r, "version"));
    qj_set(e, "data", qj_get(r, "data"));
    if (qj_truthy(qj_get(r, "cs"))) {
      qj_set(e, "changeset", qj_str(A_, quadra_cs_ref(x, qj_gi(r, "cs", 0))));
      qj_set(e, "status", qj_get(r, "cs_status"));
      qj_set(e, "origin", qj_get(r, "cs_origin"));
    }
    qj_push(out, e);
  }
  return out;
}

static qj *h_events(call *c) {
  quadra_ctx *x = c->x;
  const char *s = qp(c, "since");
  if (!s) s = quadra_req_header(c->r, "last-event-id");
  long long since = s && *s ? atoll(s) : 0;
  const char *acc = quadra_req_header(c->r, "accept");
  if (!acc || !strstr(acc, "text/event-stream")) {
    double wait = qp(c, "wait") ? atof(qp(c, "wait")) : 0;
    if (wait > 30) wait = 30;
    long long seq = -1;
    quadra_wait_seq(x->app, &seq, 0, 0, 0);
    qj *evs = fetch_events(c, since);
    double end = quadra_now_ms() + wait * 1000;
    while (!qj_len(evs) && quadra_now_ms() < end) {
      quadra_wait_seq(x->app, &seq, 0, end - quadra_now_ms(), 0);
      evs = fetch_events(c, since);
    }
    qj *o = obj(x);
    qj_set(o, "events", evs);
    qj_set(o, "cursor", qj_len(evs) ? qj_get(evs->v[evs->n - 1], "id") : qj_int(A_, since));
    return o;
  }
  quadra_resp_start(c->r, 200, "text/event-stream", "Cache-Control: no-cache\r\n", -1);
  long long cur = since, seq = -1;
  quadra_wait_seq(x->app, &seq, 0, 0, 0);
  while (!c->r->gone && !x->app->stopping) {
    qj *evs = fetch_events(c, cur), *e;
    QJ_EACH(i, e, evs) {
      cur = qj_gi(e, "id", cur);
      char *line = quadra_printf(A_, "id: %lld\nevent: %s\ndata: %s\n\n", cur, S(e, "kind"), qj_text(A_, e));
      if (quadra_resp_write(c->r, line, strlen(line))) break;
    }
    if (!quadra_wait_seq(x->app, &seq, 0, 15000, 0) && quadra_resp_write(c->r, ": keepalive\n\n", 13)) break;
  }
  return 0;
}

static qj *h_admin_clock(call *c) {
  quadra_ctx *x = c->x;
  if (!qj_gb(CFG->dev, "clock")) quadra_raise(x, 404, "not found");
  qj *b = body(c);
  if (qj_get(b, "set")) {
    const char *s = qj_gs(b, "set");
    long long us = 0;
    if (s && *s && quadra_parse_iso(s, &us)) quadra_raise(x, 400, "Invalid isoformat string: '%s'", s);
    quadra_clock_set(x->app, s && *s ? us : 0);
  }
  if (qj_gi(b, "advance_ms", 0)) quadra_clock_advance(x->app, qj_gi(b, "advance_ms", 0));
  if (qj_gb(b, "settle")) {
    quadra_lock_apply(x);
    quadra_unlock_apply(x);
  }
  qj *o = obj(x);
  qj_set(o, "now", qj_str(A_, quadra_now(x)));
  pthread_mutex_lock(&x->app->mu);
  int fixed = x->app->clock_us != 0;
  pthread_mutex_unlock(&x->app->mu);
  qj_set(o, "fixed", qj_bool(A_, fixed));
  return o;
}

static const char *ix_key(quadra_ctx *x, const qj *o, const char *w) {
  if (!strchr(w, ':')) return S(o, "state");
  return quadra_printf(A_, "%s:%s", S(o, "state"), qj_gb(o, "held") ? "held" : "");
}

static qj *h_index_status(call *c) {
  quadra_ctx *x = c->x;
  const char *w = qp(c, "while");
  double timeout = qp(c, "timeout") ? atof(qp(c, "timeout")) : 0;
  if (timeout > 30) timeout = 30;
  qj *o = quadra_ix_status(x);
  if (w && *w) {
    double end = quadra_now_ms() + timeout * 1000;
    long long seq = -1;
    quadra_wait_seq(x->app, &seq, 0, 0, 0);
    while (!strcmp(ix_key(x, o, w), w) && quadra_now_ms() < end && !x->app->stopping) {
      quadra_wait_seq(x->app, &seq, 0, end - quadra_now_ms(), 0);
      o = quadra_ix_status(x);
    }
  }
  return o;
}

static qj *h_admin_ix(call *c) {
  quadra_ctx *x = c->x;
  if (!qj_gb(CFG->dev, "clock")) quadra_raise(x, 404, "not found");
  if (qj_gb(body(c), "release")) quadra_ix_release(x->app);
  return quadra_ix_status(x);
}

static qj *h_embeddings(call *c) {
  quadra_ctx *x = c->x;
  int on = quadra_vectors_on(x->app);
  qj *o = on ? quadra_vectors_state(x) : obj(x);
  qj_set(o, "on", qj_bool(A_, on));
  qj_set(o, "function", qj_str(A_, QUADRA_FN_SIMILAR));
  qj_set(o, "knn", on ? qj_str(A_, QUADRA_FN_KNN) : qj_null(A_));
  qj_set(o, "models", on ? quadra_vectors_models(x) : qj_arr(A_));
  if (x->app->embedder && x->app->embedder->backend) {
    qj_set(o, "backend", qj_str(A_, x->app->embedder->backend));
    qj_set(o, "device", qj_str(A_, x->app->embedder->device));
  }
  return o;
}

static qj *h_admin_embed(call *c) {
  quadra_ctx *x = c->x;
  if (!quadra_vectors_on(x->app)) quadra_raise(x, 404, "embeddings are off in the config");
  if (!quadra_cfg_board(CFG, c->p)) quadra_raise(x, 403, "board only");
  qj *o = quadra_vectors_sync(x);
  if (quadra_vectors_chunks_on(x->app) && qp(c, "chunks")) o = quadra_chunks_sync(x);
  qj_set(o, "on", qj_bool(A_, 1));
  qj_set(o, "function", qj_str(A_, QUADRA_FN_SIMILAR));
  return o;
}

static qj *h_admin_mark(call *c) {
  quadra_ctx *x = c->x;
  if (!qj_gb(CFG->dev, "reset")) quadra_raise(x, 404, "not found");
  if (!quadra_cfg_board(CFG, c->p)) quadra_raise(x, 403, "board only");
  qj *b = body(c);
  const char *name = qj_gs(b, "name") ? qj_gs(b, "name") : "default";
  qj *o = obj(x);
  qj_set(o, "name", qj_str(A_, name));
  qj_set(o, "version", quadra_mark(x, name));
  return o;
}

static const char *SNAP[] = {"cs", "cs_approval", "comment", "cs_check", "watch", "workspace", "release", "saved_query", "event", "audit", "data_graph", 0};

static qj *h_admin_reset(call *c) {
  quadra_ctx *x = c->x;
  if (!qj_gb(CFG->dev, "reset")) quadra_raise(x, 404, "not found");
  if (!quadra_cfg_board(CFG, c->p)) quadra_raise(x, 403, "board only");
  qj *b = body(c), *mark = 0;
  if (qj_truthy(qj_get(b, "mark"))) {
    mark = Q1(x, "select * from admin_mark where name = $1", S(b, "mark"));
    if (!mark) quadra_raise(x, 404, "unknown mark");
  }
  qj *tv = qj_get(b, "to_version");
  long long to = mark && (!tv || tv->t == QJ_NULL) ? qj_gi(mark, "version", 0) : qj_i(tv);
  const char *T = quadra_i(x, to);
  quadra_lock_apply(x);
  quadra_begin(x);
  quadra_ix_catch_up_txn(x);
  quadra_ix_reindex_since(x, to);
  X(x, "delete from quad_head where added_in > $1", T);
  X(x, "insert into quad_head (id, g, s, p, o, added_in) select id, g, s, p, o, added_in from quad_hist where added_in <= $1 and retired_in > $1 on conflict do nothing", T);
  X(x, "delete from quad_hist where added_in > $1 or retired_in > $1", T);
  X(x, "delete from closure where added_in > $1", T);
  X(x, "update closure set retired_in = " QUADRA_VMAX " where retired_in > $1", T);
  X(x, "delete from graph where added_in > $1", T);
  X(x, "update graph set retired_in = " QUADRA_VMAX " where retired_in > $1", T);
  X0(x, "insert into graph (id, added_in) select g, min(added_in) from quad_head where g <> 0 group by g on conflict (id) do nothing");
  X(x, "delete from edit where version > $1", T);
  X(x, "delete from import_version where version > $1", T);
  X(x, "delete from feed where version > $1", T);
  X(x, "delete from version where id > $1", T);
  X(x, "delete from changeset where id > $1", T);
  X(x, "delete from vmeta where version > $1", T);
  X(x, "delete from alias where since_version > $1", T);
  X0(x, "truncate pred_stats");
  X0(x, "insert into pred_stats (p, part_group, n, ns, no, nd) select q.p, 0, count(*), count(distinct q.s), count(distinct q.o), "
        "(select count(*) from (select 1 from quad_head d where d.p = q.p group by d.s, d.o having count(*) > 1) z) from quad_head q group by q.p");
  X0(x, "truncate approval_rule restart identity");
  quadra_ix_reset_end(x, to);
  if (mark) {
    qj *d = qj_get(mark, "data");
    for (int i = 0; SNAP[i]; i++) {
      const char *t = SNAP[i];
      if (!qj_get(d, t)) continue;
      if (!strcmp(t, "event") || !strcmp(t, "audit")) {
        X(x, quadra_printf(A_, "delete from %s where id > $1", t), quadra_i(x, qj_gi(d, t, 0)));
        continue;
      }
      X0(x, quadra_printf(A_, "delete from %s", t));
      qj *rows = qj_get(d, t);
      if (qj_len(rows)) {
        qj *r0 = rows->v[0];
        quadra_buf cols = {0};
        for (int k = 0; k < r0->n; k++) quadra_buf_printf(&cols, "%s%s", k ? ", " : "", r0->k[k]);
        const char *cl = quadra_buf_take(&cols, A_);
        X(x, quadra_printf(A_, "insert into %s (%s) select %s from jsonb_populate_recordset(null::%s, $1::jsonb)", t, cl, cl, t), qj_text(A_, rows));
      }
    }
    static const char *seqs[][2] = {{"cs", "id"}, {"cs_approval", "id"}, {"comment", "id"}, {"workspace", "id"}, {"saved_query", "id"}, {0, 0}};
    for (int i = 0; seqs[i][0]; i++)
      X0(x, quadra_printf(A_, "select setval(pg_get_serial_sequence('%s', '%s'), greatest(1, coalesce((select max(%s) from %s), 0) + 1), false)", seqs[i][0], seqs[i][1],
                          seqs[i][1], seqs[i][0]));
  } else {
    const char *keep = quadra_i(x, qj_gi(Q10(x, "select coalesce(max(cs), 0) as m from vmeta"), "m", 0));
    X(x, "delete from release where version > $1", T);
    X(x, "delete from cs_approval where cs > $1", keep);
    X(x, "delete from cs_check where cs > $1", keep);
    X(x, "delete from comment where target like 'cs:%' and substr(target, 4)::bigint > $1", keep);
    X(x, "delete from cs where id > $1", keep);
    X0(x, "delete from workspace where id > coalesce((select max(workspace) from cs), 0)");
  }
  quadra_commit(x);
  quadra_unlock_apply(x);
  quadra_rules_seed(x);
  qj *r;
  QJ_EACH(i, r, Q0(x, "select * from cs where action = 'setRule' and status = 'applied' order by id")) {
    qj *p = qj_copy(A_, qj_get(r, "params"));
    if (!qj_truthy(qj_get(p, "previous"))) qj_set(p, "id", qj_null(A_));
    qj_set(r, "params", p);
    quadra_apply_rule(x, r);
  }
  qj *keepg = qj_arr(A_);
  QJ_EACH(i, r, Q0(x, "select key from data_graph")) qj_push(keepg, qj_get(r, "key"));
  quadra_reg *rg = quadra_cfg_reg(CFG);
  qj *drop = qj_arr(A_);
  for (int i = 0; i < rg->graphs->n; i++)
    if (quadra_cfg_dynamic_key(CFG, rg->graphs->k[i]) && !qj_has_str(keepg, rg->graphs->k[i])) qj_push(drop, qj_str(A_, rg->graphs->k[i]));
  QJ_EACH(i, r, drop) quadra_cfg_drop_graph(CFG, qj_s(r));
  quadra_tids_clear(x->app->tids);
  quadra_head_changed(x->app);
  quadra_publish(x);
  qj *d = obj(x);
  qj_set(d, "version", qj_int(A_, to));
  qj_set(d, "reset", qj_bool(A_, 1));
  quadra_event(x, "head.moved", 0, d);
  qj *o = obj(x);
  qj_set(o, "version", qj_int(A_, quadra_head(x)));
  return o;
}

static qj *h_admin_migrate(call *c) { return quadra_cs_migrate(c->x, qj_get(body(c), "items") ? qj_get(body(c), "items") : qj_arr(&c->x->a), c->p, 1); }

static qj *h_fixtures(call *c) {
  quadra_ctx *x = c->x;
  if (!qj_gb(CFG->dev, "fixture_logins")) quadra_raise(x, 404, "not found");
  qj *out = qj_arr(A_);
  for (int i = 0; i < qj_len(CFG->people); i++) {
    qj *p = CFG->people->v[i];
    if (!qj_gs(p, "token") || strcmp(quadra_cfg_kind_of(CFG, p), "human")) continue;
    qj *o = obj(x);
    qj_set(o, "id", qj_get(p, "id"));
    qj_set(o, "name", qj_str(A_, qj_gs(p, "name") ? qj_gs(p, "name") : S(p, "id")));
    qj_set(o, "title", qj_str(A_, S(p, "title")));
    qj_set(o, "kind", qj_str(A_, quadra_cfg_kind_of(CFG, p)));
    qj_set(o, "token", qj_get(p, "token"));
    qj_push(out, o);
  }
  return out;
}

static void admin_only(call *c) {
  quadra_ctx *x = c->x;
  if (!quadra_cfg_can(CFG, c->p, "users")) quadra_raise(x, 403, "this needs the admin role");
}

static const char *cookie_hdr(call *c, const char *name, const char *val, long long max_age) {
  quadra_ctx *x = c->x;
  return quadra_printf(A_, "Set-Cookie: %s=%s; HttpOnly; Path=/; SameSite=Strict; Max-Age=%lld%s\r\n", name, val, max_age, quadra_auth_secure(x, c->r) ? "; Secure" : "");
}

#define CLEAR_COOKIE(n) "Set-Cookie: " n "=\"\"; expires=Thu, 01 Jan 1970 00:00:00 GMT; Max-Age=0; Path=/; SameSite=lax\r\n"

static const char *clear_hdr(const char *name) {
  return !strcmp(name, QUADRA_SESSION_COOKIE) ? CLEAR_COOKIE(QUADRA_SESSION_COOKIE) : CLEAR_COOKIE(QUADRA_FIXTURE_COOKIE);
}

static const char *ua(call *c) { return quadra_auth_agent(c->x, quadra_req_header(c->r, "user-agent")); }

static qj *h_auth(call *c) {
  quadra_ctx *x = c->x;
  quadra_auth_load(x);
  int users = !x->au.none;
  qj *o = obj(x);
  qj_set(o, "mode", qj_str(A_, x->au.mode));
  qj_set(o, "source", qj_str(A_, x->au.source));
  qj_set(o, "switchable", qj_bool(A_, quadra_auth_switchable(x)));
  qj_set(o, "password", qj_bool(A_, users));
  qj_set(o, "fixture_logins", qj_bool(A_, users && qj_gb(CFG->dev, "fixture_logins")));
  qj_set(o, "setup", qj_bool(A_, quadra_auth_setup_open(x)));
  qj_set(o, "policy", quadra_auth_policy(x));
  const char *ck;
  qj *p = quadra_auth_identify(x, c->r, &ck);
  if (p && quadra_cfg_can(CFG, p, "users")) {
    quadra_params pr = {.a = A_};
    const char *adm = quadra_param(&pr, QUADRA_ADMIN_ROLE);
    const char *live = quadra_auth_live_sql(x, &pr);
    qj *r = qj_at(quadra_qp(x,
                            quadra_printf(A_,
                                          "select (select count(*) from auth_user) as users, (select count(*) from auth_user where not disabled and kind = 'human' and "
                                          "%s = any(roles)) as admins, (select count(*) from auth_session where %s) as sessions",
                                          adm, live),
                            &pr),
                  0);
    qj *l = obj(x);
    qj_set(l, "host", qj_str(A_, x->app->auth.listen_host ? x->app->auth.listen_host : "127.0.0.1"));
    qj_set(l, "port", x->app->auth.listen_port ? qj_int(A_, x->app->auth.listen_port) : qj_null(A_));
    qj_set(l, "https", qj_bool(A_, quadra_auth_secure(x, c->r)));
    qj_set(o, "listen", l);
    qj_set(o, "users", qj_get(r, "users"));
    qj_set(o, "admins", qj_get(r, "admins"));
    qj_set(o, "sessions", qj_get(r, "sessions"));
  }
  return o;
}

static qj *h_setup(call *c) {
  quadra_ctx *x = c->x;
  qj *b = body(c);
  const char *tok;
  quadra_auth_load(x);
  jmp_buf jb, *old = x->jb;
  x->jb = &jb;
  if (setjmp(jb)) {
    x->jb = old;
    quadra_err keep = x->err;
    const char *u = qj_is(qj_get(b, "username"), QJ_STR) ? qj_s(qj_get(b, "username")) : "";
    if (strlen(u) > 200) u = quadra_strndup(A_, u, 200);
    audit(x, 0, "auth.setup", u, "rejected", keep.msg, 0);
    x->err = keep;
    quadra_reraise(x);
  }
  qj *p = quadra_auth_setup(x, b, quadra_req_peer(c->r), ua(c), &tok);
  x->jb = old;
  audit(x, p, "auth.setup", S(p, "id"), "ok", "", 0);
  qj *o = obj(x);
  qj_set(o, "ok", qj_bool(A_, 1));
  qj_set(o, "person", person_view(x, p));
  qj_set(o, "csrf", qj_str(A_, quadra_auth_csrf_for(A_, tok)));
  c->headers = quadra_printf(A_, "%s%s", cookie_hdr(c, QUADRA_SESSION_COOKIE, tok, x->au.max_s), clear_hdr(QUADRA_FIXTURE_COOKIE));
  c->status = 201;
  return o;
}

static qj *h_login(call *c) {
  quadra_ctx *x = c->x;
  qj *b = body(c);
  quadra_auth_load(x);
  if (x->au.none) quadra_raise(x, 400, "sign-in is off: auth mode is none");
  qj *idv = qj_get(b, "id");
  if (!qj_get(b, "username") && idv && idv->t != QJ_NULL) {
    if (!qj_gb(CFG->dev, "fixture_logins")) quadra_raise(x, 404, "not found");
    qj *p = qj_is(idv, QJ_STR) ? quadra_cfg_person(CFG, qj_s(idv)) : 0;
    if (!p) quadra_raise(x, 404, "unknown person");
    if (strcmp(quadra_cfg_kind_of(CFG, p), "human")) quadra_raise(x, 403, "%s identities use their token over REST or MCP", quadra_cfg_kind_of(CFG, p));
    qj *o = obj(x);
    qj_set(o, "ok", qj_bool(A_, 1));
    qj_set(o, "token", qj_get(p, "token"));
    qj_set(o, "csrf", qj_str(A_, quadra_auth_csrf_for(A_, S(p, "token"))));
    c->headers = quadra_printf(A_, "%s%s", quadra_printf(A_, "Set-Cookie: quadra_token=%s; HttpOnly; Path=/; SameSite=Strict%s\r\n", S(p, "token"),
                                                       quadra_auth_secure(x, c->r) ? "; Secure" : ""),
                               clear_hdr(QUADRA_SESSION_COOKIE));
    return o;
  }
  qj *uv = qj_get(b, "username"), *pv = qj_get(b, "password");
  if (!qj_is(uv, QJ_STR) || !*quadra_trim(A_, qj_s(uv)) || !qj_is(pv, QJ_STR) || !*qj_s(pv)) quadra_raise(x, 400, "username and password required");
  const char *user = quadra_lower(A_, quadra_trim(A_, qj_s(uv)));
  if (strlen(user) > 200) user = quadra_strndup(A_, user, 200);
  const char *tok, *why;
  qj *p = quadra_auth_login(x, user, qj_s(pv), quadra_req_peer(c->r), ua(c), &tok, &why);
  if (!p) {
    int locked = !strcmp(why, "locked");
    const char *until;
    int left = quadra_auth_failures(x, user, quadra_req_peer(c->r), &until);
    audit(x, 0, "auth.login", user, "rejected", locked ? "too many failed sign-ins" : "wrong username or password", 0);
    qj *ex = obj(x);
    if (locked) {
      qj_set(ex, "unlocks_at", qj_sorn(A_, until));
      quadra_raise_extra(x, 429, ex, "too many failed sign-ins; try again later");
    }
    qj_set(ex, "attempts_left", qj_int(A_, left));
    quadra_raise_extra(x, 401, ex, "wrong username or password");
  }
  audit(x, p, "auth.login", user, "ok", "", 0);
  qj *o = obj(x);
  qj_set(o, "ok", qj_bool(A_, 1));
  qj_set(o, "person", person_view(x, p));
  qj_set(o, "csrf", qj_str(A_, quadra_auth_csrf_for(A_, tok)));
  c->headers = quadra_printf(A_, "%s%s", cookie_hdr(c, QUADRA_SESSION_COOKIE, tok, x->au.max_s), clear_hdr(QUADRA_FIXTURE_COOKIE));
  return o;
}

static qj *h_logout(call *c) {
  quadra_ctx *x = c->x;
  const char *ck;
  qj *p = quadra_auth_identify(x, c->r, &ck);
  if (p && qj_gs(p, "_session")) {
    quadra_auth_logout(x, p);
    audit(x, p, "auth.logout", S(p, "id"), "ok", "", 0);
  }
  qj *o = obj(x);
  qj_set(o, "ok", qj_bool(A_, 1));
  c->headers = quadra_printf(A_, "%s%s", clear_hdr(QUADRA_SESSION_COOKIE), clear_hdr(QUADRA_FIXTURE_COOKIE));
  return o;
}

static qj *h_me(call *c) {
  quadra_ctx *x = c->x;
  qj *o = obj(x);
  qj_set(o, "person", person_view(x, c->p));
  qj_set(o, "auth", qj_str(A_, x->au.mode));
  qj_set(o, "via", qj_get(c->p, "_via") ? qj_get(c->p, "_via") : qj_null(A_));
  qj_set(o, "csrf", qj_sorn(A_, c->csrf));
  if (qj_get(c->p, "_session_expires")) qj_set(o, "session_expires", qj_get(c->p, "_session_expires"));
  return o;
}

static qj *h_me_password(call *c) {
  quadra_ctx *x = c->x;
  if (!qj_gb(c->p, "_user")) quadra_raise(x, 400, "this identity has no user account");
  qj *b = body(c), *cur = qj_get(b, "current"), *pw = qj_get(b, "password");
  if (!qj_is(cur, QJ_STR) || !qj_is(pw, QJ_STR)) quadra_raise(x, 400, "current and password required");
  qj *u = quadra_auth_get(x, S(c->p, "id"));
  if (quadra_auth_locked(x, S(c->p, "id"), "")) {
    const char *until;
    quadra_auth_failures(x, S(c->p, "id"), "", &until);
    qj *ex = obj(x);
    qj_set(ex, "unlocks_at", qj_sorn(A_, until));
    quadra_raise_extra(x, 429, ex, "too many failed sign-ins; try again later");
  }
  if (!quadra_auth_verify(x, S(u, "password"), strlen(qj_s(cur)) <= QUADRA_MAX_PASSWORD ? qj_s(cur) : "")) {
    X(x, "insert into auth_attempt (at, username, ip, ok) values ($1::timestamptz, $2, $3, false)", quadra_now(x), S(c->p, "id"), quadra_req_peer(c->r));
    quadra_raise(x, 403, "current password is wrong");
  }
  quadra_auth_set_password(x, S(c->p, "id"), pw, qj_gs(c->p, "_session"));
  qj *o = obj(x);
  qj_set(o, "ok", qj_bool(A_, 1));
  return o;
}

static qj *h_roles(call *c) {
  quadra_ctx *x = c->x;
  qj *rs = qj_arr(A_), *gs = qj_arr(A_);
  for (int i = 0; i < qj_len(CFG->roles); i++) {
    qj *rc = CFG->roles->v[i], *o = obj(x);
    qj_set(o, "id", qj_str(A_, CFG->roles->k[i]));
    qj_set(o, "kind", qj_str(A_, qj_gs(rc, "kind") ? qj_gs(rc, "kind") : "human"));
    qj_set(o, "can", qj_is(qj_get(rc, "can"), QJ_ARR) ? qj_get(rc, "can") : qj_arr(A_));
    qj_push(rs, o);
  }
  qj *ad = obj(x), *can = qj_arr(A_);
  for (int i = 0; QUADRA_ADMIN_CAN[i]; i++) qj_push(can, qj_str(A_, QUADRA_ADMIN_CAN[i]));
  qj_set(ad, "id", qj_str(A_, QUADRA_ADMIN_ROLE));
  qj_set(ad, "kind", qj_str(A_, "human"));
  qj_set(ad, "can", can);
  qj_push(rs, ad);
  for (int i = 0; i < qj_len(CFG->groups); i++) {
    qj *o = obj(x);
    qj_set(o, "id", qj_str(A_, CFG->groups->k[i]));
    qj_set(o, "label", qj_str(A_, quadra_cfg_group_label(CFG, CFG->groups->k[i])));
    qj_push(gs, o);
  }
  qj *o = obj(x);
  qj_set(o, "roles", rs);
  qj_set(o, "groups", gs);
  return o;
}

static long long page_of(call *c) {
  long long page = qint(c, "page", 1);
  return page < 1 ? 1 : page;
}

typedef struct {
  long long page, size, off;
} paging;

static paging paging_of(call *c) {
  paging g;
  g.size = qint(c, "size", 50);
  if (g.size < 1) g.size = 1;
  if (g.size > 200) g.size = 200;
  const char *o = qp(c, "offset");
  if (o && *o) {
    g.off = qint(c, "offset", 0);
    if (g.off < 0) g.off = 0;
    g.page = g.off / g.size + 1;
  } else {
    g.page = page_of(c);
    g.off = (g.page - 1) * g.size;
  }
  return g;
}

static void paged(quadra_ctx *x, qj *o, paging g, long long total, qj *items) {
  qj_set(o, "total", qj_int(A_, total));
  qj_set(o, "page", qj_int(A_, g.page));
  qj_set(o, "size", qj_int(A_, g.size));
  qj_set(o, "offset", qj_int(A_, g.off));
  qj_set(o, "items", items);
}

static const char *users_base(call *c, quadra_params *pr) {
  quadra_ctx *x = c->x;
  const char *now = quadra_param(pr, quadra_now(x));
  const char *win = quadra_param(pr, quadra_printf(A_, "%lld seconds", x->au.lock_win_s)), *n = quadra_param(pr, quadra_i(x, x->au.lock_n));
  quadra_buf w = {0};
  quadra_buf_put(&w, "true");
  const char *q = qp(c, "q");
  if (q && *quadra_trim(A_, q)) {
    const char *like = quadra_printf(A_, "%%%s%%", quadra_lower(A_, quadra_trim(A_, q)));
    const char *a1 = quadra_param(pr, like), *a2 = quadra_param(pr, like);
    quadra_buf_printf(&w, " and (u.id like %s or lower(u.name) like %s)", a1, a2);
  }
  if (qp(c, "kind") && *qp(c, "kind")) quadra_buf_printf(&w, " and u.kind = %s", quadra_param(pr, qp(c, "kind")));
  return quadra_printf(A_,
                       "with b as (select u.*, (select count(*) from auth_attempt t where t.username = u.id and not t.ok and t.at > greatest(%s::timestamptz - %s::interval, "
                       "coalesce((select max(o.at) from auth_attempt o where o.username = u.id and o.ok), '-infinity'), coalesce(u.unlocked, '-infinity'))) >= %s::int as locked "
                       "from auth_user u where %s) ",
                       now, win, n, quadra_buf_take(&w, A_));
}

static const char *role_where(call *c, quadra_params *pr) {
  const char *rl = qp(c, "role");
  return rl && *rl ? quadra_printf(&c->x->a, "%s = any(roles)", quadra_param(pr, rl)) : "true";
}

static qj *h_users(call *c) {
  quadra_ctx *x = c->x;
  admin_only(c);
  if (!strcmp(c->r->method, "POST")) {
    qj *u = quadra_auth_create(x, body(c), S(c->p, "id"));
    c->audit_target = S(u, "id");
    c->audit_detail = quadra_printf(A_, "kind: %s; roles: %s; groups: %s", S(u, "kind"), quadra_pg_array(A_, qj_get(u, "roles")), quadra_pg_array(A_, qj_get(u, "groups")));
    c->status = 201;
    return quadra_auth_user_view(x, u, -1);
  }
  const char *st = qp(c, "state") ? qp(c, "state") : "", *sw;
  if (!*st) sw = "true";
  else if (!strcmp(st, "active")) sw = "not disabled and not locked";
  else if (!strcmp(st, "locked")) sw = "not disabled and locked";
  else if (!strcmp(st, "disabled")) sw = "disabled";
  else quadra_raise(x, 400, "state must be active, locked or disabled");
  paging g = paging_of(c);
  quadra_params p1 = {.a = A_}, p2 = {.a = A_}, p3 = {.a = A_};
  const char *b1 = users_base(c, &p1);
  qj *cs = qj_at(quadra_qp(x,
                           quadra_printf(A_,
                                         "%sselect count(*) as n_all, count(*) filter (where not disabled and not locked) as active, count(*) filter (where not disabled and "
                                         "locked) as locked, count(*) filter (where disabled) as disabled from b where %s",
                                         b1, role_where(c, &p1)),
                           &p1),
                 0);
  const char *b2 = users_base(c, &p2);
  qj *rc = quadra_qp(x, quadra_printf(A_, "%sselect r, count(*) as n from b, unnest(b.roles) r where %s group by r order by r", b2, sw), &p2);
  const char *b3 = users_base(c, &p3);
  const char *rw = role_where(c, &p3);
  const char *lim = quadra_param(&p3, quadra_i(x, g.size)), *off = quadra_param(&p3, quadra_i(x, g.off));
  qj *rows = quadra_qp(x, quadra_printf(A_, "%sselect * from b where %s and %s order by id limit %s::bigint offset %s::bigint", b3, sw, rw, lim, off), &p3), *u;
  qj *ids = qj_arr(A_), *sess = obj(x), *r;
  QJ_EACH(i, u, rows) qj_push(ids, qj_get(u, "id"));
  if (ids->n) {
    quadra_params p4 = {.a = A_};
    const char *ia = quadra_param(&p4, quadra_pg_array(A_, ids));
    const char *live = quadra_auth_live_sql(x, &p4);
    qj *sr = quadra_qp(x, quadra_printf(A_, "select user_id, count(*) as n from auth_session where user_id = any(%s::text[]) and %s group by user_id", ia, live), &p4);
    QJ_EACH(i, r, sr) qj_set(sess, S(r, "user_id"), qj_get(r, "n"));
  }
  qj *items = qj_arr(A_);
  QJ_EACH(i, u, rows) {
    qj *v = quadra_auth_user_view(x, u, qj_gb(u, "locked"));
    qj_set(v, "sessions", qj_get(sess, S(u, "id")) ? qj_get(sess, S(u, "id")) : qj_int(A_, 0));
    qj_push(items, v);
  }
  qj *counts = obj(x), *roles = obj(x);
  qj_set(counts, "all", qj_get(cs, "n_all"));
  qj_set(counts, "active", qj_get(cs, "active"));
  qj_set(counts, "locked", qj_get(cs, "locked"));
  qj_set(counts, "disabled", qj_get(cs, "disabled"));
  QJ_EACH(i, r, rc) qj_set(roles, S(r, "r"), qj_get(r, "n"));
  qj *o = obj(x);
  paged(x, o, g, qj_gi(cs, *st ? st : "n_all", 0), items);
  qj_set(o, "counts", counts);
  qj_set(o, "roles", roles);
  return o;
}

static qj *list_sessions(call *c, const char *uid) {
  quadra_ctx *x = c->x;
  paging g = paging_of(c);
  long long total;
  qj *items = quadra_auth_sessions(x, uid, qj_gs(c->p, "_session"), g.size, g.off, &total), *o = obj(x);
  paged(x, o, g, total, items);
  return o;
}

static qj *ended(call *c, long long n) {
  quadra_ctx *x = c->x;
  qj *o = obj(x);
  qj_set(o, "ok", qj_bool(A_, 1));
  qj_set(o, "ended", qj_int(A_, n));
  c->audit_detail = quadra_printf(A_, "sessions ended: %lld", n);
  return o;
}

static qj *h_me_sessions(call *c) {
  quadra_ctx *x = c->x;
  int user = qj_gb(c->p, "_user");
  if (!strcmp(c->r->method, "DELETE")) {
    if (!user) quadra_raise(x, 400, "this identity has no user account");
    c->audit_target = S(c->p, "id");
    return ended(c, quadra_auth_end_sessions(x, S(c->p, "id"), qj_gs(c->p, "_session")));
  }
  if (!user) {
    qj *o = obj(x), *items = qj_arr(A_);
    if (!strcmp(S(c->p, "_via"), "fixture")) {
      qj *s = obj(x);
      const char *now = quadra_now(x);
      qj_set(s, "id", qj_str(A_, ""));
      qj_set(s, "user", qj_get(c->p, "id"));
      qj_set(s, "created", qj_str(A_, now));
      qj_set(s, "seen", qj_str(A_, now));
      qj_set(s, "expires", qj_null(A_));
      qj_set(s, "ip", qj_str(A_, quadra_req_peer(c->r)));
      qj_set(s, "user_agent", qj_str(A_, quadra_auth_agent(x, quadra_req_header(c->r, "user-agent"))));
      qj_set(s, "current", qj_bool(A_, 1));
      qj_push(items, s);
    }
    paged(x, o, (paging){1, 50, 0}, qj_len(items), items);
    return o;
  }
  return list_sessions(c, S(c->p, "id"));
}

static qj *h_user_sessions(call *c) {
  quadra_ctx *x = c->x;
  int self = !strcmp(c->id, S(c->p, "id"));
  if (!strcmp(c->r->method, "DELETE")) {
    admin_only(c);
    quadra_auth_get(x, c->id);
    return ended(c, quadra_auth_end_sessions(x, c->id, self ? qj_gs(c->p, "_session") : 0));
  }
  if (!self) admin_only(c);
  quadra_auth_get(x, c->id);
  return list_sessions(c, c->id);
}

static qj *h_session_end(call *c) {
  quadra_ctx *x = c->x;
  c->audit_target = quadra_printf(A_, "session:%s", c->id);
  const char *h;
  const char *owner = quadra_auth_end_session(x, c->id, quadra_cfg_can(CFG, c->p, "users") ? 0 : S(c->p, "id"), &h);
  c->audit_detail = quadra_printf(A_, "user: %s", owner);
  int cur = qj_gs(c->p, "_session") && !strcmp(h, qj_gs(c->p, "_session"));
  if (cur) c->headers = clear_hdr(QUADRA_SESSION_COOKIE);
  qj *o = obj(x);
  qj_set(o, "ok", qj_bool(A_, 1));
  qj_set(o, "current", qj_bool(A_, cur));
  return o;
}

static qj *h_user_unlock(call *c) {
  quadra_ctx *x = c->x;
  admin_only(c);
  quadra_auth_unlock(x, c->id);
  return quadra_auth_user_view(x, quadra_auth_get(x, c->id), quadra_auth_locked(x, c->id, ""));
}

static qj *h_auth_mode(call *c) {
  quadra_ctx *x = c->x;
  admin_only(c);
  qj *b = body(c), *mv = qj_get(b, "mode");
  c->audit_target = qj_is(mv, QJ_STR) ? qj_s(mv) : "";
  const char *was;
  long long n;
  qj *u = quadra_auth_set_mode(x, mv, qj_get(b, "admin"), S(c->p, "id"), &was, &n);
  const char *m = qj_s(mv);
  c->audit_detail = quadra_printf(A_, "mode: %s -> %s%s%s%s", was, m, u ? "; first admin: " : "", u ? S(u, "id") : "",
                                  n ? quadra_printf(A_, "; sessions ended: %lld", n) : "");
  qj *o = obj(x);
  qj_set(o, "ok", qj_bool(A_, 1));
  qj_set(o, "mode", qj_str(A_, m));
  qj_set(o, "source", qj_str(A_, x->au.source));
  qj_set(o, "sessions_ended", qj_int(A_, n));
  if (u) {
    const char *tok;
    qj *p = quadra_auth_open_session(x, u, quadra_req_peer(c->r), ua(c), &tok);
    qj_set(o, "person", person_view(x, p));
    qj_set(o, "csrf", qj_str(A_, quadra_auth_csrf_for(A_, tok)));
    c->headers = quadra_printf(A_, "%s%s", cookie_hdr(c, QUADRA_SESSION_COOKIE, tok, x->au.max_s), clear_hdr(QUADRA_FIXTURE_COOKIE));
  } else if (!strcmp(m, "none"))
    c->headers = clear_hdr(QUADRA_SESSION_COOKIE);
  return o;
}

static qj *h_auth_policy(call *c) {
  quadra_ctx *x = c->x;
  admin_only(c);
  const char *detail;
  qj *pol = quadra_auth_set_policy(x, body(c), &detail), *o = obj(x);
  c->audit_detail = detail;
  qj_set(o, "policy", pol);
  return o;
}

static qj *h_user(call *c) {
  quadra_ctx *x = c->x;
  if (!strcmp(c->r->method, "PATCH")) {
    admin_only(c);
    const char *detail;
    qj *u = quadra_auth_update(x, c->id, body(c), &detail);
    c->audit_detail = detail;
    return quadra_auth_user_view(x, u, quadra_auth_locked(x, c->id, ""));
  }
  if (strcmp(c->id, S(c->p, "id"))) admin_only(c);
  qj *u = quadra_auth_get(x, c->id);
  return quadra_auth_user_view(x, u, quadra_auth_locked(x, c->id, ""));
}

static qj *h_user_password(call *c) {
  quadra_ctx *x = c->x;
  admin_only(c);
  quadra_auth_set_password(x, c->id, qj_get(body(c), "password"), 0);
  qj *o = obj(x);
  qj_set(o, "ok", qj_bool(A_, 1));
  return o;
}

static qj *h_tokens(call *c) {
  quadra_ctx *x = c->x;
  if (!strcmp(c->r->method, "POST")) {
    qj *b = body(c), *ov = qj_get(b, "user");
    if (qj_truthy(ov) && !qj_is(ov, QJ_STR)) quadra_raise(x, 400, "user must be a user id");
    const char *owner = qj_truthy(ov) ? qj_s(ov) : S(c->p, "id");
    int self = !strcmp(owner, S(c->p, "id"));
    if (!self) admin_only(c);
    qj *u = quadra_auth_get(x, owner);
    if (qj_gb(u, "disabled")) quadra_raise(x, 409, "user %s is disabled", owner);
    qj *have = qj_get(u, "roles"), *limit = qj_arr(A_), *r;
    if (!self) limit = have;
    else
      QJ_EACH(i, r, quadra_auth_roles_of(x, c->p)) if (qj_has_str(have, qj_s(r))) qj_push(limit, r);
    qj *want = qj_get(b, "roles");
    if (!want || want->t == QJ_NULL) {
      want = qj_arr(A_);
      QJ_EACH(i, r, limit) if (strcmp(qj_s(r), QUADRA_ADMIN_ROLE)) qj_push(want, r);
    }
    int okl = qj_is(want, QJ_ARR);
    QJ_EACH(i, r, want) if (!qj_is(r, QJ_STR)) okl = 0;
    if (!okl) quadra_raise(x, 400, "roles must be a list of role names");
    QJ_EACH(i, r, want) if (!qj_has_str(limit, qj_s(r))) {
      if (!qj_has_str(have, qj_s(r))) quadra_raise(x, 403, "role %s is not held by %s", qj_s(r), owner);
      quadra_raise(x, 403, "role %s is outside this sign-in's roles", qj_s(r));
    }
    qj *uq = qj_arr(A_);
    QJ_EACH(i, r, want) if (!qj_has_str(uq, qj_s(r))) qj_push(uq, r);
    const char *tok;
    qj *t = quadra_auth_issue_token(x, owner, qj_get(b, "name"), uq, qj_get(b, "expires_days"), S(c->p, "id"), &tok);
    c->audit_target = quadra_printf(A_, "token:%lld", qj_gi(t, "id", 0));
    c->audit_detail = quadra_printf(A_, "user: %s; roles: %s", owner, quadra_pg_array(A_, qj_get(t, "roles")));
    qj *o = quadra_auth_token_view(x, t);
    qj_set(o, "token", qj_str(A_, tok));
    c->status = 201;
    return o;
  }
  const char *uid = qp(c, "user") && *qp(c, "user") ? qp(c, "user") : S(c->p, "id");
  if (strcmp(uid, S(c->p, "id"))) admin_only(c);
  const char *q = qp(c, "q"), *st = qp(c, "state"), *now = quadra_now(x);
  if (st && *st && strcmp(st, "active") && strcmp(st, "expired") && strcmp(st, "revoked")) quadra_raise(x, 400, "state must be active, expired or revoked");
  quadra_params cp = {.a = A_}, rp = {.a = A_};
  const char *cw = quadra_printf(A_, "user_id = %s", quadra_param(&cp, uid)), *rw = quadra_printf(A_, "user_id = %s", quadra_param(&rp, uid));
  if (q && *q) {
    cw = quadra_printf(A_, "%s and strpos(lower(name), lower(%s)) > 0", cw, quadra_param(&cp, q));
    rw = quadra_printf(A_, "%s and strpos(lower(name), lower(%s)) > 0", rw, quadra_param(&rp, q));
  }
  const char *cn_ = quadra_param(&cp, now);
  qj *cn = qj_at(quadra_qp(x, quadra_printf(A_, "select count(*) filter (where revoked is null and (expires is null or expires > %s::timestamptz)) as active, count(*) filter (where revoked is null and expires <= %s::timestamptz) as expired, count(*) filter (where revoked is not null) as revoked, count(*) as n from auth_token where %s", cn_, cn_, cw), &cp), 0);
  if (st && !strcmp(st, "active")) rw = quadra_printf(A_, "%s and revoked is null and (expires is null or expires > %s::timestamptz)", rw, quadra_param(&rp, now));
  else if (st && !strcmp(st, "expired")) rw = quadra_printf(A_, "%s and revoked is null and expires <= %s::timestamptz", rw, quadra_param(&rp, now));
  else if (st && !strcmp(st, "revoked")) rw = quadra_printf(A_, "%s and revoked is not null", rw);
  paging g = paging_of(c);
  long long total = qj_gi(cn, !st || !*st ? "n" : st, 0);
  const char *lim = quadra_param(&rp, quadra_i(x, g.size)), *off = quadra_param(&rp, quadra_i(x, g.off));
  qj *rows = quadra_qp(x, quadra_printf(A_, "select * from auth_token where %s order by id desc limit %s::bigint offset %s::bigint", rw, lim, off), &rp), *t, *items = qj_arr(A_);
  QJ_EACH(i, t, rows) qj_push(items, quadra_auth_token_view(x, t));
  qj *o = obj(x), *counts = obj(x);
  qj_set(counts, "active", qj_int(A_, qj_gi(cn, "active", 0)));
  qj_set(counts, "expired", qj_int(A_, qj_gi(cn, "expired", 0)));
  qj_set(counts, "revoked", qj_int(A_, qj_gi(cn, "revoked", 0)));
  qj_set(counts, "all", qj_int(A_, qj_gi(cn, "n", 0)));
  paged(x, o, g, total, items);
  qj_set(o, "counts", counts);
  return o;
}

static qj *h_token_revoke(call *c) {
  quadra_ctx *x = c->x;
  if (!quadra_is_int(c->id) || c->id[0] == '-') quadra_raise(x, 404, "unknown token %s", c->id);
  qj *t = Q1(x, "select * from auth_token where id = $1::bigint", c->id);
  if (!t) quadra_raise(x, 404, "unknown token %s", c->id);
  if (strcmp(S(t, "user_id"), S(c->p, "id"))) admin_only(c);
  if (!qj_truthy(qj_get(t, "revoked"))) t = Q1(x, "update auth_token set revoked = $1::timestamptz where id = $2::bigint returning *", quadra_now(x), c->id);
  c->audit_target = quadra_printf(A_, "token:%s", c->id);
  return quadra_auth_token_view(x, t);
}

typedef struct {
  const char *method, *path;
  api_fn fn;
  int auth;
  const char *action;
} route;

static qj *h_gv_node(call *c) { return quadra_gv_node(c->x, qp(c, "iri"), c->p, ver(c), lst(c, "ex")); }

static qj *h_gv_nb(call *c) {
  if (!qp(c, "iri")) quadra_raise(c->x, 400, "'iri'");
  quadra_gv_nb_opts o = {.iri = qp(c, "iri"), .p = qp(c, "p"), .dir = qp(c, "dir"), .sort = qp(c, "sort"), .text = qp(c, "text"), .ex = lst(c, "ex"),
                         .cls_off = lst(c, "cls_off"), .cls_on = lst(c, "cls_on"), .cls_inv = qint(c, "cls_inv", 0) != 0, .gr_off = lst(c, "gr_off"), .pred_off = lst(c, "pred_off"), .off = qint(c, "off", 0), .size = qint(c, "size", 20)};
  return quadra_gv_nb(c->x, &o, c->p, ver(c));
}

static qj *h_gv_uses(call *c) {
  if (!qp(c, "iri")) quadra_raise(c->x, 400, "'iri'");
  return quadra_gv_uses(c->x, qp(c, "iri"), qp(c, "text"), qint(c, "off", 0), qint(c, "size", 25), c->p, ver(c));
}

static qj *h_gv_classes(call *c) { return quadra_gv_classes(c->x, qp(c, "text"), qp(c, "sort"), qint(c, "off", 0), qint(c, "size", 20), c->p, ver(c)); }

static qj *h_gv_reach(call *c) {
  if (!qp(c, "iri")) quadra_raise(c->x, 400, "'iri'");
  return quadra_gv_reach(c->x, qp(c, "iri"), (int)clamp(qint(c, "hops", 2), 1, 3), c->p, ver(c));
}

static qj *h_gv_schema(call *c) {
  if (!qp(c, "iri")) quadra_raise(c->x, 400, "'iri'");
  return quadra_gv_schema(c->x, qp(c, "iri"), c->p, ver(c));
}

static qj *h_gv_insts(call *c) {
  if (!qp(c, "iri")) quadra_raise(c->x, 400, "'iri'");
  return quadra_gv_insts(c->x, qp(c, "iri"), qp(c, "text"), qp(c, "sort"), lst(c, "f"), qint(c, "off", 0), qint(c, "size", 50), c->p, ver(c));
}

static qj *h_gv_facet(call *c) {
  if (!qp(c, "iri")) quadra_raise(c->x, 400, "'iri'");
  return quadra_gv_facet(c->x, qp(c, "iri"), qp(c, "p"), qp(c, "text"), qint(c, "off", 0), qint(c, "size", 20), c->p, ver(c));
}

static const route ROUTES[] = {
    {"GET", "/api/session", h_session, 1, 0},
    {"GET", "/api/login/fixtures", h_fixtures, 0, 0},
    {"GET", "/api/auth", h_auth, 0, 0},
    {"POST", "/api/auth/mode", h_auth_mode, 1, "auth.mode"},
    {"PATCH", "/api/auth/policy", h_auth_policy, 1, "auth.policy"},
    {"GET", "/api/me/sessions", h_me_sessions, 1, 0},
    {"DELETE", "/api/me/sessions", h_me_sessions, 1, "auth.sessions"},
    {"DELETE", "/api/sessions/{id}", h_session_end, 1, "session.revoke"},
    {"POST", "/api/login", h_login, 0, 0},
    {"POST", "/api/setup", h_setup, 0, 0},
    {"POST", "/api/logout", h_logout, 0, 0},
    {"GET", "/api/me", h_me, 1, 0},
    {"POST", "/api/me/password", h_me_password, 1, "auth.password"},
    {"GET", "/api/roles", h_roles, 1, 0},
    {"GET", "/api/users", h_users, 1, 0},
    {"POST", "/api/users", h_users, 1, "user.create"},
    {"GET", "/api/users/{id}", h_user, 1, 0},
    {"PATCH", "/api/users/{id}", h_user, 1, "user.update"},
    {"POST", "/api/users/{id}/password", h_user_password, 1, "user.password"},
    {"POST", "/api/users/{id}/unlock", h_user_unlock, 1, "user.unlock"},
    {"GET", "/api/users/{id}/sessions", h_user_sessions, 1, 0},
    {"DELETE", "/api/users/{id}/sessions", h_user_sessions, 1, "user.sessions"},
    {"GET", "/api/tokens", h_tokens, 1, 0},
    {"POST", "/api/tokens", h_tokens, 1, "token.issue"},
    {"DELETE", "/api/tokens/{id}", h_token_revoke, 1, "token.revoke"},
    {"GET", "/api/search", h_search, 1, 0},
    {"GET", "/api/similar", h_similar, 1, 0},
    {"GET", "/api/terms", h_term, 1, 0},
    {"GET", "/api/terms/facts", h_facts, 1, 0},
    {"GET", "/api/terms/history", h_history, 1, 0},
    {"GET", "/api/terms/preview", h_preview, 1, 0},
    {"GET", "/api/terms/changesets", h_term_changesets, 1, 0},
    {"GET", "/api/terms/consumers", h_term_consumers, 1, 0},
    {"GET", "/api/terms/thread", h_term_thread, 1, 0},
    {"GET", "/api/terms/count", h_term_count, 1, 0},
    {"GET", "/api/resolve", h_resolve, 1, 0},
    {"GET", "/api/impact", h_impact, 1, 0},
    {"GET", "/api/schema", h_schema, 1, 0},
    {"POST", "/api/query", h_ui_query, 1, 0},
    {"GET", "/api/graph/node", h_gv_node, 1, 0},
    {"GET", "/api/graph/nb", h_gv_nb, 1, 0},
    {"GET", "/api/graph/reach", h_gv_reach, 1, 0},
    {"GET", "/api/graph/classes", h_gv_classes, 1, 0},
    {"GET", "/api/graph/uses", h_gv_uses, 1, 0},
    {"GET", "/api/graph/schema", h_gv_schema, 1, 0},
    {"GET", "/api/graph/insts", h_gv_insts, 1, 0},
    {"GET", "/api/graph/facet", h_gv_facet, 1, 0},
    {"POST", "/api/query/cancel", h_ui_query_cancel, 1, 0},
    {"POST", "/api/query/catalog", h_cnt_catalog, 1, 0},
    {"POST", "/api/query/explain", h_explain, 1, 0},
    {"GET", "/api/vectors", h_vectors, 1, "vectors"},
    {"POST", "/api/vectors", h_vectors, 1, "vectors"},
    {"DELETE", "/api/vectors", h_vectors, 1, "vectors"},
    {"GET", "/api/admin/engines", h_engines, 1, 0},
    {"POST", "/api/typed-query", h_typed, 1, "query"},
    {"GET", "/api/changesets", h_cs_list, 1, 0},
    {"POST", "/api/changesets", h_cs_propose, 1, "propose"},
    {"GET", "/api/changesets/counts", h_cs_counts, 1, 0},
    {"POST", "/api/validate", h_validate, 1, "validate"},
    {"GET", "/api/changesets/{id}", h_cs_get, 1, 0},
    {"POST", "/api/changesets/{id}/{act}", h_cs_action, 1, "changeset"},
    {"POST", "/api/artifacts", h_upload, 1, "artifact"},
    {"POST", "/api/load", h_load, 1, "load"},
    {"GET", "/api/artifacts/{sha}", h_artifact, 1, 0},
    {"GET", "/api/versions", h_versions, 1, 0},
    {"GET", "/api/versions/head", h_head, 1, 0},
    {"GET", "/api/diff", h_diff, 1, 0},
    {"GET", "/api/imports", h_imports, 1, 0},
    {"GET", "/api/imports/rows", h_import_rows, 1, 0},
    {"GET", "/api/diff/count", h_diff_count, 1, 0},
    {"POST", "/api/releases", h_release, 1, "release"},
    {"GET", "/api/deprecations", h_deprecations, 1, 0},
    {"GET", "/api/audit", h_audit, 1, 0},
    {"GET", "/api/workspaces", h_workspaces, 1, 0},
    {"POST", "/api/workspaces", h_workspaces, 1, 0},
    {"GET", "/api/rules", h_rules, 1, 0},
    {"GET", "/api/rules/{id}", h_rule_get, 1, 0},
    {"GET", "/api/config", h_config, 1, 0},
    {"GET", "/api/ontology", h_ontology, 1, 0},
    {"POST", "/api/ontology/check", h_ontology_check, 1, "ontology.check"},
    {"GET", "/api/graphs", h_graphs, 1, 0},
    {"GET", "/api/graphs/validity", h_validity, 1, 0},
    {"POST", "/api/graphs/validity", h_validity, 1, "graph.validity"},
    {"GET", "/api/catalog", h_catalog, 1, 0},
    {"GET", "/api/comments", h_comments, 1, 0},
    {"POST", "/api/comments", h_comments, 1, 0},
    {"POST", "/api/watch", h_watch, 1, 0},
    {"GET", "/api/queries", h_queries, 1, 0},
    {"POST", "/api/queries", h_queries, 1, 0},
    {"GET", "/api/events", h_events, 1, 0},
    {"GET", "/api/embeddings", h_embeddings, 1, 0},
    {"POST", "/api/admin/embed", h_admin_embed, 1, "embed"},
    {"POST", "/api/admin/clock", h_admin_clock, 1, 0},
    {"POST", "/api/admin/ix", h_admin_ix, 1, 0},
    {"GET", "/api/index/status", h_index_status, 1, 0},
    {"POST", "/api/admin/reset", h_admin_reset, 1, "reset"},
    {"POST", "/api/admin/mark", h_admin_mark, 1, 0},
    {"POST", "/api/admin/migrate", h_admin_migrate, 1, "migrate"},
    {0, 0, 0, 0, 0}};

static int match(const char *pat, const char *path, call *c, quadra_arena *a) {
  const char *p = pat, *s = path;
  while (*p && *s) {
    if (*p == '{') {
      const char *e = strchr(p, '}');
      const char *se = strchr(s, '/');
      if (!se) se = s + strlen(s);
      if (se == s) return 0;
      char *v = quadra_strndup(a, s, (size_t)(se - s));
      if (!strncmp(p, "{id}", 4)) c->id = v;
      else if (!strncmp(p, "{act}", 5)) c->act = v;
      else c->sha = v;
      p = e + 1;
      s = se;
      continue;
    }
    if (*p != *s) return 0;
    p++;
    s++;
  }
  return !*p && !*s;
}

static void send_json(call *c, int status, const qj *v) {
  quadra_ctx *x = c->x;
  quadra_buf h = {0};
  if (c->headers) quadra_buf_put(&h, c->headers);
  quadra_resp_json(c->r, status, v, h.p);
  quadra_buf_free(&h);
  (void)x;
}

static void send_err(call *c, int status, const char *msg, const qj *extra) {
  quadra_ctx *x = c->x;
  qj *o = obj(x);
  qj_set(o, "error", qj_str(A_, msg));
  for (int i = 0; extra && extra->t == QJ_OBJ && i < extra->n; i++)
    if (strcmp(extra->k[i], "error")) qj_set(o, extra->k[i], extra->v[i]);
  send_json(c, status, o);
}

static const char *audit_target(call *c, const char *action, const char **act) {
  *act = action;
  quadra_ctx *x = c->x;
  if (action && !strcmp(action, "changeset")) *act = quadra_printf(A_, "changeset.%s", c->act ? c->act : "");
  if (c->audit_target) return c->audit_target;
  const char *t = c->id ? c->id : "";
  if (action && quadra_starts(action, "token.")) return *t ? quadra_printf(A_, "token:%s", t) : "";
  if (*t && quadra_is_int(t) && !(action && quadra_starts(action, "user."))) t = quadra_printf(A_, "CS-%s", t);
  return t;
}

static void sparql_ep(call *c) {
  quadra_ctx *x = c->x;
  int ust;
  const char *csrf;
  qj *volatile p = 0;
  const char *volatile u = 0;
  jmp_buf jb, *old = x->jb;
  if (setjmp(jb)) {
    x->jb = old;
    char msg[512];
    snprintf(msg, sizeof msg, "%s", x->err.msg);
    qj *extra = x->err.extra;
    int st = x->err.status >= 400 && x->err.status < 600 ? x->err.status : 400;
    quadra_rollback(x);
    if (u) audit_quiet(x, p, "sparql", "", "rejected", msg, 0);
    if (!c->r->started) send_err(c, st, msg, extra);
    return;
  }
  x->jb = &jb;
  p = who(x, c->r, &ust, &csrf);
  if (!p) {
    x->jb = old;
    send_err(c, ust, unauth_msg(ust), 0);
    return;
  }
  c->p = p;
  const char *ct = quadra_req_header(c->r, "content-type");
  if (!ct) ct = "";
  const char *q = 0;
  if (!strcmp(c->r->method, "GET")) q = qp(c, "query");
  else {
    quadra_err e = {0};
    if (quadra_req_body(c->r, A_, &e)) quadra_raise(x, e.status, "%s", e.msg);
    if (quadra_starts(ct, "application/sparql-query")) q = c->r->body;
    else if (quadra_starts(ct, "application/sparql-update")) u = c->r->body;
    else {
      qj *f = quadra_parse_query(A_, c->r->body ? c->r->body : "", c->r->body_len);
      q = qj_s(qj_at(qj_get(f, "query"), 0));
      u = qj_s(qj_at(qj_get(f, "update"), 0));
    }
  }
  if (u) {
    qj *params = obj(x), *meta = obj(x);
    qj_set(params, "update", qj_str(A_, u));
    qj_set(meta, "model", qj_get(p, "_model"));
    qj_set(meta, "prompt_hash", qj_get(p, "_prompt_hash"));
    qj *cs = quadra_cs_propose(x, "sparqlUpdate", params, p, qp(c, "title"), "", 0, 0, meta);
    audit(x, p, "sparqlUpdate", S(cs, "ref"), "ok", "", 0);
    qj *o = obj(x);
    qj_set(o, "changeset", qj_get(cs, "ref"));
    qj_set(o, "id", qj_get(cs, "id"));
    qj_set(o, "status", qj_get(cs, "status"));
    qj_set(o, "edits", qj_slice(A_, qj_get(cs, "edits"), 0, 500));
    qj_set(o, "adds", qj_get(cs, "adds"));
    qj_set(o, "retires", qj_get(cs, "retires"));
    qj_set(o, "checks", qj_get(cs, "checks"));
    c->headers = quadra_printf(A_, "Location: /api/changesets/%lld\r\n", qj_gi(cs, "id", 0));
    send_json(c, 202, o);
    x->jb = old;
    return;
  }
  if (!q || !*q) quadra_raise(x, 400, "query or update required");
  long long v = ver(c);
  const char *accept = quadra_req_header(c->r, "accept");
  if (!accept || !*accept) accept = qp(c, "format") ? qp(c, "format") : "";
  if (quadra_stream_accept(accept)) {
    quadra_sparql_stream(x, c->r, q, p, v, accept);
    x->jb = old;
    return;
  }
  qj *r = quadra_app_query(x, q, p, v, 0, 0);
  size_t n;
  const char *mt;
  const char *b = quadra_sparql_format(x, r, accept, &n, &mt);
  quadra_resp_send(c->r, 200, mt, qj_gb(r, "truncated") ? "X-Onto-Truncated: 1\r\n" : "X-Onto-Truncated: 0\r\n", b, n);
  x->jb = old;
}

static void serve_static(call *c, const char *name, int index) {
  const quadra_asset *a = quadra_asset_get(name);
  if (!a) {
    quadra_resp_send(c->r, 404, "text/plain", 0, "Not Found", 9);
    return;
  }
  const char *mt = mime_of(name);
  quadra_req *r = c->r;
  const char *inm = quadra_req_header(r, "if-none-match");
  int pinned = !index && quadra_req_param(r, "v");
  int z = a->gz && quadra_gzip_ok(quadra_req_header(r, "accept-encoding"));
  const char *h = quadra_printf(&c->x->a, "ETag: %s\r\nCache-Control: %s\r\n%s%s", a->etag, pinned ? "public, max-age=31536000, immutable" : "no-cache",
                                a->gz ? "Vary: Accept-Encoding\r\n" : "", z ? "Content-Encoding: gzip\r\n" : "");
  if (inm && strstr(inm, a->etag)) {
    quadra_resp_send(r, 304, 0, h, 0, 0);
    return;
  }
  quadra_resp_send(r, 200, mt ? mt : "application/octet-stream", h, z ? a->gz : a->data, z ? a->gz_len : a->len);
}

static const char *const ETAG_ROUTES[] = {"/api/search",     "/api/terms",       "/api/terms/facts", "/api/terms/history", "/api/terms/preview", "/api/terms/count",
                                          "/api/resolve",    "/api/impact",      "/api/schema",      "/api/diff",          "/api/diff/count",    "/api/versions",
                                          "/api/graph/node", "/api/graph/nb",    "/api/graph/reach", "/api/graph/classes", "/api/graph/uses",    "/api/graph/schema", "/api/graph/insts", "/api/graph/facet", 0};

static const char *const READ_POSTS[] = {"/api/query", "/api/query/cancel", "/api/query/catalog", "/api/query/explain", "/api/typed-query", "/api/login", 0};

static int in_list(const char *const *l, const char *path) {
  for (int i = 0; l[i]; i++)
    if (!strcmp(l[i], path)) return 1;
  return 0;
}

static void bump_gen(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  app->data_gen++;
  pthread_mutex_unlock(&app->mu);
}

static const char *etag_of(call *c) {
  quadra_ctx *x = c->x;
  quadra_req *r = c->r;
  if ((strcmp(r->method, "GET") && !r->head_only) || !in_list(ETAG_ROUTES, r->path)) return 0;
  const char *st = quadra_i(x, quadra_head_fast(x));
  quadra_app *app = x->app;
  pthread_mutex_lock(&app->mu);
  long long gen = app->data_gen * 1000003 + app->ev_seq * 1009 + app->head_seq, ixv = app->ix.version, ixp = app->ix.passes;
  int ixr = app->ix.running;
  pthread_mutex_unlock(&app->mu);
  const char *asof = quadra_req_header(r, "x-quadra-asof"), *hide = quadra_req_header(r, "x-quadra-hide");
  quadra_buf k = {0};
  quadra_buf_printf(&k, "%lld%c%s%c%lld%c%lld%c%lld%c%d%c%s%c%s%c%s%c%s", app->boot_us, 0, st, 0, gen, 0, ixv, 0, ixp, 0, ixr, 0, c->p ? S(c->p, "id") : "", 0,
                    asof ? asof : "", 0, hide ? hide : "", 0, r->target);
  char h[65];
  quadra_sha256_hex(k.p, k.n, h);
  quadra_buf_free(&k);
  return quadra_printf(A_, "W/\"%.32s\"", h);
}

static const route *find_route(call *c, const char *path, int *partial) {
  quadra_ctx *x = c->x;
  quadra_req *r = c->r;
  for (const route *rt = ROUTES; rt->method; rt++) {
    call t = *c;
    if (!match(rt->path, path, &t, A_)) continue;
    *partial = 1;
    if (strcmp(rt->method, r->method) && !(r->head_only && !strcmp(rt->method, "GET"))) continue;
    *c = t;
    return rt;
  }
  return 0;
}

static void run_route(call *c, const route *hit) {
  quadra_ctx *x = c->x;
  quadra_req *r = c->r;
  qj *volatile p = 0;
  jmp_buf jb;
  x->jb = &jb;
  if (setjmp(jb)) {
    char msg[512];
    snprintf(msg, sizeof msg, "%s", x->err.msg);
    qj *extra = x->err.extra;
    int st = x->err.status >= 400 && x->err.status < 600 ? x->err.status : 500;
    if (x->holds_apply) {
      x->holds_apply = 1;
      quadra_unlock_apply(x);
    }
    quadra_rollback(x);
    if (hit->action) {
      const char *act, *t = audit_target(c, hit->action, &act);
      const char *rule = 0;
      qj *rl = qj_get(extra, "rules");
      if (qj_len(rl)) {
        quadra_buf rb = {0};
        qj *v;
        QJ_EACH(i, v, rl) quadra_buf_printf(&rb, "%s%s", i ? "," : "", qj_s(v));
        rule = quadra_buf_take(&rb, A_);
      }
      audit_quiet(x, p, act, t, st >= 500 ? "error" : "rejected", msg, rule);
    }
    x->jb = 0;
    if (!r->started) send_err(c, st, msg, extra);
    return;
  }
  if (hit->auth) {
    int ust;
    p = who(x, r, &ust, &c->csrf);
    if (!p) {
      x->jb = 0;
      send_err(c, ust, unauth_msg(ust), 0);
      return;
    }
  }
  c->p = p;
  const char *tag = etag_of(c);
  if (tag) {
    const char *vh = quadra_printf(A_, "ETag: %s\r\nCache-Control: no-cache\r\nVary: X-Quadra-Asof, X-Quadra-Hide\r\n", tag);
    const char *inm = quadra_req_header(r, "if-none-match");
    if (inm && strstr(inm, tag)) {
      x->jb = 0;
      quadra_resp_send(r, 304, 0, vh, 0, 0);
      return;
    }
    c->headers = c->headers ? quadra_printf(A_, "%s%s", c->headers, vh) : vh;
  }
  qj *out = hit->fn(c);
  if (hit->action) {
    const char *act, *t = audit_target(c, hit->action, &act);
    audit_d(x, p, act, t, "ok", "", c->audit_rule, c->audit_detail);
  }
  x->jb = 0;
  if (!r->started) send_json(c, c->status, out ? out : qj_null(A_));
  if (strcmp(r->method, "GET") && !r->head_only && !in_list(READ_POSTS, r->path)) bump_gen(x->app);
}

void quadra_api_handle(void *ctx, quadra_ctx *x, quadra_req *r) {
  (void)ctx;
  call c;
  memset(&c, 0, sizeof c);
  c.x = x;
  c.r = r;
  c.status = 200;
  r->extra_headers = quadra_printf(A_, "x-onto-now: %s\r\n", quadra_now(x));
  const char *path = r->path;
  if (!strcmp(path, "/sparql")) {
    if (strcmp(r->method, "GET") && strcmp(r->method, "POST")) {
      send_err(&c, 405, "method not allowed", 0);
      return;
    }
    sparql_ep(&c);
    if (strcmp(r->method, "GET")) bump_gen(x->app);
    return;
  }
  if (!strcmp(path, "/mcp")) {
    quadra_mcp_http(x, r);
    if (strcmp(r->method, "GET")) bump_gen(x->app);
    return;
  }
  if (quadra_starts(path, "/web/")) {
    if (strstr(path, "..")) {
      quadra_resp_send(r, 404, "text/plain", 0, "Not Found", 9);
      return;
    }
    serve_static(&c, path + 1, 0);
    return;
  }
  if (!strcmp(path, "/favicon.ico") || !strcmp(path, "/apple-touch-icon.png")) {
    serve_static(&c, quadra_printf(A_, "web%s", path), 0);
    return;
  }
  if (!quadra_starts(path, "/api/") && !quadra_starts(path, "/sparql/")) {
    serve_static(&c, "web/index.html", 1);
    return;
  }
  int partial = 0;
  const route *hit = find_route(&c, path, &partial);
  if (!hit) {
    qj *ex = obj(x);
    qj_set(ex, "path", qj_str(A_, path));
    if (partial && quadra_starts(path, "/api/")) {
      qj_set(ex, "method", qj_str(A_, r->method));
      send_err(&c, 405, "method not allowed", ex);
    } else send_err(&c, 404, "not found", ex);
    return;
  }
  run_route(&c, hit);
}
