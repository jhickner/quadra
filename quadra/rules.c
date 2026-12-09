#include "rules.h"

#include <stdio.h>
#include <string.h>

const char *quadra_rref(quadra_ctx *x, long long id) { return quadra_printf(A_, "R-%03lld", id); }

int quadra_pattern_match(const char *pattern, const char *gk) {
  if (!pattern || !gk) return 0;
  if (!strcmp(pattern, "*")) return 1;
  size_t n = strlen(pattern);
  if (n >= 2 && !strcmp(pattern + n - 2, "/*") && strlen(gk) == n - 2 && !strncmp(gk, pattern, n - 2)) return 1;
  return quadra_fnmatch(pattern, gk);
}

static qj *strs(quadra_ctx *x, const qj *v) { return qj_is(v, QJ_ARR) ? (qj *)v : qj_arr(A_); }

static qj *rule(quadra_ctx *x, const char *name, const char *pattern) {
  qj *r = qj_obj(A_);
  qj_set(r, "name", qj_str(A_, name));
  qj_set(r, "pattern", qj_str(A_, pattern));
  qj_set(r, "change_class", qj_str(A_, "all"));
  qj_set(r, "writer_kinds", qj_arr(A_));
  qj_set(r, "writers", qj_arr(A_));
  qj_set(r, "review_required", qj_bool(A_, 1));
  qj_set(r, "approver_group", qj_null(A_));
  qj_set(r, "quorum", qj_int(A_, 1));
  qj *ch = qj_arr(A_);
  qj_push(ch, qj_str(A_, "shacl"));
  qj_push(ch, qj_str(A_, "rules"));
  qj_set(r, "checks", ch);
  qj_set(r, "predicates", qj_arr(A_));
  qj_set(r, "object_namespaces", qj_arr(A_));
  qj_set(r, "retire_share", qj_null(A_));
  qj_set(r, "agent_approvers", qj_arr(A_));
  return r;
}

static qj *sv(quadra_ctx *x, const char *s) { return s ? qj_str(A_, s) : qj_null(A_); }

void quadra_rules_seed(quadra_ctx *x) {
  quadra_config *c = x->app->cfg;
  qj *out = qj_arr(A_), *r;
  r = rule(x, c->default_rule_name, "*");
  qj_set(r, "approver_group", qj_str(A_, c->board));
  qj_push(out, r);
  for (int i = 0; i < qj_len(c->modules); i++) {
    const char *m = c->modules->k[i];
    qj *mc = c->modules->v[i];
    const char *label = qj_gs(mc, "label") ? qj_gs(mc, "label") : m;
    const char *steward = qj_gs(mc, "steward") ? qj_gs(mc, "steward") : c->board;
    qj *aa = strs(x, qj_get(mc, "agent_approvers"));
    int diff = strcmp(steward, c->board) || aa->n;
    if (quadra_cfg_graph(c, m) && diff) {
      r = rule(x, label, m);
      qj_set(r, "approver_group", qj_str(A_, steward));
      qj_set(r, "agent_approvers", aa);
      qj_push(out, r);
    } else if (qj_gb(mc, "multiple") && diff) {
      r = rule(x, label, quadra_printf(A_, "%s/*", m));
      qj_set(r, "approver_group", qj_str(A_, steward));
      qj_set(r, "agent_approvers", aa);
      qj_push(out, r);
    }
    qj *gs = qj_get(mc, "graphs");
    for (int k = 0; k < qj_len(gs); k++) {
      qj *gc = gs->v[k];
      const char *gst = qj_gs(gc, "steward") ? qj_gs(gc, "steward") : steward;
      qj *ga = qj_truthy(qj_get(gc, "agent_approvers")) ? qj_get(gc, "agent_approvers") : aa;
      if (strcmp(gst, c->board) || qj_len(ga)) {
        r = rule(x, qj_gs(gc, "label") ? qj_gs(gc, "label") : quadra_printf(A_, "%s · %s", label, gs->k[k]), quadra_printf(A_, "%s/%s", m, gs->k[k]));
        qj_set(r, "approver_group", qj_str(A_, gst));
        qj_set(r, "agent_approvers", ga);
        qj_push(out, r);
      }
    }
  }
  for (int i = 0; i < qj_len(c->teams); i++) {
    qj *tc = c->teams->v[i];
    r = rule(x, quadra_printf(A_, "Team namespace %s", c->teams->k[i]), quadra_printf(A_, "team/%s", c->teams->k[i]));
    qj_set(r, "approver_group", sv(x, qj_gs(tc, "owner")));
    qj_set(r, "agent_approvers", strs(x, qj_get(tc, "agent_approvers")));
    qj_push(out, r);
  }
  qj *ar;
  QJ_EACH(i, ar, c->approval_rules) {
    const char *pat = qj_gs(ar, "graph");
    if (!pat) pat = qj_gs(ar, "module") && strcmp(qj_gs(ar, "module"), "*") ? qj_gs(ar, "module") : "*";
    if (strcmp(pat, "*") && !strchr(pat, '/') && qj_truthy(qj_get(qj_get(c->modules, pat), "graphs"))) pat = quadra_printf(A_, "%s/*", pat);
    const char *cls = qj_gs(ar, "class") ? qj_gs(ar, "class") : "all";
    qj *aps = qj_truthy(qj_get(ar, "approvers")) ? qj_get(ar, "approvers") : 0, *g;
    if (!aps) {
      aps = qj_arr(A_);
      qj_push(aps, qj_str(A_, c->board));
    }
    QJ_EACH(k, g, aps) {
      r = rule(x, qj_gs(ar, "name") ? qj_gs(ar, "name") : quadra_printf(A_, "%s · %s", pat, quadra_replace(A_, cls, "_", " ")), pat);
      qj_set(r, "change_class", qj_str(A_, cls));
      qj_set(r, "approver_group", g);
      qj_set(r, "quorum", qj_int(A_, qj_gi(ar, "quorum", 1)));
      qj_set(r, "agent_approvers", strs(x, qj_get(ar, "agent_approvers")));
      qj_push(out, r);
    }
  }
  qj *p;
  QJ_EACH(i, p, c->policies) {
    r = rule(x, qj_gs(p, "name") ? qj_gs(p, "name") : quadra_printf(A_, "%s · no review", qj_gs(p, "graph")), qj_gs(p, "graph"));
    qj_set(r, "review_required", qj_bool(A_, qj_get(p, "review_required") ? qj_truthy(qj_get(p, "review_required")) : 1));
    qj_set(r, "approver_group", sv(x, qj_gs(p, "approver_group")));
    qj_set(r, "writers", strs(x, qj_get(p, "writers")));
    qj_set(r, "writer_kinds", strs(x, qj_get(p, "writer_kinds")));
    qj_set(r, "change_class", qj_str(A_, qj_gs(p, "change_class") ? qj_gs(p, "change_class") : "additive"));
    qj_set(r, "agent_approvers", strs(x, qj_get(p, "agent_approvers")));
    qj_push(out, r);
  }
  for (int i = 0; i < qj_len(c->standing_rules); i++) {
    qj *s = c->standing_rules->v[i], *g;
    QJ_EACH(k, g, qj_get(s, "graphs")) {
      r = rule(x, qj_gs(s, "name") ? qj_gs(s, "name") : c->standing_rules->k[i], qj_s(g));
      qj_set(r, "review_required", qj_bool(A_, 0));
      qj *w = qj_arr(A_);
      if (qj_gs(s, "author")) qj_push(w, qj_get(s, "author"));
      qj_set(r, "writers", w);
      qj_set(r, "predicates", strs(x, qj_get(s, "predicates")));
      qj_set(r, "object_namespaces", strs(x, qj_get(s, "object_namespaces")));
      qj_set(r, "retire_share", qj_get(s, "retire_share_needs_person") ? qj_get(s, "retire_share_needs_person") : qj_null(A_));
      qj_push(out, r);
    }
  }
  qj *rc;
  QJ_EACH(i, rc, c->required_checks) {
    if (qj_truthy(qj_get(rc, "origins"))) continue;
    QJ_EACH(k, r, out) {
      qj *g;
      int hit = 0;
      QJ_EACH(j, g, qj_get(rc, "graphs")) if (quadra_pattern_match(qj_gs(r, "pattern"), qj_s(g))) hit = 1;
      if (hit && !strcmp(qj_gs(r, "change_class"), "all")) {
        qj *ch = qj_copy(A_, qj_get(r, "checks"));
        qj_push(ch, qj_get(rc, "name"));
        qj_set(r, "checks", ch);
      }
    }
  }
  const char *now = quadra_now(x);
  X(x, "insert into approval_rule (name, pattern, change_class, writer_kinds, writers, review_required, approver_group, quorum, checks, predicates, "
       "object_namespaces, retire_share, agent_approvers, origin, created, created_by, updated) "
       "select r->>'name', r->>'pattern', r->>'change_class', array(select jsonb_array_elements_text(r->'writer_kinds')), "
       "array(select jsonb_array_elements_text(r->'writers')), (r->>'review_required')::boolean, r->>'approver_group', (r->>'quorum')::int, "
       "array(select jsonb_array_elements_text(r->'checks')), array(select jsonb_array_elements_text(r->'predicates')), "
       "array(select jsonb_array_elements_text(r->'object_namespaces')), (r->>'retire_share')::real, array(select jsonb_array_elements_text(r->'agent_approvers')), "
       "'config', $2::timestamptz, 'config', $2::timestamptz from jsonb_array_elements($1::jsonb) with ordinality z(r, n) order by n",
    qj_text(A_, out), now);
}

static int any_role_in(const qj *list, const qj *person) {
  qj *rs = qj_get(person, "roles"), *v;
  if (qj_is(rs, QJ_ARR)) {
    QJ_EACH(i, v, rs) if (qj_s(v) && qj_has_str(list, qj_s(v))) return 1;
    return 0;
  }
  const char *role = qj_gs(person, "role");
  return role && qj_has_str(list, role);
}

int quadra_agent_may_decide(const qj *r, const qj *person) {
  qj *al = qj_get(r, "agent_approvers");
  return qj_has_str(al, qj_gs(person, "id")) || any_role_in(al, person) || qj_has_str(al, "*");
}

static int class_ok(const qj *r, const char *cls) {
  const char *cc = qj_gs(r, "change_class");
  if (!strcmp(cc, "all") || !strcmp(cc, cls)) return 1;
  return !strcmp(cc, "breaking") && !strcmp(cls, "clear_or_drop");
}

static int writer_ok(const qj *r, const qj *person, const char *kind) {
  if (qj_len(qj_get(r, "writer_kinds")) && !qj_has_str(qj_get(r, "writer_kinds"), kind)) return 0;
  qj *w = qj_get(r, "writers");
  if (qj_len(w) && !qj_has_str(w, qj_gs(person, "id")) && !any_role_in(w, person)) return 0;
  return 1;
}

static int edits_ok(const qj *r, const qj *edits) {
  qj *preds = qj_get(r, "predicates"), *ons = qj_get(r, "object_namespaces"), *e;
  int rets = 0, n = qj_len(edits);
  quadra_arena t = {0};
  int ok = 1;
  QJ_EACH(i, e, edits) {
    const char *p = qj_s(qj_at(e, 3)), *o = qj_s(qj_at(e, 4));
    if (qj_len(preds) && !qj_has_str(preds, quadra_iri_of(&t, p))) {
      ok = 0;
      break;
    }
    if (qj_len(ons) && o[0] == '<') {
      char *oi = quadra_iri_of(&t, o);
      int hit = 0;
      qj *ns;
      QJ_EACH(k, ns, ons) if (quadra_starts(oi, qj_s(ns))) hit = 1;
      if (!hit) {
        ok = 0;
        break;
      }
    }
    if (!strcmp(qj_s(qj_at(e, 0)), "-")) rets++;
  }
  quadra_arena_reset(&t);
  qj *rs = qj_get(r, "retire_share");
  if (ok && rs && rs->t != QJ_NULL && n && (double)rets / n > qj_d(rs)) ok = 0;
  return ok;
}

static void spec(const qj *r, long long s[4]) {
  const char *p = qj_gs(r, "pattern");
  long long nostar = 0;
  for (const char *c = p; *c; c++)
    if (*c != '*') nostar++;
  s[0] = nostar;
  s[1] = strchr(p, '*') ? 0 : 1;
  s[2] = qj_len(qj_get(r, "writers")) || qj_len(qj_get(r, "writer_kinds")) || qj_len(qj_get(r, "predicates"));
  s[3] = strcmp(qj_gs(r, "change_class"), "all") != 0;
}

static int spec_gt(const qj *a, const qj *b) {
  long long x[4], y[4];
  spec(a, x);
  spec(b, y);
  for (int i = 0; i < 4; i++)
    if (x[i] != y[i]) return x[i] > y[i];
  return 0;
}

static void req_add(quadra_ctx *x, qj *req, const char *group, long long quorum, const char *rref) {
  qj *r = qj_get(req, group);
  if (!r) {
    r = qj_obj(A_);
    qj_set(r, "group", qj_str(A_, group));
    qj_set(r, "label", qj_str(A_, quadra_cfg_group_label(x->app->cfg, group)));
    qj_set(r, "quorum", qj_int(A_, 1));
    qj_set(r, "rules", qj_arr(A_));
    qj_set(req, group, r);
  }
  if (quorum > qj_gi(r, "quorum", 1)) qj_set(r, "quorum", qj_int(A_, quorum));
  if (rref && !qj_has_str(qj_get(r, "rules"), rref)) qj_push(qj_get(r, "rules"), qj_str(A_, rref));
}

qj *quadra_rules_decide(quadra_ctx *x, const qj *rules, const qj *graphs, const char *cls, const qj *person, const qj *edits) {
  quadra_config *c = x->app->cfg;
  const char *kind = quadra_cfg_kind_of(c, person);
  qj *req = qj_obj(A_), *used = qj_arr(A_), *fr = qj_arr(A_), *checks = qj_arr(A_);
  qj *by = qj_obj(A_), *e;
  QJ_EACH(i, e, edits) {
    const char *g = qj_s(qj_at(e, 1));
    qj *gi = g && *g ? quadra_cfg_graph_by_iri(c, quadra_iri_of(A_, g)) : 0;
    const char *k = gi ? qj_gs(gi, "key") : "default";
    if (!qj_get(by, k)) qj_set(by, k, qj_arr(A_));
    qj_push(qj_get(by, k), e);
  }
  qj *gkv;
  QJ_EACH(i, gkv, graphs) {
    const char *gk = qj_s(gkv);
    qj *ge = qj_get(by, gk) ? qj_get(by, gk) : qj_arr(A_), *r;
    qj *best = 0, *extra = qj_arr(A_);
    QJ_EACH(k, r, rules) {
      if (!qj_gb(r, "active") || !quadra_pattern_match(qj_gs(r, "pattern"), gk) || !class_ok(r, cls) || !writer_ok(r, person, kind)) continue;
      if (!qj_gb(r, "review_required") && !edits_ok(r, ge)) continue;
      int base = !strcmp(qj_gs(r, "change_class"), "all") || !qj_gb(r, "review_required");
      if (base) {
        if (!best || spec_gt(r, best)) best = r;
      } else qj_push(extra, r);
    }
    if (!best && !extra->n) {
      qj *g = quadra_cfg_graph(c, gk);
      req_add(x, req, qj_gs(g, "steward") ? qj_gs(g, "steward") : c->board, 1, 0);
      if (!qj_has_str(checks, "shacl")) qj_push(checks, qj_str(A_, "shacl"));
      if (!qj_has_str(checks, "rules")) qj_push(checks, qj_str(A_, "rules"));
      continue;
    }
    if (best) {
      qj_push(used, best);
      qj *ch;
      QJ_EACH(k, ch, qj_get(best, "checks")) if (!qj_has_str(checks, qj_s(ch))) qj_push(checks, ch);
      if (qj_gb(best, "review_required"))
        req_add(x, req, qj_gs(best, "approver_group") ? qj_gs(best, "approver_group") : c->board, qj_gi(best, "quorum", 1), quadra_rref(x, qj_gi(best, "id", 0)));
      else qj_push(fr, qj_str(A_, quadra_rref(x, qj_gi(best, "id", 0))));
    }
    QJ_EACH(k, r, extra) {
      qj_push(used, r);
      qj *ch;
      QJ_EACH(j, ch, qj_get(r, "checks")) if (!qj_has_str(checks, qj_s(ch))) qj_push(checks, ch);
      req_add(x, req, qj_gs(r, "approver_group") ? qj_gs(r, "approver_group") : c->board, qj_gi(r, "quorum", 1), quadra_rref(x, qj_gi(r, "id", 0)));
    }
  }
  qj *ext = qj_arr(A_), *gating = qj_arr(A_), *ch;
  QJ_EACH(i, ch, checks) qj_push(!strcmp(qj_s(ch), "shacl") || !strcmp(qj_s(ch), "rules") ? gating : ext, ch);
  qj_sort(ext, qj_cmp_str);
  qj_sort(gating, qj_cmp_str);
  qj *usedrefs = qj_arr(A_), *r;
  QJ_EACH(i, r, used) {
    const char *rr = quadra_rref(x, qj_gi(r, "id", 0));
    if (!qj_has_str(usedrefs, rr)) qj_push(usedrefs, qj_str(A_, rr));
  }
  qj_sort(usedrefs, qj_cmp_str);
  qj *reql = qj_arr(A_);
  for (int i = 0; i < req->n; i++) qj_push(reql, req->v[i]);
  qj *out = qj_obj(A_);
  qj_set(out, "required", reql);
  qj_set(out, "auto", fr->n && !req->n ? fr->v[0] : qj_null(A_));
  qj_set(out, "external", ext);
  qj_set(out, "gating", gating);
  qj_set(out, "used", usedrefs);
  return out;
}

qj *quadra_origin_checks(quadra_ctx *x, const qj *graphs, const qj *origin) {
  qj *out = qj_arr(A_), *rc;
  const char *app = qj_gs(origin, "app");
  if (!app) return out;
  QJ_EACH(i, rc, x->app->cfg->required_checks) {
    if (!qj_has_str(qj_get(rc, "origins"), app)) continue;
    qj *p, *g;
    int hit = 0;
    QJ_EACH(k, p, qj_get(rc, "graphs")) QJ_EACH(j, g, graphs) if (quadra_pattern_match(qj_s(p), qj_s(g))) hit = 1;
    if (hit && !qj_has_str(out, qj_gs(rc, "name"))) qj_push(out, qj_get(rc, "name"));
  }
  qj_sort(out, qj_cmp_str);
  return out;
}

qj *quadra_rule_view(quadra_ctx *x, const qj *r, const qj *matched, const qj *applied, const qj *pending) {
  quadra_config *c = x->app->cfg;
  qj *o = qj_obj(A_);
  long long id = qj_gi(r, "id", 0);
  qj_set(o, "id", qj_int(A_, id));
  qj_set(o, "ref", qj_str(A_, quadra_rref(x, id)));
  const char *ks[] = {"name", "pattern", "change_class", 0};
  for (int i = 0; ks[i]; i++) qj_set(o, ks[i], qj_get(r, ks[i]));
  qj_set(o, "writer_kinds", strs(x, qj_get(r, "writer_kinds")));
  qj_set(o, "writers", strs(x, qj_get(r, "writers")));
  qj_set(o, "review_required", qj_get(r, "review_required"));
  const char *ag = qj_gs(r, "approver_group");
  qj_set(o, "approver_group", sv(x, ag));
  qj_set(o, "approver_label", ag ? qj_str(A_, quadra_cfg_group_label(c, ag)) : qj_null(A_));
  qj_set(o, "quorum", qj_get(r, "quorum"));
  qj_set(o, "checks", strs(x, qj_get(r, "checks")));
  qj_set(o, "predicates", strs(x, qj_get(r, "predicates")));
  qj_set(o, "object_namespaces", strs(x, qj_get(r, "object_namespaces")));
  qj_set(o, "agent_approvers", strs(x, qj_get(r, "agent_approvers")));
  qj_set(o, "retire_share", qj_get(r, "retire_share"));
  qj_set(o, "active", qj_get(r, "active"));
  qj_set(o, "created", qj_get(r, "created"));
  qj_set(o, "created_by", qj_get(r, "created_by"));
  qj_set(o, "created_by_name", qj_str(A_, quadra_cfg_person_name(c, qj_gs(r, "created_by"))));
  if (matched) qj_set(o, "graphs", (qj *)matched);
  else {
    qj *gs = qj_arr(A_), *lg = quadra_cfg_listed_graphs(c, A_);
    for (int i = 0; i < lg->n; i++)
      if (quadra_pattern_match(qj_gs(r, "pattern"), lg->k[i])) qj_push(gs, qj_str(A_, lg->k[i]));
    qj_set(o, "graphs", gs);
  }
  qj_set(o, "applied", applied ? (qj *)applied : qj_null(A_));
  qj_set(o, "pending", pending ? (qj *)pending : qj_null(A_));
  return o;
}
