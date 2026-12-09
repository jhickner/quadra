#include "config.h"

#include <stdlib.h>
#include <string.h>

#include "yaml.h"

static qj *O(qj *v, quadra_arena *a) { return v && v->t == QJ_OBJ ? v : qj_obj(a); }
static qj *L(qj *v, quadra_arena *a) { return v && v->t == QJ_ARR ? v : qj_arr(a); }
static const char *S(const qj *o, const char *k, const char *def) {
  const char *s = qj_gs(o, k);
  return s ? s : def;
}

quadra_reg *quadra_cfg_reg(quadra_config *c) { return __atomic_load_n(&c->reg, __ATOMIC_ACQUIRE); }

static qj *obj_clone(quadra_arena *a, const qj *o, int extra) {
  qj *n = qj_obj(a);
  if (!o || !o->n) return n;
  n->cap = o->n + extra + 8;
  n->v = quadra_alloc(a, sizeof *n->v * (size_t)n->cap);
  n->k = quadra_alloc(a, sizeof *n->k * (size_t)n->cap);
  memcpy(n->v, o->v, sizeof *n->v * (size_t)o->n);
  memcpy(n->k, o->k, sizeof *n->k * (size_t)o->n);
  n->n = o->n;
  if (n->n <= 16) return n;
  int cap = o->hx ? o->hcap : 64;
  while (cap < (n->n + extra) * 2 + 2) cap *= 2;
  n->hx = quadra_zalloc(a, sizeof *n->hx * (size_t)cap);
  n->hcap = cap;
  if (o->hx && o->hcap == cap) memcpy(n->hx, o->hx, sizeof *n->hx * (size_t)cap);
  else
    for (int i = 0; i < n->n; i++) {
      unsigned h = 2166136261u, m = (unsigned)cap - 1;
      for (const char *s = n->k[i]; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
      for (h &= m; n->hx[h]; h = (h + 1) & m) {
      }
      n->hx[h] = i + 1;
    }
  return n;
}

static quadra_reg *reg_clone_n(quadra_config *c, int extra) {
  quadra_reg *o = quadra_cfg_reg(c), *n = quadra_zalloc(&c->a, sizeof *n);
  n->graphs = obj_clone(&c->a, o ? o->graphs : 0, extra);
  n->by_iri = obj_clone(&c->a, o ? o->by_iri : 0, extra);
  if (o) {
    n->prefixes = o->prefixes;
    n->onto_ns = o->onto_ns;
  } else n->onto_ns = qj_arr(&c->a);
  return n;
}

static quadra_reg *reg_clone(quadra_config *c) { return reg_clone_n(c, 1); }

static void reg_publish(quadra_config *c, quadra_reg *r) { __atomic_store_n(&c->reg, r, __ATOMIC_RELEASE); }

static int name_ok(const char *s, int prefix) {
  if (!*s) return 0;
  if (prefix) {
    for (; *s; s++)
      if ((unsigned char)*s <= ' ' || strchr("<>\"{}|\\^`", *s)) return 0;
    return 1;
  }
  char c0 = *s;
  if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) return 0;
  for (; *s; s++)
    if (!((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '.' || *s == '_' || *s == '-')) return 0;
  return 1;
}

const char *quadra_cfg_graph_iri(quadra_config *c, quadra_arena *a, const char *key) {
  const char *sl = strchr(key, '/');
  if (sl && sl[1]) {
    char *kind = quadra_strndup(a, key, (size_t)(sl - key));
    const char *pre = qj_gs(c->prefix_of, kind);
    if (pre) return quadra_printf(a, "%s%s", pre, sl + 1);
  }
  return quadra_replace(a, c->graph_pattern, "{key}", key);
}

int quadra_cfg_is_multi(quadra_config *c, const char *kind) { return qj_gb(qj_get(c->modules, kind), "multiple"); }

int quadra_cfg_dynamic_key(quadra_config *c, const char *key) {
  if (!key) return 0;
  const char *sl = strchr(key, '/');
  if (!sl) return 0;
  char kind[256];
  size_t n = (size_t)(sl - key);
  if (n >= sizeof kind) return 0;
  memcpy(kind, key, n);
  kind[n] = 0;
  if (!quadra_cfg_is_multi(c, kind)) return 0;
  return name_ok(sl + 1, qj_get(c->prefix_of, kind) != 0);
}

const char *quadra_cfg_dynamic_key_for_iri(quadra_config *c, quadra_arena *a, const char *iri) {
  if (!iri) return 0;
  qj *gp;
  QJ_EACH(i, gp, c->graph_prefixes) {
    const char *pre = qj_s(qj_at(gp, 0));
    if (quadra_starts(iri, pre) && strlen(iri) > strlen(pre)) {
      const char *k = quadra_printf(a, "%s/%s", qj_s(qj_at(gp, 1)), iri + strlen(pre));
      return quadra_cfg_dynamic_key(c, k) ? k : 0;
    }
  }
  const char *ph = strstr(c->graph_pattern, "{key}");
  if (!ph) return 0;
  size_t pl = (size_t)(ph - c->graph_pattern);
  const char *post = ph + 5;
  size_t il = strlen(iri), sl = strlen(post);
  if (strncmp(iri, c->graph_pattern, pl) || il < pl + sl || strcmp(iri + il - sl, post)) return 0;
  const char *k = quadra_strndup(a, iri + pl, il - pl - sl);
  return quadra_cfg_dynamic_key(c, k) ? k : 0;
}

int quadra_cfg_prefix_graph(quadra_config *c, const char *key) {
  const char *sl = key ? strchr(key, '/') : 0;
  if (!sl) return 0;
  char kind[256];
  size_t n = (size_t)(sl - key);
  if (n >= sizeof kind) return 0;
  memcpy(kind, key, n);
  kind[n] = 0;
  return qj_get(c->prefix_of, kind) != 0;
}

qj *quadra_cfg_graph(quadra_config *c, const char *key) { return key ? qj_get(quadra_cfg_reg(c)->graphs, key) : 0; }
qj *quadra_cfg_graph_by_iri(quadra_config *c, const char *iri) { return iri ? qj_get(quadra_cfg_reg(c)->by_iri, iri) : 0; }

static qj *new_graph(quadra_config *c, const char *key, const char *module, const char *steward, const char *marking, int ro, const char *team) {
  quadra_arena *a = &c->a;
  qj *g = qj_obj(a);
  qj_set(g, "key", qj_str(a, key));
  qj_set(g, "module", module ? qj_str(a, module) : qj_null(a));
  qj_set(g, "steward", steward ? qj_str(a, steward) : qj_null(a));
  qj_set(g, "marking", qj_str(a, marking ? marking : ""));
  qj_set(g, "read_only", qj_bool(a, ro));
  qj_set(g, "team", team ? qj_str(a, team) : qj_null(a));
  return g;
}

qj *quadra_cfg_add_graph(quadra_config *c, const char *key, const qj *extra) {
  pthread_mutex_lock(&c->mu);
  qj *g = quadra_cfg_graph(c, key);
  if (!g) {
    char *kind = quadra_strdup(&c->a, key);
    char *sl = strchr(kind, '/');
    if (sl) *sl = 0;
    qj *mc = qj_get(c->modules, kind);
    g = new_graph(c, key, kind, S(mc, "steward", c->board), S(mc, "marking", ""), qj_gb(mc, "read_only"), 0);
    qj_set(g, "iri", qj_str(&c->a, quadra_cfg_graph_iri(c, &c->a, key)));
    if (extra) qj_merge(g, qj_copy(&c->a, extra));
    quadra_reg *r = reg_clone(c);
    qj_set(r->graphs, key, g);
    qj_set(r->by_iri, qj_gs(g, "iri"), g);
    reg_publish(c, r);
  }
  pthread_mutex_unlock(&c->mu);
  return g;
}

void quadra_cfg_add_graphs(quadra_config *c, const qj *keys) {
  pthread_mutex_lock(&c->mu);
  quadra_reg *r = 0;
  qj *k;
  QJ_EACH(i, k, keys) {
    const char *key = qj_s(k);
    if (!key || qj_get((r ? r : quadra_cfg_reg(c))->graphs, key)) continue;
    if (!r) r = reg_clone_n(c, qj_len(keys));
    char *kind = quadra_strdup(&c->a, key);
    char *sl = strchr(kind, '/');
    if (sl) *sl = 0;
    qj *mc = qj_get(c->modules, kind);
    qj *g = new_graph(c, key, kind, S(mc, "steward", c->board), S(mc, "marking", ""), qj_gb(mc, "read_only"), 0);
    qj_set(g, "iri", qj_str(&c->a, quadra_cfg_graph_iri(c, &c->a, key)));
    qj_set(r->graphs, key, g);
    qj_set(r->by_iri, qj_gs(g, "iri"), g);
  }
  if (r) reg_publish(c, r);
  pthread_mutex_unlock(&c->mu);
}

void quadra_cfg_drop_graph(quadra_config *c, const char *key) {
  pthread_mutex_lock(&c->mu);
  qj *g = quadra_cfg_graph(c, key);
  if (g) {
    quadra_reg *r = reg_clone(c);
    qj_del(r->graphs, key);
    qj_del(r->by_iri, qj_gs(g, "iri"));
    reg_publish(c, r);
  }
  pthread_mutex_unlock(&c->mu);
}

void quadra_cfg_add_prefixes(quadra_config *c, const qj *pairs) {
  pthread_mutex_lock(&c->mu);
  quadra_reg *o = quadra_cfg_reg(c);
  int n = o->prefixes.n, add = 0;
  quadra_prefix *v = quadra_alloc(&c->a, sizeof *v * (size_t)(n + qj_len(pairs) + 1));
  memcpy(v, o->prefixes.v, sizeof *v * (size_t)n);
  qj *p;
  QJ_EACH(i, p, pairs) {
    const char *nm = qj_s(qj_at(p, 0)), *iri = qj_s(qj_at(p, 1));
    if (!nm || !*nm || !iri || !*iri || quadra_prefix_iri(&o->prefixes, nm)) continue;
    int dup = 0;
    for (int k = n; k < n + add; k++)
      if (!strcmp(v[k].name, nm)) dup = 1;
    if (dup) continue;
    v[n + add].name = quadra_strdup(&c->a, nm);
    v[n + add].iri = quadra_strdup(&c->a, iri);
    add++;
  }
  if (add) {
    quadra_reg *r = reg_clone(c);
    r->prefixes = quadra_prefixes_make(&c->a, v, n + add);
    reg_publish(c, r);
  }
  pthread_mutex_unlock(&c->mu);
}

void quadra_cfg_set_onto_ns(quadra_config *c, const qj *ns) {
  pthread_mutex_lock(&c->mu);
  quadra_reg *r = reg_clone(c);
  r->onto_ns = qj_copy(&c->a, ns);
  reg_publish(c, r);
  pthread_mutex_unlock(&c->mu);
}

qj *quadra_cfg_graph_info(quadra_config *c, quadra_arena *a, const char *key) {
  qj *g = quadra_cfg_graph(c, key);
  if (g) return g;
  if (key && quadra_cfg_is_multi(c, key)) {
    qj *mc = qj_get(c->modules, key);
    g = qj_obj(a);
    qj_set(g, "key", qj_str(a, key));
    qj_set(g, "module", qj_str(a, key));
    qj_set(g, "steward", qj_str(a, S(mc, "steward", c->board)));
    qj_set(g, "marking", qj_str(a, S(mc, "marking", "")));
    qj_set(g, "team", qj_null(a));
    return g;
  }
  return 0;
}

qj *quadra_cfg_listed_graphs(quadra_config *c, quadra_arena *a) {
  quadra_reg *r = quadra_cfg_reg(c);
  qj *out = qj_obj(a);
  for (int i = 0; i < r->graphs->n; i++)
    if (!quadra_cfg_prefix_graph(c, r->graphs->k[i])) qj_set(out, r->graphs->k[i], r->graphs->v[i]);
  qj *gp;
  QJ_EACH(i, gp, c->graph_prefixes) {
    const char *pre = qj_s(qj_at(gp, 0)), *m = qj_s(qj_at(gp, 1));
    qj *mc = qj_get(c->modules, m);
    const char *k = quadra_printf(a, "%s/*", m);
    qj *g = qj_obj(a);
    qj_set(g, "key", qj_str(a, k));
    qj_set(g, "module", qj_str(a, m));
    qj_set(g, "steward", qj_str(a, S(mc, "steward", c->board)));
    qj_set(g, "marking", qj_str(a, S(mc, "marking", "")));
    qj_set(g, "read_only", qj_bool(a, qj_gb(mc, "read_only")));
    qj_set(g, "team", qj_null(a));
    qj_set(g, "iri", qj_strf(a, "%s*", pre));
    qj_set(g, "prefix", qj_str(a, pre));
    qj_set(out, k, g);
  }
  return out;
}

const char *quadra_cfg_kind_label(quadra_config *c, const char *kind) { return S(qj_get(c->modules, kind), "label", kind); }

qj *quadra_cfg_ns_for(quadra_config *c, const char *iri) {
  qj *n;
  QJ_EACH(i, n, c->ns_sorted) if (quadra_starts(iri, qj_gs(n, "iri"))) return n;
  return 0;
}

const char *quadra_cfg_graph_key_for(quadra_config *c, quadra_arena *a, const char *iri) {
  qj *n = iri ? quadra_cfg_ns_for(c, iri) : 0;
  if (!n) return 0;
  if (qj_gs(n, "team")) return quadra_printf(a, "team/%s", qj_gs(n, "team"));
  const char *m = qj_gs(n, "module"), *g = qj_gs(n, "graph");
  if (!m && g) return g;
  if (!m) return 0;
  return g ? quadra_printf(a, "%s/%s", m, g) : m;
}

const char *quadra_cfg_graph_iri_for(quadra_config *c, quadra_arena *a, const char *iri) {
  const char *k = quadra_cfg_graph_key_for(c, a, iri);
  qj *g = k ? quadra_cfg_graph(c, k) : 0;
  return g ? qj_gs(g, "iri") : 0;
}

const char *quadra_cfg_group_label(quadra_config *c, const char *g) { return g ? S(qj_get(c->groups, g), "label", g) : ""; }

const char *quadra_cfg_status_label(quadra_config *c, quadra_arena *a, const char *s) {
  const char *l = qj_gs(c->statuses, s ? s : "");
  if (l) return l;
  if (!s || !*s) return "";
  char *t = quadra_lower(a, s);
  int up = 1;
  for (char *p = t; *p; p++) {
    if (up && *p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    up = !((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'));
  }
  return t;
}

const char *quadra_cfg_default_status(quadra_config *c, const qj *g) {
  if (!g) return "draft";
  if (qj_gs(g, "team")) return S(qj_get(c->teams, qj_gs(g, "team")), "default_status", "draft");
  return S(qj_get(c->modules, qj_gs(g, "module") ? qj_gs(g, "module") : ""), "default_status", "provisional");
}

qj *quadra_cfg_role_of(quadra_config *c, const qj *p) {
  qj *r = qj_get(c->roles, S(p, "role", ""));
  return r ? r : c->default_role;
}

const char *quadra_cfg_kind_of(quadra_config *c, const qj *p) { return S(quadra_cfg_role_of(c, p), "kind", "human"); }

int quadra_cfg_board(quadra_config *c, const qj *p) { return qj_has_str(qj_get(p, "groups"), c->board); }

int quadra_cfg_can(quadra_config *c, const qj *p, const char *what) {
  if (qj_has_str(qj_get(quadra_cfg_role_of(c, p), "can"), what)) return 1;
  return quadra_cfg_board(c, p) && (!strcmp(what, "approve") || !strcmp(what, "release") || !strcmp(what, "board"));
}

qj *quadra_cfg_readable_markings(quadra_config *c, quadra_arena *a, const qj *p) {
  qj *out = qj_arr(a);
  qj_push(out, qj_str(a, ""));
  qj *gs = qj_get(p, "groups");
  const char *kind = quadra_cfg_kind_of(c, p);
  for (int i = 0; i < qj_len(c->markings); i++) {
    qj *rd = qj_get(c->markings->v[i], "readers"), *g;
    int ok = !strcmp(kind, "service");
    QJ_EACH(k, g, rd) if (qj_has_str(gs, qj_s(g))) ok = 1;
    if (ok) qj_push(out, qj_str(a, c->markings->k[i]));
  }
  if (!strcmp(kind, "agent")) {
    quadra_reg *r = quadra_cfg_reg(c);
    qj *mods = qj_get(p, "modules");
    for (int i = 0; i < qj_len(c->markings); i++) {
      const char *m = c->markings->k[i];
      if (qj_has_str(out, m)) continue;
      for (int k = 0; k < r->graphs->n; k++) {
        qj *g = r->graphs->v[k];
        if (!strcmp(S(g, "marking", ""), m) && qj_gs(g, "module") && qj_has_str(mods, qj_gs(g, "module"))) {
          qj_push(out, qj_str(a, m));
          break;
        }
      }
    }
  }
  return out;
}

qj *quadra_cfg_readable_graphs(quadra_config *c, quadra_arena *a, const qj *p) {
  qj *ms = quadra_cfg_readable_markings(c, a, p), *out = qj_arr(a);
  quadra_reg *r = quadra_cfg_reg(c);
  for (int i = 0; i < r->graphs->n; i++)
    if (qj_has_str(ms, S(r->graphs->v[i], "marking", ""))) qj_push(out, qj_get(r->graphs->v[i], "iri"));
  return out;
}

qj *quadra_cfg_limits_for(quadra_config *c, quadra_arena *a, const qj *p) {
  qj *d = qj_obj(a);
  qj_set(d, "timeout_ms", qj_int(a, 10000));
  qj_set(d, "max_patterns", qj_int(a, 30));
  qj_set(d, "page_rows", qj_int(a, 10000));
  qj_set(d, "max_cost", qj_int(a, 0));
  qj *k = qj_get(c->limits, quadra_cfg_kind_of(c, p));
  if (k && k->t == QJ_OBJ) qj_merge(d, k);
  return d;
}

qj *quadra_cfg_mcp_for(quadra_config *c, quadra_arena *a, const qj *p) {
  qj *m = qj_get(c->mcp, S(p, "role", ""));
  if (!qj_truthy(m)) m = qj_get(c->mcp, quadra_cfg_kind_of(c, p));
  if (qj_truthy(m)) return m;
  m = qj_obj(a);
  qj_set(m, "tools", qj_arr(a));
  qj_set(m, "sparql_update", qj_bool(a, 0));
  return m;
}

int quadra_cfg_in_ontology(quadra_config *c, const char *iri) {
  qj *n;
  QJ_EACH(i, n, quadra_cfg_reg(c)->onto_ns) if (quadra_starts(iri, qj_s(n))) return 1;
  return 0;
}

qj *quadra_cfg_person(quadra_config *c, const char *id) { return id ? qj_get(c->people, id) : 0; }
const char *quadra_cfg_person_name(quadra_config *c, const char *id) { return S(quadra_cfg_person(c, id), "name", id ? id : ""); }
const char *quadra_cfg_short(quadra_config *c, quadra_arena *a, const char *nt) { return quadra_short(a, &quadra_cfg_reg(c)->prefixes, nt); }
const char *quadra_cfg_qname(quadra_config *c, quadra_arena *a, const char *iri) { return quadra_qname(a, &quadra_cfg_reg(c)->prefixes, iri); }

qj *quadra_cfg_public(quadra_config *c, quadra_arena *a) {
  qj *o = qj_obj(a);
  qj_set(o, "name", qj_str(a, c->name));
  qj_set(o, "subtitle", qj_str(a, S(c->instance, "subtitle", "")));
  qj_set(o, "statuses", c->statuses);
  qj *mods = qj_obj(a);
  for (int i = 0; i < qj_len(c->modules); i++) {
    qj *m = qj_obj(a);
    qj_set(m, "label", qj_str(a, S(c->modules->v[i], "label", c->modules->k[i])));
    qj_set(mods, c->modules->k[i], m);
  }
  qj_set(o, "modules", mods);
  qj_set(o, "server", qj_str(a, c->server_id));
  qj *gs = qj_obj(a);
  for (int i = 0; i < qj_len(c->groups); i++) qj_set(gs, c->groups->k[i], qj_str(a, quadra_cfg_group_label(c, c->groups->k[i])));
  qj_set(o, "groups", gs);
  qj *ms = qj_obj(a);
  for (int i = 0; i < qj_len(c->markings); i++) qj_set(ms, c->markings->k[i], qj_str(a, S(c->markings->v[i], "label", c->markings->k[i])));
  qj_set(o, "markings", ms);
  quadra_reg *r = quadra_cfg_reg(c);
  qj *px = qj_obj(a);
  for (int i = r->prefixes.n; i-- > 0;) qj_set(px, r->prefixes.v[i].name, qj_str(a, r->prefixes.v[i].iri));
  qj_set(o, "prefixes", px);
  qj *ns = qj_arr(a), *n;
  QJ_EACH(i, n, c->namespaces) {
    qj *x = qj_obj(a);
    qj_set(x, "prefix", qj_get(n, "prefix"));
    qj_set(x, "iri", qj_get(n, "iri"));
    qj_push(ns, x);
  }
  qj_set(o, "namespaces", ns);
  qj *acts = qj_obj(a);
  for (int i = 0; i < qj_len(c->actions); i++) {
    qj *v = c->actions->v[i], *x = qj_obj(a);
    qj_set(x, "label", qj_str(a, S(v, "label", c->actions->k[i])));
    qj_set(x, "params", qj_get(v, "params") ? qj_get(v, "params") : qj_obj(a));
    qj_set(x, "class", qj_str(a, S(v, "class", "additive")));
    qj_set(acts, c->actions->k[i], x);
  }
  qj_set(o, "actions", acts);
  qj *org = qj_obj(a);
  for (int i = 0; i < qj_len(c->origins); i++) {
    qj *x = qj_obj(a);
    qj_set(x, "label", qj_str(a, S(c->origins->v[i], "label", c->origins->k[i])));
    qj_set(org, c->origins->k[i], x);
  }
  qj_set(o, "origins", org);
  qj *dev = qj_obj(a);
  int fl = qj_gb(c->dev, "fixture_logins"), nl = 0;
  for (int i = 0; fl && i < qj_len(c->people); i++)
    if (qj_gs(c->people->v[i], "token") && !strcmp(quadra_cfg_kind_of(c, c->people->v[i]), "human")) nl++;
  qj_set(dev, "fixture_logins", qj_bool(a, fl));
  qj_set(dev, "logins", qj_int(a, nl));
  qj_set(o, "dev", dev);
  return o;
}

static int ns_cmp(const void *x, const void *y) {
  size_t a = strlen(qj_gs(*(qj *const *)x, "iri") ? qj_gs(*(qj *const *)x, "iri") : "");
  size_t b = strlen(qj_gs(*(qj *const *)y, "iri") ? qj_gs(*(qj *const *)y, "iri") : "");
  return a < b ? 1 : a > b ? -1 : 0;
}

static void stable_sort(qj *arr, int (*cmp)(const void *, const void *)) {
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

quadra_config *quadra_config_parse(const char *text0, const char *path, quadra_err *e) {
  quadra_config *c = calloc(1, sizeof *c);
  if (!c) abort();
  pthread_mutex_init(&c->mu, 0);
  quadra_arena *a = &c->a;
  c->text = quadra_env_expand(a, text0);
  c->path = path ? quadra_strdup(a, path) : 0;
  char hex[65];
  quadra_sha256_hex(c->text, strlen(c->text), hex);
  c->hash = quadra_strdup(a, hex);
  if (path) {
    char *d = quadra_strdup(a, path);
    char *sl = strrchr(d, '/');
    if (sl) *sl = 0;
    else d = ".";
    c->dir = d;
  } else c->dir = ".";
  qj *raw = quadra_yaml_parse(a, c->text, strlen(c->text), e);
  if (!raw) {
    free(c);
    return 0;
  }
  if (raw->t != QJ_OBJ) raw = qj_obj(a);
  c->raw = raw;
  c->instance = O(qj_get(raw, "instance"), a);
  c->name = S(c->instance, "name", "Ontology");
  c->dev = O(qj_get(raw, "dev"), a);
  c->board = S(raw, "board", "board");
  c->statuses = qj_get(raw, "statuses");
  if (!qj_truthy(c->statuses)) {
    c->statuses = qj_obj(a);
    const char *ks[] = {"draft", "candidate", "provisional", "released", "deprecated"}, *ls[] = {"Draft", "Candidate", "Provisional", "Released", "Deprecated"};
    for (int i = 0; i < 5; i++) qj_set(c->statuses, ks[i], qj_str(a, ls[i]));
  }
  c->modules = O(qj_get(raw, "modules"), a);
  c->kinds = qj_obj(a);
  qj *gr = O(qj_get(raw, "graphs"), a);
  for (int i = 0; i < gr->n; i++) {
    const char *k = gr->k[i];
    qj *gc = O(gr->v[i], a), *m = qj_obj(a);
    qj_set(c->kinds, k, gc);
    qj_set(m, "label", qj_str(a, S(gc, "label", k)));
    qj_set(m, "steward", qj_str(a, S(gc, "steward", c->board)));
    qj_set(m, "marking", qj_str(a, S(gc, "marking", "")));
    qj_set(m, "read_only", qj_bool(a, qj_gb(gc, "read_only")));
    qj_set(m, "default_status", qj_str(a, S(gc, "default_status", "released")));
    qj_set(m, "agent_approvers", L(qj_get(gc, "agent_approvers"), a));
    qj_set(m, "multiple", qj_bool(a, qj_gb(gc, "multiple")));
    qj_set(m, "graph_prefix", qj_get(gc, "graph_prefix") ? qj_get(gc, "graph_prefix") : qj_null(a));
    qj_set(c->modules, k, m);
  }
  c->ontology = qj_truthy(qj_get(raw, "ontology")) ? qj_get(raw, "ontology") : 0;
  c->catalog = O(qj_get(raw, "catalog"), a);
  const char *sid = qj_gs(c->instance, "id");
  if (!sid) {
    char *l = quadra_lower(a, c->name), *o = quadra_alloc(a, strlen(l) + 1);
    size_t j = 0;
    int dash = 0;
    for (char *p = l; *p; p++) {
      if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')) {
        if (dash && j) o[j++] = '-';
        dash = 0;
        o[j++] = *p;
      } else dash = 1;
    }
    o[j] = 0;
    sid = o;
  }
  c->server_id = sid;
  c->teams = O(qj_get(raw, "team_namespaces"), a);
  c->namespaces = L(qj_get(raw, "namespaces"), a);
  c->groups = O(qj_get(raw, "owner_groups"), a);
  c->markings = O(qj_get(raw, "markings"), a);
  c->roles = O(qj_get(raw, "roles"), a);
  c->default_role = qj_obj(a);
  qj_set(c->default_role, "kind", qj_str(a, "human"));
  qj_set(c->default_role, "can", qj_arr(a));
  c->people = qj_obj(a);
  c->tokens = qj_obj(a);
  qj *p;
  QJ_EACH(i, p, L(qj_get(raw, "people"), a)) {
    if (!qj_gs(p, "id")) continue;
    qj_set(c->people, qj_gs(p, "id"), p);
  }
  for (int i = 0; i < c->people->n; i++)
    if (qj_gs(c->people->v[i], "token")) qj_set(c->tokens, qj_gs(c->people->v[i], "token"), c->people->v[i]);
  if (!c->tokens->n) {
    qj *op = qj_obj(a), *g = qj_arr(a);
    qj_push(g, qj_str(a, c->board));
    qj_set(op, "id", qj_str(a, "admin"));
    qj_set(op, "name", qj_str(a, "Admin"));
    qj_set(op, "role", qj_str(a, "admin"));
    qj_set(op, "groups", g);
    if (!qj_get(c->roles, "admin")) {
      qj *r = qj_obj(a), *can = qj_arr(a);
      const char *cs[] = {"propose", "approve", "comment", "release", "attach", "checks"};
      for (int i = 0; i < 6; i++) qj_push(can, qj_str(a, cs[i]));
      qj_set(r, "kind", qj_str(a, "human"));
      qj_set(r, "can", can);
      qj_set(c->roles, "admin", r);
    }
    if (!qj_get(c->people, "admin")) qj_set(c->people, "admin", op);
    c->open_person = op;
  }
  c->approval_rules = L(qj_get(raw, "approval_rules"), a);
  c->standing_rules = O(qj_get(raw, "standing_rules"), a);
  c->required_checks = L(qj_get(raw, "required_checks"), a);
  c->transitive = L(qj_get(raw, "transitive_predicates"), a);
  qj *lab = O(qj_get(raw, "labels"), a);
  c->label_preds = qj_truthy(qj_get(lab, "label")) ? qj_get(lab, "label") : 0;
  if (!c->label_preds) {
    c->label_preds = qj_arr(a);
    qj_push(c->label_preds, qj_str(a, Q_RDFS "label"));
    qj_push(c->label_preds, qj_str(a, Q_SKOS "prefLabel"));
  }
  c->def_preds = qj_truthy(qj_get(lab, "definition")) ? qj_get(lab, "definition") : 0;
  if (!c->def_preds) {
    c->def_preds = qj_arr(a);
    qj_push(c->def_preds, qj_str(a, Q_SKOS "definition"));
    qj_push(c->def_preds, qj_str(a, Q_RDFS "comment"));
  }
  c->actions = O(qj_get(raw, "typed_actions"), a);
  c->load_allowlist = L(qj_get(raw, "load_allowlist"), a);
  c->consumers = O(qj_get(raw, "consumer_kinds"), a);
  c->origins = O(qj_get(raw, "origins"), a);
  c->mcp = O(qj_get(raw, "mcp"), a);
  c->limits = O(qj_get(raw, "limits"), a);
  c->cap = qj_gi(c->limits, "count_cap", 10000);
  c->artifacts = O(qj_get(raw, "artifacts"), a);
  c->derived = O(qj_get(raw, "derived_graphs"), a);
  c->base_iri = S(c->instance, "base_iri", "");
  int np = 0;
  while (quadra_std_prefixes[np][0]) np++;
  quadra_prefix *pp = quadra_alloc(a, sizeof *pp * (size_t)(np + qj_len(c->namespaces) + 1));
  for (int i = 0; i < np; i++) pp[i] = (quadra_prefix){quadra_std_prefixes[i][0], quadra_std_prefixes[i][1], 0};
  int nn = np;
  qj *n;
  QJ_EACH(i, n, c->namespaces) {
    if (!qj_gs(n, "prefix") || !qj_gs(n, "iri")) {
      quadra_fail(e, 400, "each namespace needs prefix and iri");
      free(c);
      return 0;
    }
    pp[nn++] = (quadra_prefix){qj_gs(n, "prefix"), qj_gs(n, "iri"), 0};
  }
  quadra_reg *r = quadra_zalloc(a, sizeof *r);
  r->graphs = qj_obj(a);
  r->by_iri = qj_obj(a);
  r->onto_ns = qj_arr(a);
  r->prefixes = quadra_prefixes_make(a, pp, nn);
  c->reg = r;
  c->ns_sorted = qj_copy(a, c->namespaces);
  for (int i = 0; i < c->ns_sorted->n; i++) c->ns_sorted->v[i] = c->namespaces->v[i];
  stable_sort(c->ns_sorted, ns_cmp);
  c->graph_prefixes = qj_arr(a);
  c->prefix_of = qj_obj(a);
  for (int i = 0; i < c->modules->n; i++) {
    qj *mc = c->modules->v[i];
    const char *gp = qj_gs(mc, "graph_prefix");
    if (mc->t == QJ_OBJ && gp && *gp) {
      qj_set(mc, "multiple", qj_bool(a, 1));
      char *pre = quadra_strdup(a, gp);
      size_t l = strlen(pre);
      while (l && pre[l - 1] == '*') pre[--l] = 0;
      qj_set(mc, "graph_prefix", qj_str(a, pre));
      qj *pair = qj_arr(a);
      qj_push(pair, qj_str(a, pre));
      qj_push(pair, qj_str(a, c->modules->k[i]));
      qj_push(c->graph_prefixes, pair);
    }
  }
  for (int i = 1; i < c->graph_prefixes->n; i++) {
    qj *t = c->graph_prefixes->v[i];
    int j = i - 1;
    while (j >= 0 && strlen(qj_s(qj_at(c->graph_prefixes->v[j], 0))) < strlen(qj_s(qj_at(t, 0)))) {
      c->graph_prefixes->v[j + 1] = c->graph_prefixes->v[j];
      j--;
    }
    c->graph_prefixes->v[j + 1] = t;
  }
  qj *gp;
  QJ_EACH(i, gp, c->graph_prefixes) qj_set(c->prefix_of, qj_s(qj_at(gp, 1)), qj_at(gp, 0));
  qj *direct = qj_arr(a);
  QJ_EACH(i, n, c->namespaces) if (qj_gs(n, "module") && !qj_gs(n, "graph") && !qj_gs(n, "team")) qj_push(direct, qj_get(n, "module"));
  c->graph_pattern = S(c->instance, "graph_pattern", "urn:onto:graph:{key}");
  for (int i = 0; i < c->modules->n; i++) {
    const char *m = c->modules->k[i];
    qj *mc = O(c->modules->v[i], a);
    if (qj_gb(mc, "multiple")) continue;
    qj *gs = qj_get(mc, "graphs");
    const char *stw = S(mc, "steward", c->board);
    if (!qj_truthy(gs) || qj_has_str(direct, m)) qj_set(r->graphs, m, new_graph(c, m, m, stw, S(mc, "marking", ""), qj_gb(mc, "read_only"), 0));
    for (int k = 0; k < qj_len(gs); k++) {
      qj *gc = O(gs->v[k], a);
      const char *key = quadra_printf(a, "%s/%s", m, gs->k[k]);
      qj_set(r->graphs, key, new_graph(c, key, m, S(gc, "steward", stw), S(gc, "marking", S(mc, "marking", "")), qj_gb(mc, "read_only"), 0));
    }
  }
  for (int i = 0; i < c->derived->n; i++) {
    qj *g = qj_get(r->graphs, c->derived->k[i]);
    if (g) qj_set(g, "derived", qj_bool(a, 1));
  }
  c->policies = L(qj_get(raw, "graph_policies"), a);
  c->default_rule_name = S(raw, "default_rule_name", "Default");
  for (int i = 0; i < c->teams->n; i++) {
    const char *key = quadra_printf(a, "team/%s", c->teams->k[i]);
    qj_set(r->graphs, key, new_graph(c, key, 0, qj_gs(c->teams->v[i], "owner"), S(c->teams->v[i], "marking", ""), 0, c->teams->k[i]));
  }
  for (int i = 0; i < r->graphs->n; i++) {
    qj_set(r->graphs->v[i], "iri", qj_str(a, quadra_cfg_graph_iri(c, a, r->graphs->k[i])));
    qj_set(r->by_iri, qj_gs(r->graphs->v[i], "iri"), r->graphs->v[i]);
  }
  QJ_EACH(i, n, c->namespaces) {
    const char *k = quadra_cfg_graph_key_for(c, a, qj_gs(n, "iri"));
    if (k && !qj_get(r->graphs, k) && !quadra_cfg_is_multi(c, k)) {
      quadra_fail(e, 400, "namespace %s names graph %s, which is not configured", qj_gs(n, "prefix"), k);
      free(c);
      return 0;
    }
  }
  return c;
}

quadra_config *quadra_config_load(const char *path, quadra_err *e) {
  if (!path || !*path) return quadra_config_parse("", 0, e);
  quadra_arena t = {0};
  char *home = getenv("HOME");
  const char *p = path;
  if (path[0] == '~' && home) p = quadra_printf(&t, "%s%s", home, path + 1);
  size_t n;
  char *text = quadra_read_file(&t, p, &n);
  if (!text) {
    quadra_fail(e, 400, "cannot read config %s", p);
    quadra_arena_reset(&t);
    return 0;
  }
  quadra_config *c = quadra_config_parse(text, p, e);
  quadra_arena_reset(&t);
  return c;
}
