#include "spc.h"

#include <stdio.h>
#include <string.h>

static int ns(spc *c) { return c->d->nslots; }
static const char *sfx(spc *c, int k) { return c->d->sfx[k]; }

spc_rel *spc_unit(spc *c, const sp_node *g) {
  spc_rel *r = spc_rel_new(c);
  if (!r) return 0;
  spc_sb *b = spc_sb_new();
  if (g) {
    r->g = 1;
    c->m->names(c, b, g);
  } else {
    spc_sb_appendall(b, "SELECT 1 AS u_");
  }
  return spc_rel_done(c, r, b);
}

spc_rel *spc_graft(spc *c, spc_rel *r, const sp_node *g) {
  if (!r || !g || r->g) return r;
  spc_sb *b = spc_sb_new();
  spc_sb_appendall(b, "SELECT n.gv_ AS gv_");
  int first = 0;
  spc_rel_cols(c, b, r, "r", 1, &first);
  spc_sb_appendall(b, " FROM (");
  c->m->names(c, b, g);
  spc_sb_appendf(b, ") AS n, (%s) AS r", r->sql);
  r->g = 1;
  return spc_rel_done(c, r, b);
}

spc_rel *spc_with_rn(spc *c, spc_rel *r) {
  if (!r || r->rn) return r;
  spc_sb *b = spc_sb_new();
  spc_sb_appendf(b, "SELECT 'w%d.' || row_number() OVER () AS rn_", ++c->wraps);
  int first = 0;
  spc_rel_cols(c, b, r, "r", 0, &first);
  spc_sb_appendf(b, " FROM (%s) AS r", r->sql);
  r->rn = 1;
  return spc_rel_done(c, r, b);
}

static void pair_out(spc *c, spc_sb *b, const char *A, const char *B, int id, int ina, int inb, int ma, int mb) {
  for (int k = 0; k < ns(c); k++) {
    if (k) spc_sb_appendall(b, ", ");
    if (ina && inb && ma && mb)
      spc_sb_appendf(b, "coalesce(%s.v%d%s, %s.v%d%s) AS v%d%s", A, id, sfx(c, k), B, id, sfx(c, k), id, sfx(c, k));
    else {
      const char *s = ina && (!ma || !inb) ? A : B;
      spc_sb_appendf(b, "%s.v%d%s AS v%d%s", s, id, sfx(c, k), id, sfx(c, k));
    }
  }
}

static void eqs(spc *c, spc_sb *b, const char *A, const char *B, int id) {
  for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s%s.v%d%s = %s.v%d%s", k ? " AND " : "", A, id, sfx(c, k), B, id, sfx(c, k));
}

static void compat(spc *c, spc_sb *b, const char *A, const char *B, int id, int certain) {
  if (certain) {
    spc_sb_appendall(b, " AND ");
    eqs(c, b, A, B, id);
  } else {
    spc_sb_appendf(b, " AND (%s.v%d%s IS NULL OR %s.v%d%s IS NULL OR (", A, id, sfx(c, 0), B, id, sfx(c, 0));
    eqs(c, b, A, B, id);
    spc_sb_appendall(b, "))");
  }
}

static int any_rn(const sp_node *const *x, int nx) {
  for (int i = 0; i < nx; i++)
    if (spc_has_call(x[i], 0)) return 1;
  return 0;
}

void spc_conds(spc *c, spc_sb *b, const sp_node *const *x, int nx, const spc_scope *s) {
  for (int i = 0; i < nx; i++) {
    spc_sb_appendall(b, " AND ");
    c->d->cond(c, b, x[i], s);
  }
}

static char *slot_expr(spc *c, const char *fmt, const char *A, const char *B, int id, int k) {
  char *r = B ? spc_mprintf(fmt, A, id, sfx(c, k), B, id, sfx(c, k)) : spc_mprintf(fmt, A, id, sfx(c, k));
  if (!r) spc_oom(c);
  return r;
}

spc_rel *spc_join(spc *c, spc_rel *a, spc_rel *b2, int left, const sp_node *const *fx, int nfx) {
  if (!a || !b2) {
    spc_rel_free(a);
    spc_rel_free(b2);
    return 0;
  }
  if (left && nfx) {
    a = spc_rel_ids(c, a, 0);
    b2 = spc_rel_ids(c, b2, 0);
  } else {
    a = spc_rel_ids(c, a, b2);
    b2 = a ? spc_rel_ids(c, b2, a) : b2;
  }
  if (!a || !b2) {
    spc_rel_free(a);
    spc_rel_free(b2);
    return 0;
  }
  if (left && any_rn(fx, nfx)) {
    a = spc_with_rn(c, a);
    b2 = spc_with_rn(c, b2);
    if (!a || !b2) {
      spc_rel_free(a);
      spc_rel_free(b2);
      return 0;
    }
  }
  if (!left && a->kj && !b2->kj) {
    spc_rel *t = a;
    a = b2;
    b2 = t;
  }
  spc_rel *r = spc_rel_new(c);
  if (!r) {
    spc_rel_free(a);
    spc_rel_free(b2);
    return 0;
  }
  r->g = a->g;
  char A[16], B[16];
  spc_fresh(c, A, sizeof A, 'a');
  spc_fresh(c, B, sizeof B, 'b');
  spc_sb *b = spc_sb_new(), *w = spc_sb_new();
  spc_sb_appendall(b, "SELECT ");
  int first = 1;
  if (r->g) spc_sep(b, &first), spc_sb_appendf(b, "%s.gv_ AS gv_", A);
  spc_sb_appendall(w, c->d->t);
  if (r->g) spc_sb_appendf(w, " AND %s.gv_ = %s.gv_", A, B);
  spc_scope s = {0};
  for (int i = 0; i < a->nv; i++) {
    int id = a->v[i], j = spc_rel_find(b2, id), ma = a->m[i];
    spc_sep(b, &first);
    pair_out(c, b, A, B, id, 1, j >= 0, ma, j >= 0 && (b2->m[j] || left));
    if (j >= 0) compat(c, w, A, B, id, !ma && !b2->m[j]);
    int mo = left ? ma : (j >= 0 ? ma && b2->m[j] : ma);
    spc_rel_addf(c, r, id, mo, j >= 0 ? 0 : a->f[i]);
    if (left) {
      char *x[2] = {0, 0};
      for (int k = 0; k < ns(c); k++)
        x[k] = j >= 0 && ma ? slot_expr(c, "coalesce(%s.v%d%s, %s.v%d%s)", A, B, id, k) : slot_expr(c, "%s.v%d%s", A, 0, id, k);
      spc_scope_put(c, &s, id, x, ma);
    }
  }
  for (int j = 0; j < b2->nv; j++) {
    int id = b2->v[j];
    if (spc_rel_find(a, id) >= 0) continue;
    spc_sep(b, &first);
    pair_out(c, b, A, B, id, 0, 1, 0, 0);
    spc_rel_addf(c, r, id, left ? 1 : b2->m[j], b2->f[j]);
    if (left) {
      char *x[2] = {0, 0};
      for (int k = 0; k < ns(c); k++) x[k] = slot_expr(c, "%s.v%d%s", B, 0, id, k);
      spc_scope_put(c, &s, id, x, b2->m[j]);
    }
  }
  spc_no_cols(b, first);
  if (left) {
    if (a->rn && !(s.rn = spc_mprintf("%s.rn_ || '|' || coalesce(%s.rn_, '')", A, B))) spc_oom(c);
    if (r->g && !(s.gv = spc_mprintf("%s.gv_", A))) spc_oom(c);
    spc_conds(c, w, fx, nfx, &s);
  }
  spc_scope_free(&s);
  char *ws = spc_fin(c, w);
  char J[16];
  spc_fresh(c, J, sizeof J, 'j');
  char *sub = b2->kj && !c->nokj && !c->ex && !(left && any_rn(fx, nfx)) && c->m->join_subst ? c->m->join_subst(c, b2->sql, a, J) : 0;
  if (sub) {
    char *head = spc_fin(c, b);
    b = spc_sb_new();
    spc_sb_appendf(b, "WITH %s AS MATERIALIZED (%s) %s FROM %s AS %s %s (%s) AS %s ON %s", J, a->sql, head ? head : "", J, A,
                   left ? "LEFT JOIN" : "JOIN", sub, B, ws ? ws : c->d->f);
    spc_free(head);
  } else {
    spc_sb_appendf(b, " FROM (%s) AS %s %s (%s) AS %s ON %s", a->sql, A, left ? "LEFT JOIN" : "JOIN", b2->sql, B, ws ? ws : c->d->f);
  }
  spc_free(sub);
  spc_free(ws);
  spc_rel_free(a);
  spc_rel_free(b2);
  return spc_rel_done(c, r, b);
}

spc_rel *spc_filter(spc *c, spc_rel *a, const sp_node *const *fx, int nfx) {
  if (!a) return 0;
  if (any_rn(fx, nfx) && !(a = spc_with_rn(c, a))) return 0;
  spc_scope s = {0};
  char A[16];
  spc_fresh(c, A, sizeof A, 'f');
  if (!spc_scope_rel(c, &s, a, A)) {
    spc_scope_free(&s);
    spc_rel_free(a);
    return 0;
  }
  spc_xj xj;
  spc_xj_init(c, &xj);
  s.xj = &xj;
  spc_sb *w = spc_sb_new();
  spc_conds(c, w, fx, nfx, &s);
  char *ws = spc_fin(c, w), *js = spc_xj_fin(c, &xj);
  spc_sb *b = spc_sb_new();
  spc_sb_appendf(b, "SELECT %s.* FROM (%s) AS %s%s WHERE %s%s", A, a->sql, A, js ? js : "", c->d->t, ws ? ws : "");
  spc_free(ws);
  spc_free(js);
  spc_scope_free(&s);
  return spc_rel_done(c, a, b);
}

spc_rel *spc_union(spc *c, spc_rel *a, spc_rel *b2) {
  a = spc_rel_ids(c, a, 0);
  b2 = spc_rel_ids(c, b2, 0);
  if (!a || !b2) {
    spc_rel_free(a);
    spc_rel_free(b2);
    return 0;
  }
  spc_rel *r = spc_rel_new(c);
  if (!r) {
    spc_rel_free(a);
    spc_rel_free(b2);
    return 0;
  }
  r->g = a->g;
  for (int i = 0; i < a->nv; i++) {
    int j = spc_rel_find(b2, a->v[i]);
    spc_rel_add(c, r, a->v[i], j < 0 || a->m[i] || b2->m[j]);
  }
  for (int j = 0; j < b2->nv; j++)
    if (spc_rel_find(a, b2->v[j]) < 0) spc_rel_add(c, r, b2->v[j], 1);
  spc_sb *b = spc_sb_new();
  for (int side = 0; side < 2; side++) {
    spc_rel *x = side ? b2 : a;
    spc_sb_appendall(b, side ? " UNION ALL SELECT " : "SELECT ");
    int first = 1;
    if (r->g) spc_sep(b, &first), spc_sb_appendall(b, "x.gv_ AS gv_");
    for (int i = 0; i < r->nv; i++) {
      int id = r->v[i];
      spc_sep(b, &first);
      if (spc_rel_find(x, id) >= 0) spc_var_cols(c, b, "x", id, 0, 1);
      else spc_null_cols(c, b, id);
    }
    spc_no_cols(b, first);
    spc_sb_appendf(b, " FROM (%s) AS x", x->sql);
  }
  spc_rel_free(a);
  spc_rel_free(b2);
  return spc_rel_done(c, r, b);
}

static spc_rel *c_minus(spc *c, spc_rel *a, spc_rel *b2) {
  a = spc_rel_ids(c, a, b2);
  b2 = a ? spc_rel_ids(c, b2, a) : b2;
  if (!a || !b2) {
    spc_rel_free(a);
    spc_rel_free(b2);
    return 0;
  }
  spc_sb *ov = spc_sb_new(), *w = spc_sb_new();
  int shared = 0, always = 0;
  for (int i = 0; i < a->nv; i++) {
    int id = a->v[i], j = spc_rel_find(b2, id);
    if (j < 0) continue;
    if (!a->m[i] && !b2->m[j]) always = 1;
    spc_sb_appendf(ov, "%s(a.v%d%s IS NOT NULL AND b.v%d%s IS NOT NULL)", shared++ ? " OR " : "", id, sfx(c, 0), id, sfx(c, 0));
    compat(c, w, "a", "b", id, !a->m[i] && !b2->m[j]);
  }
  char *ovs = spc_fin(c, ov), *ws = spc_fin(c, w);
  if (!shared) {
    spc_free(ovs);
    spc_free(ws);
    spc_rel_free(b2);
    return a;
  }
  spc_sb *b = spc_sb_new();
  spc_sb_appendf(b, "SELECT a.* FROM (%s) AS a WHERE NOT EXISTS (SELECT 1 FROM (%s) AS b WHERE %s", a->sql, b2->sql,
                 a->g ? "a.gv_ = b.gv_ AND " : "");
  if (always) spc_sb_appendall(b, c->d->t);
  else spc_sb_appendf(b, "(%s)", ovs ? ovs : c->d->f);
  spc_sb_appendf(b, "%s)", ws ? ws : "");
  spc_free(ovs);
  spc_free(ws);
  spc_rel_free(b2);
  return spc_rel_done(c, a, b);
}

static int ext_call(spc *c, const sp_node *e, const spc_scope *s) {
  if (!e || e->type == SP_N_EXISTS || e->type == SP_N_NOTEXISTS) return 0;
  int m = 0;
  if (e->type == SP_N_FUNC && e->s && strncmp(e->s, "http://www.w3.org/2001/XMLSchema#", 33) && spc_alias_find(c, e, s, &m) < 0) return 1;
  for (int i = 0; i < e->nkids; i++)
    if (ext_call(c, e->kids[i], s)) return 1;
  return 0;
}

static spc_rel *c_extend(spc *c, spc_rel *a, const sp_node *var, const sp_node *e) {
  if (!a) return 0;
  if (spc_has_call(e, 0) && !(a = spc_with_rn(c, a))) return 0;
  int id = spc_var_id(c, var);
  if (id < 0) {
    spc_rel_free(a);
    return 0;
  }
  if ((e->type == SP_N_IRI || e->type == SP_N_LIT) && spc_rel_find(a, id) < 0) {
    spc_sb *b = spc_sb_new();
    spc_sb_appendall(b, "SELECT ");
    int first = 1;
    spc_rel_cols(c, b, a, "x", 1, &first);
    spc_sep(b, &first);
    if (ns(c) == 1) {
      if (!c->d->const_slots(c, b, e)) {
        spc_free(spc_fin(c, b));
        spc_rel_free(a);
        return 0;
      }
      spc_sb_appendf(b, " AS v%d%s FROM (%s) AS x", id, sfx(c, 0), a->sql);
    } else {
      for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%scolumn%d AS v%d%s", k ? ", " : "", k + 1, id, sfx(c, k));
      spc_sb_appendf(b, " FROM (%s) AS x, (VALUES (", a->sql);
      if (!c->d->const_slots(c, b, e)) {
        spc_free(spc_fin(c, b));
        spc_rel_free(a);
        return 0;
      }
      spc_sb_appendall(b, ")) AS vt");
    }
    spc_rel_add(c, a, id, 0);
    return spc_rel_done(c, a, b);
  }
  spc_scope s = {0};
  char A[16];
  spc_fresh(c, A, sizeof A, 'e');
  if (!spc_scope_rel(c, &s, a, A)) {
    spc_scope_free(&s);
    spc_rel_free(a);
    return 0;
  }
  spc_xj xj;
  spc_xj_init(c, &xj);
  s.xj = &xj;
  int f = -1;
  spc_sb *t = spc_sb_new();
  if (c->d->val && spc_rel_find(a, id) < 0) f = c->d->val(c, t, e, &s);
  if (f < 0) {
    spc_free(spc_fin(c, t));
    t = spc_sb_new();
    c->d->expr(c, t, e, &s);
  }
  char *ex = spc_fin(c, t), *js = spc_xj_fin(c, &xj);
  const char *fence = c->d->flavor == SPC_PG && ext_call(c, e, &s) ? " OFFSET 0" : "";
  spc_sb *b = spc_sb_new();
  if (f >= 0) {
    spc_sb_appendf(b, "SELECT %s.*, %s AS v%d FROM (%s) AS %s%s%s", A, ex ? ex : "", id, a->sql, A, js ? js : "", fence);
  } else {
    spc_sb_appendall(b, "SELECT ");
    int first = 1;
    spc_rel_cols(c, b, a, "x", 1, &first);
    spc_sep(b, &first);
    for (int k = 0; k < ns(c); k++) {
      if (k) spc_sb_appendall(b, ", ");
      c->d->slot_of(c, b, "x.e_", k);
      spc_sb_appendf(b, " AS v%d%s", id, sfx(c, k));
    }
    spc_sb_appendf(b, " FROM (SELECT %s.*, %s AS e_ FROM (%s) AS %s%s%s) AS x", A, ex ? ex : "", a->sql, A, js ? js : "", fence);
  }
  spc_free(ex);
  spc_free(js);
  spc_scope_free(&s);
  if (spc_rel_find(a, id) < 0) spc_rel_addf(c, a, id, 1, f > 0 ? f : 0);
  return spc_rel_done(c, a, b);
}

static spc_rel *c_table(spc *c, const sp_node *v, const sp_node *g) {
  spc_rel *r = spc_rel_new(c);
  if (!r) return 0;
  const sp_node *vars = v->kids[0];
  int nrows = v->nkids - 1, n = ns(c);
  for (int i = 0; i < vars->nkids; i++) {
    int maybe = 0;
    for (int j = 1; j < v->nkids; j++) maybe |= v->kids[j]->kids[i]->type == SP_N_UNDEF;
    int id = spc_var_id(c, vars->kids[i]);
    if (id < 0 || spc_rel_find(r, id) >= 0) continue;
    spc_rel_add(c, r, id, maybe);
  }
  spc_sb *b = spc_sb_new();
  spc_sb_appendall(b, "SELECT ");
  int first = 1;
  for (int i = 0; i < vars->nkids; i++) {
    int id = spc_var_id(c, vars->kids[i]), dup = 0;
    for (int j = 0; j < i; j++) dup |= spc_var_id(c, vars->kids[j]) == id;
    if (dup) continue;
    spc_sep(b, &first);
    if (nrows)
      for (int k = 0; k < n; k++) spc_sb_appendf(b, "%scolumn%d AS v%d%s", k ? ", " : "", n * i + k + 1, id, sfx(c, k));
    else spc_null_cols(c, b, id);
  }
  spc_no_cols(b, first);
  if (!nrows) {
    spc_sb_appendf(b, " WHERE %s", c->d->f);
  } else {
    spc_sb_appendall(b, " FROM (VALUES ");
    for (int j = 1; j < v->nkids && !c->rc; j++) {
      const sp_node *row = v->kids[j];
      spc_sb_appendall(b, j > 1 ? ", (" : "(");
      if (!vars->nkids) spc_sb_appendall(b, "1");
      for (int i = 0; i < row->nkids; i++) {
        const sp_node *t = row->kids[i];
        if (i) spc_sb_appendall(b, ", ");
        if (t->type == SP_N_UNDEF) {
          for (int k = 0; k < n; k++) spc_sb_appendf(b, "%s%s", k ? ", " : "", c->d->null_slot[k]);
          continue;
        }
        if (!c->d->const_slots(c, b, t)) break;
      }
      spc_sb_appendchar(b, 1, ')');
    }
    spc_sb_appendall(b, ") AS vt");
  }
  return spc_graft(c, spc_rel_done(c, r, b), g);
}

void spc_corr(spc *c, spc_sb *w, int id, const char *const *inner, int site) {
  for (spc_ex *e = c->ex; e; e = e->up) {
    const char *o[2] = {spc_scope_slot(e->s, id, 0), ns(c) > 1 ? spc_scope_slot(e->s, id, 1) : 0};
    if (!o[0]) continue;
    c->d->corr(c, w, id, inner, o, spc_scope_maybe(e->s, id), site);
    return;
  }
}

static spc_rel *c_graph(spc *c, const sp_node *x, const sp_node *g) {
  const sp_node *gt = x->kids[0];
  sp_node *gn = (sp_node *)gt;
  if (gt->type == SP_N_VAR) {
    int gid = spc_var_id(c, gt);
    if (gid < 0) return 0;
  }
  spc_rel *in = spc_rel_ids(c, spc_compile(c, x->kids[1], gn), 0);
  if (!in) return 0;
  spc_rel *r = spc_rel_new(c);
  if (!r) {
    spc_rel_free(in);
    return 0;
  }
  int gid = gt->type == SP_N_VAR ? spc_var_id(c, gt) : -1;
  spc_sb *b = spc_sb_new();
  spc_sb_appendall(b, "SELECT ");
  int first = 1;
  for (int i = 0; i < in->nv; i++) {
    if (in->v[i] == gid) continue;
    spc_sep(b, &first);
    spc_var_cols(c, b, "r", in->v[i], 0, 1);
    spc_rel_add(c, r, in->v[i], in->m[i]);
  }
  if (gid >= 0) {
    spc_sep(b, &first);
    c->d->graph_slots(c, b, "r.gv_", gid);
    spc_rel_add(c, r, gid, 0);
  }
  spc_no_cols(b, first);
  spc_sb_appendf(b, " FROM (%s) AS r WHERE %s", in->sql, c->d->t);
  if (gid >= 0 && spc_rel_find(in, gid) >= 0) {
    char *x0 = spc_col(c, "r", gid, 0), *x1 = ns(c) > 1 ? spc_col(c, "r", gid, 1) : 0;
    const char *sl[2] = {x0, x1};
    spc_sb_appendall(b, " AND ");
    c->d->graph_match(c, b, sl, "r.gv_");
    spc_free(x0);
    spc_free(x1);
  }
  if (gid >= 0) {
    spc_sb *gs = spc_sb_new();
    c->d->graph_slots(c, gs, "r.gv_", -1);
    char *all = spc_fin(c, gs);
    char *parts[2] = {all, 0};
    if (all && ns(c) > 1) {
      char *comma = strstr(all, ", ");
      if (comma) *comma = 0, parts[1] = comma + 2;
    }
    const char *in2[2] = {parts[0], parts[1]};
    if (all) spc_corr(c, b, gid, in2, 1);
    else spc_oom(c);
    spc_free(all);
  }
  spc_rel_free(in);
  return spc_graft(c, spc_rel_done(c, r, b), g);
}

static void cols_of(spc *c, spc_sb *b, const char *al, const char *pre) {
  for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s%s%s%s%s", k ? ", " : "", al ? al : "", al ? "." : "", pre, sfx(c, k));
}

static void pairs(spc *c, spc_sb *b, const sp_node *p, const sp_node *ss, const sp_node *so, const sp_node *g);

static void zero_sql(spc *c, spc_sb *b, const sp_node *ss, const sp_node *so, const sp_node *g) {
  const sp_node *seed = ss ? ss : so;
  if (seed) {
    int n = ns(c);
    spc_sb_appendall(b, "SELECT ");
    for (int k = 0; k < n; k++) spc_sb_appendf(b, "column%d AS s%s, ", k + 1, sfx(c, k));
    for (int k = 0; k < n; k++) spc_sb_appendf(b, "column%d AS o%s, ", k + 1, sfx(c, k));
    if (g) {
      spc_sb_appendall(b, "n.gv_ AS gv FROM (VALUES (");
      c->d->const_slots(c, b, seed);
      spc_sb_appendall(b, ")) AS z, (");
      c->m->names(c, b, g);
      spc_sb_appendall(b, ") AS n");
    } else {
      spc_sb_appendf(b, "%s AS gv FROM (VALUES (", c->m->gdefault);
      c->d->const_slots(c, b, seed);
      spc_sb_appendall(b, ")) AS z");
    }
    return;
  }
  c->m->nodes(c, b, g);
}

static void closure_sql(spc *c, spc_sb *b, const sp_node *p, const sp_node *ss, const sp_node *so, const sp_node *g) {
  int u = ++c->al, back = !ss && so;
  spc_sb *cl = spc_sb_new();
  spc_sb_appendall(cl, "(");
  cols_of(c, cl, 0, "s");
  spc_sb_appendall(cl, ", ");
  cols_of(c, cl, 0, "o");
  spc_sb_appendall(cl, ", gv)");
  char *colist = spc_fin(c, cl);
  if (!colist) return;
  spc_sb_appendf(b, "SELECT * FROM (WITH RECURSIVE st%d%s AS %s(", u, colist, c->d->flavor == SPC_SQLITE ? "MATERIALIZED " : "");
  pairs(c, b, p, 0, 0, g);
  spc_sb_appendf(b, "), r%d%s AS (SELECT * FROM (", u, colist);
  pairs(c, b, p, ss, back ? so : 0, g);
  char st[16], rr[16];
  snprintf(st, sizeof st, "st%d", u);
  snprintf(rr, sizeof rr, "r%d", u);
  spc_sb_appendf(b, ") AS seed%d UNION SELECT ", u);
  if (back) {
    cols_of(c, b, st, "s");
    spc_sb_appendall(b, ", ");
    cols_of(c, b, rr, "o");
    spc_sb_appendf(b, ", %s.gv FROM %s JOIN %s ON ", rr, rr, st);
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s.o%s = %s.s%s AND ", st, sfx(c, k), rr, sfx(c, k));
  } else {
    cols_of(c, b, rr, "s");
    spc_sb_appendall(b, ", ");
    cols_of(c, b, st, "o");
    spc_sb_appendf(b, ", %s.gv FROM %s JOIN %s ON ", rr, rr, st);
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s.s%s = %s.o%s AND ", st, sfx(c, k), rr, sfx(c, k));
  }
  spc_sb_appendf(b, "%s.gv = %s.gv) SELECT * FROM %s) AS cl%d", st, rr, rr, u);
  spc_free(colist);
}

static void pairs(spc *c, spc_sb *b, const sp_node *p, const sp_node *ss, const sp_node *so, const sp_node *g) {
  if (c->rc) return;
  switch (p->type) {
  case SP_N_IRI: c->m->pairs(c, b, p, ss, so, g); return;
  case SP_N_PATH_INV:
    spc_sb_appendall(b, "SELECT ");
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "o%s AS s%s, ", sfx(c, k), sfx(c, k));
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "s%s AS o%s, ", sfx(c, k), sfx(c, k));
    spc_sb_appendf(b, "gv FROM (");
    pairs(c, b, p->kids[0], so, ss, g);
    spc_sb_appendf(b, ") AS inv%d", ++c->al);
    return;
  case SP_N_PATH_SEQ: {
    int u0 = c->al + 1;
    c->al += p->nkids;
    char a0[16], an[16];
    snprintf(a0, sizeof a0, "p%d", u0);
    snprintf(an, sizeof an, "p%d", u0 + p->nkids - 1);
    spc_sb_appendall(b, "SELECT ");
    cols_of(c, b, a0, "s");
    spc_sb_appendall(b, ", ");
    cols_of(c, b, an, "o");
    spc_sb_appendf(b, ", %s.gv FROM ", a0);
    for (int i = 0; i < p->nkids; i++) {
      spc_sb_appendall(b, i ? " JOIN (" : "(");
      pairs(c, b, p->kids[i], i == 0 ? ss : 0, i == p->nkids - 1 ? so : 0, g);
      spc_sb_appendf(b, ") AS p%d", u0 + i);
      if (i) {
        spc_sb_appendall(b, " ON ");
        for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "p%d.s%s = p%d.o%s AND ", u0 + i, sfx(c, k), u0 + i - 1, sfx(c, k));
        spc_sb_appendf(b, "p%d.gv = p%d.gv", u0 + i, u0 + i - 1);
      }
    }
    return;
  }
  case SP_N_PATH_ALT:
    for (int i = 0; i < p->nkids; i++) {
      spc_sb_appendall(b, i ? " UNION ALL SELECT * FROM (" : "SELECT * FROM (");
      pairs(c, b, p->kids[i], ss, so, g);
      spc_sb_appendf(b, ") AS alt%d", ++c->al);
    }
    return;
  case SP_N_PATH_NPS: {
    sp_node **f = spc_malloc(sizeof *f * (size_t)(p->nkids + 1)), **inv = spc_malloc(sizeof *inv * (size_t)(p->nkids + 1));
    int nf = 0, ni = 0;
    if (!f || !inv) {
      spc_free(f);
      spc_free(inv);
      spc_oom(c);
      return;
    }
    for (int i = 0; i < p->nkids; i++) {
      if (p->kids[i]->type == SP_N_PATH_INV) inv[ni++] = p->kids[i]->kids[0];
      else f[nf++] = p->kids[i];
    }
    if (nf || !ni) c->m->nps(c, b, f, nf, ss, so, g, 0);
    if (nf && ni) spc_sb_appendall(b, " UNION ALL ");
    if (ni) c->m->nps(c, b, inv, ni, ss, so, g, 1);
    spc_free(f);
    spc_free(inv);
    return;
  }
  case SP_N_PATH_ZOO:
  case SP_N_PATH_ZOM:
    spc_sb_appendall(b, "SELECT DISTINCT * FROM (");
    zero_sql(c, b, ss, so, g);
    spc_sb_appendall(b, " UNION ALL SELECT * FROM (");
    c->rep++;
    if (p->type == SP_N_PATH_ZOO) pairs(c, b, p->kids[0], ss, so, g);
    else if (!(c->m->closure && c->m->closure(c, b, p->kids[0], ss, so, g, 0))) closure_sql(c, b, p->kids[0], ss, so, g);
    c->rep--;
    {
      int za = ++c->al, zb = ++c->al;
      spc_sb_appendf(b, ") AS z%d) AS zz%d", za, zb);
    }
    return;
  case SP_N_PATH_OOM:
    if (c->m->closure && c->m->closure(c, b, p->kids[0], ss, so, g, 0)) return;
    c->rep++;
    closure_sql(c, b, p->kids[0], ss, so, g);
    c->rep--;
    return;
  }
  spc_error(c, spc_mprintf("internal: unexpected path node %d", p->type));
}

static spc_rel *c_path(spc *c, const sp_node *x, const sp_node *g) {
  const sp_node *s = x->kids[0], *o = x->kids[2];
  if (c->m->path_check && !c->m->path_check(c, s, x->kids[1], o)) return 0;
  spc_rel *r = spc_rel_new(c);
  if (!r) return 0;
  r->g = g != 0;
  int u = ++c->al;
  char P[16];
  snprintf(P, sizeof P, "p%d", u);
  spc_sb *b = spc_sb_new(), *w = spc_sb_new();
  spc_sb_appendall(b, "SELECT ");
  int first = 1;
  if (g) spc_sep(b, &first), spc_sb_appendf(b, "%s.gv AS gv_", P);
  int sid = spc_is_const(s) ? -1 : spc_var_id(c, s), oid = spc_is_const(o) ? -1 : spc_var_id(c, o);
  if (sid >= 0) {
    spc_sep(b, &first);
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s%s.s%s AS v%d%s", k ? ", " : "", P, sfx(c, k), sid, sfx(c, k));
    spc_rel_add(c, r, sid, 0);
  }
  if (oid >= 0 && oid != sid) {
    spc_sep(b, &first);
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s%s.o%s AS v%d%s", k ? ", " : "", P, sfx(c, k), oid, sfx(c, k));
    spc_rel_add(c, r, oid, 0);
  }
  spc_no_cols(b, first);
  spc_sb_appendf(w, " WHERE %s", c->d->t);
  if (oid >= 0 && oid == sid)
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(w, " AND %s.s%s = %s.o%s", P, sfx(c, k), P, sfx(c, k));
  for (int e = 0; e < 2; e++) {
    int id = e ? oid : sid;
    if (id < 0 || (e && oid == sid)) continue;
    char *x0 = spc_mprintf("%s.%c%s", P, e ? 'o' : 's', sfx(c, 0)), *x1 = ns(c) > 1 ? spc_mprintf("%s.%c%s", P, e ? 'o' : 's', sfx(c, 1)) : 0;
    const char *in[2] = {x0, x1};
    if (x0 && (x1 || ns(c) < 2)) spc_corr(c, w, id, in, 0);
    else spc_oom(c);
    spc_free(x0);
    spc_free(x1);
  }
  for (int e = 0; e < 2; e++) {
    const sp_node *n = e ? o : s;
    if (!spc_is_const(n)) continue;
    char col[24];
    snprintf(col, sizeof col, "%s.%c", P, e ? 'o' : 's');
    if (!c->m->path_const(c, w, n, col)) break;
  }
  spc_sb_appendall(b, " FROM (");
  pairs(c, b, x->kids[1], spc_is_const(s) ? s : 0, spc_is_const(o) ? o : 0, g);
  spc_sb_appendf(b, ") AS %s", P);
  char *ws = spc_fin(c, w);
  if (ws) spc_sb_appendall(b, ws);
  spc_free(ws);
  return spc_rel_done(c, r, b);
}

int spc_outer_has(spc *c, const spc_scope *s, int id) {
  if (spc_scope_slot(s, id, 0)) return 1;
  for (spc_ex *e = c->ex; e; e = e->up)
    if (spc_scope_slot(e->s, id, 0)) return 1;
  return 0;
}

static int ex_reject(spc *c, const char *what, const sp_node *v, int issue) {
  return spc_error(c, spc_mprintf("unsupported: EXISTS: %s ?%s, which the solution being filtered may bind; SPARQL 1.1 "
                                  "substitution is ill-defined there (SEP-0007 issue %d, PLAN \xC2\xA7" "1)",
                                  what, v->s, issue));
}

static int mentions(spc *c, const sp_node *n, const spc_scope *s, const sp_node **hit) {
  if (n->type == SP_N_VAR) {
    int id = spc_var_id(c, n);
    if (id >= 0 && spc_outer_has(c, s, id)) return *hit = n, 1;
    return 0;
  }
  for (int i = 0; i < n->nkids; i++)
    if (mentions(c, n->kids[i], s, hit)) return 1;
  return 0;
}

static int bound_check(spc *c, const sp_node *n, const spc_scope *s) {
  if (n->type == SP_N_CALL && n->op == SP_F_BOUND && n->kids[0]->type == SP_N_VAR) {
    int id = spc_var_id(c, n->kids[0]);
    if (id >= 0 && spc_outer_has(c, s, id)) return ex_reject(c, "BOUND tests", n->kids[0], 2);
  }
  if (n->type == SP_N_EXISTS || n->type == SP_N_NOTEXISTS) return 1;
  for (int i = 0; i < n->nkids; i++)
    if (!bound_check(c, n->kids[i], s)) return 0;
  return 1;
}

static int iadd(spc *c, int **v, int *n, int id) {
  if (id < 0) return 0;
  for (int i = 0; i < *n; i++)
    if ((*v)[i] == id) return 1;
  int *nv = spc_realloc(*v, sizeof *nv * (size_t)(*n + 1));
  if (!nv) return spc_oom(c);
  *v = nv;
  nv[(*n)++] = id;
  return 1;
}

static void alg_vars(spc *c, const sp_node *x, int **v, int *n) {
  if (!x || c->rc) return;
  switch (x->type) {
  case SP_A_BGP:
    for (int i = 0; i < x->nkids; i++)
      for (int p = 0; p < 3; p++) {
        const sp_node *t = x->kids[i]->kids[p];
        if (t->type == SP_N_VAR || t->type == SP_N_BNODE) iadd(c, v, n, spc_var_id(c, t));
      }
    return;
  case SP_A_PATH:
    for (int p = 0; p < 3; p += 2) {
      const sp_node *t = x->kids[p];
      if (t->type == SP_N_VAR || t->type == SP_N_BNODE) iadd(c, v, n, spc_var_id(c, t));
    }
    return;
  case SP_A_EXTEND:
    iadd(c, v, n, spc_var_id(c, x->kids[1]));
    alg_vars(c, x->kids[0], v, n);
    return;
  case SP_A_GRAPH:
    if (x->kids[0]->type == SP_N_VAR) iadd(c, v, n, spc_var_id(c, x->kids[0]));
    alg_vars(c, x->kids[1], v, n);
    return;
  case SP_A_TABLE:
    for (int i = 0; i < x->kids[0]->nkids; i++) iadd(c, v, n, spc_var_id(c, x->kids[0]->kids[i]));
    return;
  case SP_A_MINUS: alg_vars(c, x->kids[0], v, n); return;
  case SP_A_PROJECT:
    for (int i = 0; i < x->kids[1]->nkids; i++) iadd(c, v, n, spc_var_id(c, x->kids[1]->kids[i]));
    return;
  case SP_A_GROUP:
    for (int i = 0; i < x->kids[1]->nkids; i++)
      if (x->kids[1]->kids[i]->type == SP_N_VAR) iadd(c, v, n, spc_var_id(c, x->kids[1]->kids[i]));
    for (int i = 0; i < x->kids[2]->nkids; i++) iadd(c, v, n, spc_var_id(c, x->kids[2]->kids[i]->kids[1]));
    return;
  case SP_A_JOIN:
  case SP_A_LEFTJOIN:
  case SP_A_UNION:
    alg_vars(c, x->kids[0], v, n);
    alg_vars(c, x->kids[1], v, n);
    return;
  case SP_A_FILTER:
  case SP_A_ORDER:
  case SP_A_DISTINCT:
  case SP_A_REDUCED:
  case SP_A_SLICE:
  case SP_A_SERVICE: alg_vars(c, x->kids[x->type == SP_A_SERVICE], v, n); return;
  }
}

static int ex_check(spc *c, const sp_node *x, const spc_scope *s) {
  if (!x || c->rc) return !c->rc;
  if (x->type == SP_A_FILTER)
    for (int i = 1; i < x->nkids; i++)
      if (!bound_check(c, x->kids[i], s)) return 0;
  if (x->type == SP_A_LEFTJOIN && x->nkids > 2 && !bound_check(c, x->kids[2], s)) return 0;
  if (x->type == SP_A_EXTEND && !bound_check(c, x->kids[2], s)) return 0;
  switch (x->type) {
  case SP_A_EXTEND: {
    int id = spc_var_id(c, x->kids[1]);
    if (id >= 0 && spc_outer_has(c, s, id)) return ex_reject(c, "BIND assigns", x->kids[1], 2);
    return ex_check(c, x->kids[0], s);
  }
  case SP_A_TABLE:
    for (int i = 0; i < x->kids[0]->nkids; i++) {
      int id = spc_var_id(c, x->kids[0]->kids[i]);
      if (id >= 0 && spc_outer_has(c, s, id)) return ex_reject(c, "VALUES assigns", x->kids[0]->kids[i], 2);
    }
    return 1;
  case SP_A_PROJECT: {
    const sp_node *pv = x->kids[1], *hit = 0;
    for (int i = 0; i < pv->nkids; i++) {
      int id = spc_var_id(c, pv->kids[i]);
      if (id >= 0 && spc_outer_has(c, s, id)) return ex_reject(c, "a subquery projects", pv->kids[i], 2);
    }
    if (mentions(c, x->kids[0], s, &hit)) return ex_reject(c, "a subquery uses", hit, 5);
    return !c->rc;
  }
  case SP_A_MINUS: {
    int *l = 0, *r = 0, nl = 0, nr = 0, bad = -1;
    alg_vars(c, x->kids[0], &l, &nl);
    alg_vars(c, x->kids[1], &r, &nr);
    for (int i = 0; i < nl && bad < 0; i++)
      for (int j = 0; j < nr && bad < 0; j++)
        if (l[i] == r[j] && spc_outer_has(c, s, l[i])) bad = l[i];
    spc_free(l);
    spc_free(r);
    if (bad >= 0) {
      sp_node v = {.type = SP_N_VAR, .s = c->vn[bad] + 1};
      return ex_reject(c, "MINUS shares", &v, 4);
    }
    break;
  }
  case SP_A_BGP:
  case SP_A_PATH: return 1;
  }
  for (int i = 0; i < x->nkids; i++)
    if (x->kids[i]->type >= SP_A_BGP && !ex_check(c, x->kids[i], s)) return 0;
  return 1;
}

void spc_src_ref(spc *c, spc_sb *b, char *sql) {
  spc_ex *e = c->ex;
  if (!sql) {
    spc_oom(c);
    return;
  }
  for (int i = 0; i < e->nsrc; i++)
    if (!strcmp(e->src[i], sql)) {
      spc_free(sql);
      spc_sb_appendf(b, "%s", strchr(e->src[i], 0) + 1);
      return;
    }
  char **nsrc = spc_realloc(e->src, sizeof *nsrc * (size_t)(e->nsrc + 1));
  if (!nsrc) {
    spc_free(sql);
    spc_oom(c);
    return;
  }
  e->src = nsrc;
  int u = ++c->al;
  size_t n = strlen(sql);
  char *ent = spc_realloc(sql, n + 32);
  if (!ent) {
    spc_free(sql);
    spc_oom(c);
    return;
  }
  snprintf(ent + n + 1, 31, "t%d", u);
  e->src[e->nsrc++] = ent;
  spc_sb_appendf(e->cte, "%s%s AS %s(%s)", e->nsrc > 1 ? ", " : "WITH ", ent + n + 1, c->d->flavor == SPC_SQLITE ? "MATERIALIZED " : "", ent);
  spc_sb_appendall(b, ent + n + 1);
}

void spc_exists(spc *c, spc_sb *b, const sp_node *n, const spc_scope *s) {
  const sp_node *x = n->kids[0];
  if (c->strict_exists && !ex_check(c, x, s)) return;
  spc_ex e = {s, c->ex, spc_sb_new(), 0, 0};
  const sp_node *g = c->curg;
  c->ex = &e;
  spc_rel *r = spc_rel_ids(c, spc_compile(c, x, g), 0);
  c->ex = e.up;
  for (int i = 0; i < e.nsrc; i++) spc_free(e.src[i]);
  spc_free(e.src);
  char *cte = spc_fin(c, e.cte);
  if (!r || c->rc) {
    spc_free(cte);
    spc_rel_free(r);
    return;
  }
  int u = ++c->al;
  spc_sb *cond = spc_sb_new();
  spc_sb_appendf(cond, "%sEXISTS (%s%sSELECT 1 FROM (%s) AS x%d WHERE %s", n->type == SP_N_NOTEXISTS ? "NOT " : "", cte && *cte ? cte : "",
                 cte && *cte ? " " : "", r->sql, u, c->d->t);
  spc_free(cte);
  if (r->g && s->gv) spc_sb_appendf(cond, " AND x%d.gv_ = %s", u, s->gv);
  if (!c->strict_exists) {
    char X[16];
    snprintf(X, sizeof X, "x%d", u);
    for (int i = 0; i < r->nv; i++) {
      char *ox[2] = {0, 0};
      if (!spc_var_slots(c, s, r->v[i], ox)) continue;
      char *ix = spc_col(c, X, r->v[i], 0);
      spc_sb_appendf(cond, " AND (%s IS NULL OR %s IS NULL OR %s = %s)", ox[0], ix, ix, ox[0]);
      spc_free(ix);
      spc_var_slots_free(c, ox);
    }
  }
  spc_sb_appendall(cond, ")");
  char *cs = spc_fin(c, cond);
  if (cs) c->d->bool_term(c, b, cs);
  spc_free(cs);
  spc_rel_free(r);
}

static void free_vars(spc *c, const sp_node *n, int **v, int *nv) {
  if (!n || c->rc || n->type == SP_N_AGG || n->type == SP_N_EXISTS || n->type == SP_N_NOTEXISTS) return;
  if (n->type == SP_N_VAR) {
    iadd(c, v, nv, spc_var_id(c, n));
    return;
  }
  for (int i = 0; i < n->nkids; i++) free_vars(c, n->kids[i], v, nv);
}

static int gfree_add(spc *c, const sp_node *grp, const sp_node *e) {
  const sp_node **ng = spc_realloc(c->gfree, sizeof *ng * (size_t)(c->ngfree + 1) * 2);
  if (!ng) return spc_oom(c);
  c->gfree = ng;
  ng[c->ngfree * 2] = grp;
  ng[c->ngfree * 2 + 1] = e;
  c->ngfree++;
  return 1;
}

static void group_pre(spc *c, const sp_node *x, const sp_node **pend, int np) {
  if (!x || c->rc) return;
  const sp_node *add[64];
  int na = 0;
  switch (x->type) {
  case SP_A_GROUP:
    for (int i = 0; i < np; i++) gfree_add(c, x, pend[i]);
    group_pre(c, x->kids[0], 0, 0);
    return;
  case SP_A_FILTER:
  case SP_A_ORDER:
    for (int i = 1; i < x->nkids && na < 64; i++) add[na++] = x->kids[i];
    break;
  case SP_A_EXTEND:
    add[na++] = x->kids[2];
    break;
  case SP_A_PROJECT: np = 0; break;
  case SP_A_DISTINCT:
  case SP_A_REDUCED:
  case SP_A_SLICE: break;
  case SP_A_JOIN:
    if (x->kids[1]->type == SP_A_TABLE) {
      group_pre(c, x->kids[0], pend, np);
      return;
    }
    np = 0;
    break;
  default: np = 0;
  }
  const sp_node *all[256];
  int n = 0;
  for (int i = 0; i < np && n < 256; i++) all[n++] = pend[i];
  for (int i = 0; i < na && n < 256; i++) all[n++] = add[i];
  for (int i = 0; i < x->nkids; i++)
    if (x->kids[i]->type >= SP_A_BGP) group_pre(c, x->kids[i], i == 0 ? all : 0, i == 0 ? n : 0);
  for (int i = 0; i < x->nkids; i++)
    if (x->kids[i]->type < SP_A_BGP) {
      const sp_node *stack[256];
      int sn = 0;
      stack[sn++] = x->kids[i];
      while (sn) {
        const sp_node *e = stack[--sn];
        if ((e->type == SP_N_EXISTS || e->type == SP_N_NOTEXISTS) && e->nkids) group_pre(c, e->kids[0], 0, 0);
        for (int k = 0; k < e->nkids && sn < 256; k++)
          if (e->kids[k]->type < SP_A_BGP) stack[sn++] = e->kids[k];
      }
    }
}

static spc_rel *c_group(spc *c, spc_rel *r, const sp_node *x, const sp_node *g) {
  if (!r) return 0;
  const sp_node *keys = x->kids[1], *aggs = x->kids[2];
  int rn = 0;
  for (int i = 0; i < aggs->nkids; i++) rn |= spc_has_call(aggs->kids[i]->kids[0], 0);
  if (c->rc || (rn && !(r = spc_with_rn(c, r)))) {
    spc_rel_free(r);
    return 0;
  }
  int graphwise = !keys->nkids && r->g;
  char G[16];
  spc_fresh(c, G, sizeof G, 'g');
  spc_scope s = {0};
  spc_rel *out = spc_rel_new(c);
  if (!out || !spc_scope_rel(c, &s, r, G)) {
    spc_scope_free(&s);
    spc_rel_free(out);
    spc_rel_free(r);
    return 0;
  }
  out->g = r->g;
  spc_xj xj;
  spc_xj_init(c, &xj);
  s.xj = &xj;
  spc_sb *b = spc_sb_new(), *kb = spc_sb_new();
  spc_sb_appendall(b, "SELECT ");
  int first = 1, kfirst = 1;
  if (r->g) {
    spc_sep(b, &first);
    spc_sb_appendf(b, "%s.gv_ AS gv_", graphwise ? "n" : G);
    spc_sep(kb, &kfirst);
    spc_sb_appendf(kb, "%s.gv_", graphwise ? "n" : G);
  }
  for (int i = 0; i < keys->nkids; i++) {
    const sp_node *k = keys->kids[i];
    if (k->type != SP_N_VAR) {
      spc_sep(kb, &kfirst);
      c->d->expr(c, kb, k, &s);
      continue;
    }
    int id = spc_var_id(c, k);
    if (id < 0 || spc_rel_find(out, id) >= 0) continue;
    spc_sep(b, &first);
    if (spc_rel_find(r, id) >= 0) {
      spc_var_cols(c, b, G, id, 0, 1);
      spc_sep(kb, &kfirst);
      spc_var_cols(c, kb, G, id, 0, 0);
    } else {
      spc_null_cols(c, b, id);
    }
    spc_rel_addf(c, out, id, 1, spc_rel_form(r, id));
  }
  const char *filt = graphwise ? " FILTER (WHERE m_ IS NOT NULL)" : "";
  int *fv = 0, nfv = 0;
  for (int i = 0; i < c->ngfree; i++)
    if (c->gfree[i * 2] == x) free_vars(c, c->gfree[i * 2 + 1], &fv, &nfv);
  for (int i = 0; i < nfv; i++) {
    if (spc_rel_find(out, fv[i]) >= 0 || spc_rel_find(r, fv[i]) < 0) continue;
    spc_sep(b, &first);
    char *sl[2] = {spc_col(c, G, fv[i], 0), ns(c) > 1 ? spc_col(c, G, fv[i], 1) : 0};
    const char *csl[2] = {sl[0], sl[1]};
    int sf = c->d->sample_val && sl[0] ? c->d->sample_val(c, b, sl[0], spc_rel_form(r, fv[i]), filt) : -1;
    if (sf < 0) c->d->sample(c, b, csl, filt);
    spc_free(sl[0]);
    spc_free(sl[1]);
    spc_sb_appendf(b, " AS s%d", fv[i]);
    if (sf < 0) spc_rel_add(c, out, fv[i], 2);
    else spc_rel_addf(c, out, fv[i], 3, sf);
  }
  for (int i = 0; i < aggs->nkids && !c->rc; i++) {
    const sp_node *ag = aggs->kids[i]->kids[0];
    int id = spc_var_id(c, aggs->kids[i]->kids[1]);
    spc_sep(b, &first);
    c->d->agg(c, b, ag, &s, r, G, filt, graphwise);
    spc_sb_appendf(b, " AS a%d", id);
  }
  spc_no_cols(b, first);
  char *ks = spc_fin(c, kb), *js = spc_xj_fin(c, &xj);
  if (graphwise) {
    spc_sb_appendall(b, " FROM (");
    c->m->names(c, b, g);
    spc_sb_appendf(b, ") AS n LEFT JOIN (SELECT %s.*, 1 AS m_ FROM (%s) AS %s) AS %s ON %s.gv_ = n.gv_", G, r->sql, G, G, G);
  } else {
    spc_sb_appendf(b, " FROM (%s) AS %s", r->sql, G);
  }
  if (js) spc_sb_appendall(b, js);
  spc_free(js);
  if (!kfirst && ks) spc_sb_appendf(b, " GROUP BY %s", ks);
  else if (keys->nkids && c->d->flavor == SPC_SQLITE) spc_sb_appendall(b, " GROUP BY NULL");
  else if (keys->nkids) spc_sb_appendall(b, " GROUP BY ()");
  spc_free(ks);
  spc_scope_free(&s);
  char *inner = spc_fin(c, b);
  b = spc_sb_new();
  spc_sb_appendall(b, "SELECT ");
  first = 1;
  if (out->g) spc_sep(b, &first), spc_sb_appendall(b, "x.gv_ AS gv_");
  for (int i = 0; i < out->nv; i++) {
    int id = out->v[i];
    spc_sep(b, &first);
    if (out->m[i] == 2) {
      char t[32];
      snprintf(t, sizeof t, "x.s%d", id);
      for (int k = 0; k < ns(c); k++) {
        if (k) spc_sb_appendall(b, ", ");
        c->d->slot_of(c, b, t, k);
        spc_sb_appendf(b, " AS v%d%s", id, sfx(c, k));
      }
      out->m[i] = 1;
    } else {
      spc_var_cols(c, b, "x", id, 0, 1);
      if (out->m[i] == 3) out->m[i] = 1;
    }
  }
  spc_free(fv);
  for (int i = 0; i < aggs->nkids; i++) {
    int id = spc_var_id(c, aggs->kids[i]->kids[1]);
    char t[32];
    snprintf(t, sizeof t, "x.a%d", id);
    spc_sep(b, &first);
    int af = c->d->agg_form ? c->d->agg_form(c, aggs->kids[i]->kids[0]) : 0;
    if (af > 0) {
      spc_sb_appendf(b, "%s AS v%d", t, id);
    } else {
      for (int k = 0; k < ns(c); k++) {
        if (k) spc_sb_appendall(b, ", ");
        c->d->slot_of(c, b, t, k);
        spc_sb_appendf(b, " AS v%d%s", id, sfx(c, k));
      }
    }
    spc_rel_addf(c, out, id, 1, af > 0 ? af : 0);
  }
  spc_no_cols(b, first);
  spc_sb_appendf(b, " FROM (%s) AS x", inner ? inner : "");
  spc_free(inner);
  spc_rel_free(r);
  return spc_rel_done(c, out, b);
}

static int key_only(spc *c, const sp_node *e, const sp_node *keys) {
  if (spc_has_call(e, 0) || spc_has_call(e, 1) || spc_has_call(e, 2)) return 0;
  int *v = 0, nv = 0, ok = 1;
  free_vars(c, e, &v, &nv);
  for (int i = 0; i < nv && ok; i++) {
    int hit = 0;
    for (int k = 0; k < keys->nkids && !hit; k++) hit = keys->kids[k]->type == SP_N_VAR && spc_var_id(c, keys->kids[k]) == v[i];
    ok = hit;
  }
  spc_free(v);
  return ok && nv > 0 && !c->rc;
}

static void and_split(const sp_node *e, const sp_node **out, int *n, int cap) {
  if (e->type == SP_N_AND && e->nkids == 2) {
    and_split(e->kids[0], out, n, cap);
    and_split(e->kids[1], out, n, cap);
  } else if (*n < cap) {
    out[(*n)++] = e;
  }
}

static spc_rel *c_group_lift(spc *c, const sp_node *x, const sp_node *g) {
  const sp_node *f = x->kids[0], *all[64], *keep[64], *lift[64];
  int na = 0, nk = 0, nl = 0, full = 1;
  if (f->type == SP_A_FILTER && x->kids[1]->nkids)
    for (int i = 1; i < f->nkids; i++) {
      int before = na;
      and_split(f->kids[i], all, &na, 64);
      if (na == before || na == 64) full = 0;
    }
  for (int i = 0; full && i < na; i++) {
    if (key_only(c, all[i], x->kids[1])) lift[nl++] = all[i];
    else keep[nk++] = all[i];
  }
  if (!full || !nl) return c_group(c, spc_compile(c, f, g), x, g);
  const sp_node *in = f->kids[0];
  if (nk) {
    sp_node *t = spc_tmp_node(c, SP_A_FILTER, nk + 1, 0);
    if (!t) return 0;
    t->kids[0] = (sp_node *)in;
    for (int i = 0; i < nk; i++) t->kids[i + 1] = (sp_node *)keep[i];
    in = t;
  }
  return spc_filter(c, c_group(c, spc_compile(c, in, g), x, g), lift, nl);
}

typedef struct {
  const sp_node *order, *proj;
  int distinct;
  long long limit, offset;
  const sp_node *inner;
} chain;

static void peel(const sp_node *x, chain *ch) {
  memset(ch, 0, sizeof *ch);
  ch->limit = ch->offset = -1;
  if (x->type == SP_A_SLICE) ch->limit = x->limit, ch->offset = x->offset, x = x->kids[0];
  if (x->type == SP_A_DISTINCT || x->type == SP_A_REDUCED) ch->distinct = x->type == SP_A_DISTINCT ? 1 : 2, x = x->kids[0];
  if (x->type == SP_A_PROJECT) ch->proj = x->kids[1], x = x->kids[0];
  if (x->type == SP_A_ORDER) ch->order = x, x = x->kids[0];
  ch->inner = x;
}

static void order_sql(spc *c, spc_sb *b, const chain *ch, const spc_scope *s) {
  for (int i = 0; ch->order && i + 1 < ch->order->nkids; i++) {
    const sp_node *o = ch->order->kids[i + 1];
    spc_sb_appendall(b, i ? ", " : " ORDER BY ");
    c->d->order_key(c, b, o->kids[0], s, o->type == SP_N_DESC);
  }
  for (int i = 0; ch->order && i < s->n; i++) {
    spc_sb_appendall(b, ", ");
    if (s->f && s->f[i]) {
      spc_sb_appendall(b, s->nx[i]);
      continue;
    }
    const char *sl[2] = {s->x[i * 2], s->x[i * 2 + 1]};
    c->d->order_key_slots(c, b, sl);
  }
}

static char *order_str(spc *c, const chain *ch, spc_scope *s, char **joins) {
  spc_xj xj;
  spc_xj_init(c, &xj);
  s->xj = &xj;
  spc_sb *b = spc_sb_new();
  order_sql(c, b, ch, s);
  s->xj = 0;
  *joins = spc_xj_fin(c, &xj);
  return spc_fin(c, b);
}

static int order_rn(const chain *ch) {
  for (int i = 1; ch->order && i < ch->order->nkids; i++)
    if (spc_has_call(ch->order->kids[i], 0)) return 1;
  return 0;
}

static int proj_ids(spc *c, const chain *ch, int **ids, int *nids) {
  *ids = 0;
  *nids = 0;
  for (int i = 0; ch->proj && i < ch->proj->nkids; i++)
    if (!iadd(c, ids, nids, spc_var_id(c, ch->proj->kids[i]))) return 0;
  return !c->rc;
}

static void names_list(spc *c, spc_sb *b, int id) {
  for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%sv%d%s", k ? ", " : "", id, sfx(c, k));
}

static spc_rel *c_modifiers(spc *c, spc_rel *r, const chain *ch) {
  if (!r) return 0;
  int *ids = 0, nids = 0;
  proj_ids(c, ch, &ids, &nids);
  spc_rel *out = spc_rel_new(c);
  char P[16];
  spc_fresh(c, P, sizeof P, 'm');
  spc_scope s = {0};
  if (!out || !spc_scope_rel(c, &s, r, P)) {
    spc_scope_free(&s);
    spc_free(ids);
    spc_rel_free(out);
    spc_rel_free(r);
    return 0;
  }
  out->g = r->g;
  spc_sb *cols = spc_sb_new(), *names = spc_sb_new();
  int first = 1, nfirst = 1;
  if (r->g) {
    spc_sep(cols, &first), spc_sb_appendf(cols, "%s.gv_ AS gv_", P);
    spc_sep(names, &nfirst), spc_sb_appendall(names, "gv_");
  }
  for (int i = 0; i < nids; i++) {
    int j = spc_rel_find(r, ids[i]);
    spc_sep(cols, &first);
    spc_sep(names, &nfirst);
    if (j >= 0) spc_var_cols(c, cols, P, ids[i], 0, 1);
    else spc_null_cols(c, cols, ids[i]);
    names_list(c, names, ids[i]);
    spc_rel_addf(c, out, ids[i], j < 0 || r->m[j], j >= 0 ? r->f[j] : 0);
  }
  spc_no_cols(cols, first);
  spc_no_cols(names, nfirst);
  char *cs = spc_fin(c, cols), *nm = spc_fin(c, names);
  spc_sb *b = spc_sb_new();
  int u = ++c->al;
  if (!cs || !nm) {
    spc_oom(c);
  } else if (!ch->order && ch->distinct != 1 && ch->limit < 0 && ch->offset < 0) {
    spc_sb_appendf(b, "SELECT %s FROM (%s) AS %s", cs, r->sql, P);
  } else if (!r->g && !ch->order) {
    spc_sb_appendf(b, "SELECT %s%s FROM (%s) AS %s", ch->distinct == 1 ? "DISTINCT " : "", cs, r->sql, P);
    c->d->limit(c, b, ch->limit, ch->offset);
  } else if (!r->g && ch->distinct != 1) {
    char *js = 0, *os = order_str(c, ch, &s, &js);
    spc_sb_appendf(b, "SELECT %s FROM (%s) AS %s%s%s", cs, r->sql, P, js ? js : "", os ? os : "");
    c->d->limit(c, b, ch->limit, ch->offset);
    spc_free(js);
    spc_free(os);
  } else {
    const char *part = r->g ? "PARTITION BY gv_ " : "";
    spc_sb_appendf(b, "SELECT %s, row_number() OVER (%s", cs, r->g ? "PARTITION BY " : "");
    if (r->g) spc_sb_appendf(b, "%s.gv_", P);
    char *js = 0, *os = order_str(c, ch, &s, &js);
    spc_sb_appendf(b, "%s) AS o_ FROM (%s) AS %s%s", os ? os : "", r->sql, P, js ? js : "");
    spc_free(js);
    spc_free(os);
    char *cur = spc_fin(c, b);
    b = spc_sb_new();
    if (ch->distinct == 1) spc_sb_appendf(b, "SELECT %s, min(o_) AS o_ FROM (%s) AS md%d GROUP BY %s", nm, cur ? cur : "", u, nm);
    else spc_sb_appendf(b, "SELECT %s, o_ FROM (%s) AS mo%d", nm, cur ? cur : "", u);
    spc_free(cur);
    cur = spc_fin(c, b);
    b = spc_sb_new();
    if (ch->limit >= 0 || ch->offset >= 0) {
      long long off = ch->offset >= 0 ? ch->offset : 0;
      spc_sb_appendf(b, "SELECT %s FROM (SELECT ml%d.*, row_number() OVER (%sORDER BY o_) AS n_ FROM (%s) AS ml%d) AS mn%d WHERE n_ > %lld", nm,
                     u, part, cur ? cur : "", u, u, off);
      if (ch->limit >= 0) spc_sb_appendf(b, " AND n_ <= %lld", off + ch->limit);
    } else {
      spc_sb_appendf(b, "SELECT %s FROM (%s) AS ms%d", nm, cur ? cur : "", u);
    }
    spc_free(cur);
  }
  spc_free(cs);
  spc_free(nm);
  spc_scope_free(&s);
  spc_free(ids);
  spc_rel_free(r);
  return spc_rel_done(c, out, b);
}

static int push_ok(spc *c, const sp_node *e, const sp_node *t) {
  if (spc_has_call(e, 0) || spc_has_call(e, 1) || spc_has_call(e, 2)) return 0;
  int *v = 0, nv = 0, ok = 1;
  free_vars(c, e, &v, &nv);
  for (int i = 0; i < nv && ok && !c->rc; i++) {
    int hit = 0;
    for (int j = 0; j < t->nkids && !hit; j++)
      for (int p = 0; p < 3 && !hit; p++) {
        const sp_node *n = t->kids[j]->kids[p];
        hit = n->type == SP_N_VAR && n->s[0] != '.' && spc_var_id(c, n) == v[i];
      }
    ok = hit;
  }
  spc_free(v);
  return ok && !c->rc;
}

static void push_targets(const sp_node *t, const sp_node **out, int *n) {
  if (!t || *n >= 8) return;
  if (t->type == SP_A_BGP && t->nkids) out[(*n)++] = t;
  else if (t->type == SP_A_LEFTJOIN) push_targets(t->kids[0], out, n);
  else if (t->type == SP_A_JOIN) {
    push_targets(t->kids[0], out, n);
    push_targets(t->kids[1], out, n);
  }
}

static spc_rel *c_filter_push(spc *c, const sp_node *x, const sp_node *g) {
  const sp_node *cand[8], *t = 0;
  const sp_node *const *fx = (const sp_node *const *)x->kids + 1;
  int nx = x->nkids - 1, ncand = 0, best = 0;
  if (!g && !c->ex && c->m->bgp_vars) push_targets(x->kids[0], cand, &ncand);
  for (int k = 0; k < ncand && !c->rc; k++) {
    int m = 0;
    for (int i = 0; i < nx; i++) m += push_ok(c, fx[i], cand[k]);
    if (m > best) best = m, t = cand[k];
  }
  if (!t) return spc_filter(c, spc_compile(c, x->kids[0], g), fx, nx);
  const sp_node **in = spc_malloc(sizeof *in * (size_t)nx * 2 + 1);
  if (!in) {
    spc_oom(c);
    return 0;
  }
  const sp_node **out = in + nx;
  int nin = 0, nout = 0;
  for (int i = 0; i < nx; i++) {
    if (push_ok(c, fx[i], t)) in[nin++] = fx[i];
    else out[nout++] = fx[i];
  }
  spc_push save = c->push;
  c->push = (spc_push){t, in, nin, 0};
  spc_rel *r = spc_compile(c, x->kids[0], g);
  int used = c->push.used == nin;
  c->push = save;
  if (!used) r = spc_filter(c, r, fx, nx);
  else if (nout) r = spc_filter(c, r, out, nout);
  spc_free(in);
  return r;
}

static void vals_walk(const sp_node *t, int tab, const sp_node **out, int *n) {
  if (!t || *n >= 64) return;
  switch (t->type) {
  case SP_A_TABLE:
    if (tab && t->nkids > 1) out[(*n)++] = t;
    return;
  case SP_A_BGP:
    if (!tab && t->nkids) out[(*n)++] = t;
    return;
  case SP_A_JOIN: vals_walk(t->kids[0], tab, out, n), vals_walk(t->kids[1], tab, out, n); return;
  case SP_A_UNION:
    if (!tab) vals_walk(t->kids[0], tab, out, n), vals_walk(t->kids[1], tab, out, n);
    return;
  case SP_A_LEFTJOIN:
  case SP_A_MINUS:
  case SP_A_FILTER:
  case SP_A_EXTEND: vals_walk(t->kids[0], tab, out, n); return;
  case SP_A_GRAPH: vals_walk(t->kids[1], tab, out, n); return;
  }
}

static void vals_join(spc *c, const sp_node *x) {
  const sp_node *tab[64], *bgp[64];
  int nt = 0, nb = 0;
  vals_walk(x, 1, tab, &nt);
  if (!nt) return;
  vals_walk(x, 0, bgp, &nb);
  for (int i = 0; i < nb; i++)
    for (int j = 0; j < nt; j++) {
      int have = 0;
      for (int k = 0; k < c->nvp && !have; k++) have = c->vp[k].bgp == bgp[i] && c->vp[k].tab == tab[j];
      if (have) continue;
      spc_vpair *vp = spc_realloc(c->vp, sizeof *vp * (size_t)(c->nvp + 1));
      if (!vp) return;
      c->vp = vp;
      vp[c->nvp++] = (spc_vpair){bgp[i], tab[j]};
    }
}

int spc_vals(spc *c, const sp_node *bgp, int id, int k, const sp_node **tab, int *col) {
  for (int i = 0; i < c->nvp; i++) {
    if (c->vp[i].bgp != bgp) continue;
    const sp_node *t = c->vp[i].tab, *vars = t->kids[0];
    int ci = -1;
    for (int j = 0; j < vars->nkids && ci < 0; j++)
      if (spc_var_id(c, vars->kids[j]) == id) ci = j;
    if (ci < 0) continue;
    int undef = 0;
    for (int r = 1; r < t->nkids && !undef; r++) undef = t->kids[r]->kids[ci]->type == SP_N_UNDEF;
    if (undef || k--) continue;
    *tab = t, *col = ci;
    return 1;
  }
  return 0;
}

static spc_rel *compile_(spc *c, const sp_node *x, const sp_node *g) {
  if (c->rc) return 0;
  switch (x->type) {
  case SP_A_BGP:
    if (!x->nkids) return spc_unit(c, g);
    return c->m->bgp(c, x, g);
  case SP_A_JOIN: {
    int save = c->nvp;
    vals_join(c, x);
    spc_rel *a = spc_compile(c, x->kids[0], g);
    spc_rel *r = spc_join(c, a, a ? spc_compile(c, x->kids[1], g) : 0, 0, 0, 0);
    c->nvp = save;
    return r;
  }
  case SP_A_LEFTJOIN: {
    spc_rel *a = spc_compile(c, x->kids[0], g);
    const sp_node *f = x->nkids > 2 ? x->kids[2] : 0;
    return spc_join(c, a, a ? spc_compile(c, x->kids[1], g) : 0, 1, f ? &f : 0, f ? 1 : 0);
  }
  case SP_A_FILTER: return c_filter_push(c, x, g);
  case SP_A_UNION: {
    spc_rel *a = spc_compile(c, x->kids[0], g);
    return spc_union(c, a, a ? spc_compile(c, x->kids[1], g) : 0);
  }
  case SP_A_MINUS: {
    spc_rel *a = spc_compile(c, x->kids[0], g);
    return c_minus(c, a, a ? spc_compile(c, x->kids[1], g) : 0);
  }
  case SP_A_EXTEND: return c_extend(c, spc_compile(c, x->kids[0], g), x->kids[1], x->kids[2]);
  case SP_A_TABLE: return c_table(c, x, g);
  case SP_A_GRAPH: return c_graph(c, x, g);
  case SP_A_PATH: return c_path(c, x, g);
  case SP_A_GROUP: return c_group_lift(c, x, g);
  case SP_A_SERVICE: spc_error(c, spc_mprintf("unsupported: SERVICE (PLAN \xC2\xA7" "1)")); return 0;
  case SP_A_ORDER:
  case SP_A_PROJECT:
  case SP_A_DISTINCT:
  case SP_A_REDUCED:
  case SP_A_SLICE: {
    chain ch;
    peel(x, &ch);
    spc_rel *r = spc_compile(c, ch.inner, g);
    if (r && order_rn(&ch)) r = spc_with_rn(c, r);
    return c_modifiers(c, r, &ch);
  }
  }
  spc_error(c, spc_mprintf("internal: unexpected algebra operator %d", x->type));
  return 0;
}

spc_rel *spc_compile(spc *c, const sp_node *x, const sp_node *g) {
  const sp_node *save = c->curg;
  c->curg = g;
  spc_rel *r = compile_(c, x, g);
  c->curg = save;
  return r;
}

static char *ordered(spc *c, spc_rel *r, const chain *ch) {
  spc_scope s = {0};
  char A[16];
  spc_fresh(c, A, sizeof A, 'o');
  if (!spc_scope_rel(c, &s, r, A)) {
    spc_scope_free(&s);
    return 0;
  }
  spc_sb *b = spc_sb_new();
  char *js = 0, *os = order_str(c, ch, &s, &js);
  spc_sb_appendf(b, "SELECT %s.* FROM (%s) AS %s%s%s", A, r->sql, A, js ? js : "", os ? os : "");
  spc_free(js);
  spc_free(os);
  c->d->limit(c, b, ch->limit, ch->offset);
  spc_scope_free(&s);
  return spc_fin(c, b);
}

static void term_sql(spc *c, spc_sb *b, const sp_node *n, const spc_rel *r) {
  if (n->type == SP_N_VAR) {
    int id = spc_var_id(c, n);
    if (id >= 0 && spc_rel_find(r, id) >= 0) names_list(c, b, id);
    else
      for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s%s", k ? ", " : "", c->d->null_slot[k]);
  } else if (n->type == SP_N_BNODE) {
    c->d->bnode_slots(c, b, "rn", n->s);
  } else {
    c->d->const_slots(c, b, n);
  }
}

static void construct_sql(spc *c, spc_sb *b, spc_rel *r, const chain *ch) {
  char *sol = ordered(c, r, ch);
  if (!sol) return;
  static const char *const pos[] = {"s", "p", "o"};
  spc_sb_appendall(b, "WITH sol AS (SELECT row_number() OVER () AS rn");
  for (int i = 0; i < r->nv; i++) spc_sb_appendall(b, ", "), names_list(c, b, r->v[i]);
  spc_sb_appendf(b, " FROM (%s) AS so), ct(", sol);
  spc_free(sol);
  for (int p = 0; p < 3; p++)
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s%s%s", p || k ? ", " : "", pos[p], sfx(c, k));
  spc_sb_appendall(b, ") AS (");
  const sp_node *t = c->q->construct;
  int nt = 0;
  for (int i = 0; t && i < t->nkids && !c->rc; i++) {
    spc_sb_appendall(b, nt++ ? " UNION ALL SELECT " : "SELECT ");
    for (int p = 0; p < 3; p++) {
      if (p) spc_sb_appendall(b, ", ");
      term_sql(c, b, t->kids[i]->kids[p], r);
    }
    spc_sb_appendall(b, " FROM sol");
  }
  if (!nt) {
    spc_sb_appendall(b, "SELECT ");
    for (int p = 0; p < 3; p++)
      for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s%s", p || k ? ", " : "", c->d->null_slot[k]);
  }
  spc_sb_appendall(b, ") SELECT DISTINCT ");
  for (int p = 0; p < 3; p++)
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(b, "%s%s%s", p || k ? ", " : "", pos[p], sfx(c, k));
  spc_sb_appendall(b, " FROM ct WHERE ");
  c->d->construct_valid(c, b);
}

static void select_sql(spc *c, spc_sb *b, spc_rel *r, int *ids, int nids, const chain *ch, unsigned char *forms) {
  spc_scope s = {0};
  char A[16];
  spc_fresh(c, A, sizeof A, 'o');
  if (!spc_scope_rel(c, &s, r, A)) {
    spc_scope_free(&s);
    return;
  }
  spc_sb *cols = spc_sb_new(), *names = spc_sb_new();
  for (int i = 0; i < nids; i++) {
    if (i) spc_sb_appendall(cols, ", "), spc_sb_appendall(names, ", ");
    for (int k = 0; k < ns(c); k++) spc_sb_appendf(names, "%sc%d%s", k ? ", " : "", i, sfx(c, k));
    if (forms) forms[i] = (unsigned char)spc_rel_form(r, ids[i]);
    if (spc_rel_find(r, ids[i]) >= 0)
      for (int k = 0; k < ns(c); k++) spc_sb_appendf(cols, "%s%s.v%d%s AS c%d%s", k ? ", " : "", A, ids[i], sfx(c, k), i, sfx(c, k));
    else
      for (int k = 0; k < ns(c); k++) spc_sb_appendf(cols, "%s%s AS c%d%s", k ? ", " : "", c->d->null_slot[k], i, sfx(c, k));
  }
  if (!nids) spc_sb_appendall(cols, "NULL AS z_"), spc_sb_appendall(names, "z_");
  char *cs = spc_fin(c, cols), *nm = spc_fin(c, names);
  int u = ++c->al;
  if (!cs || !nm) spc_oom(c);
  else if (ch->distinct != 1) {
    char *js = 0, *os = order_str(c, ch, &s, &js);
    spc_sb_appendf(b, "SELECT %s FROM (%s) AS %s%s%s", cs, r->sql, A, js ? js : "", os ? os : "");
    spc_free(js);
    spc_free(os);
    c->d->limit(c, b, ch->limit, ch->offset);
  } else if (!ch->order || !nids) {
    spc_sb_appendf(b, "SELECT DISTINCT %s FROM (%s) AS %s", cs, r->sql, A);
    c->d->limit(c, b, ch->limit, ch->offset);
  } else {
    char *js = 0, *os = order_str(c, ch, &s, &js);
    spc_sb_appendf(b, "SELECT %s FROM (SELECT %s, min(o_) AS o_ FROM (SELECT %s, row_number() OVER (%s) AS o_ FROM (%s) AS %s%s) AS sd%d GROUP BY %s) AS sg%d ORDER BY o_",
                   nm, nm, cs, os ? os : "", r->sql, A, js ? js : "", u, nm, u);
    spc_free(js);
    spc_free(os);
    c->d->limit(c, b, ch->limit, ch->offset);
  }
  spc_free(cs);
  spc_free(nm);
  spc_scope_free(&s);
}

int spc_plan_query(spc *c, const sp_query *q, spc_plan *out) {
  memset(out, 0, sizeof *out);
  c->q = q;
  for (int which = 0; which < 2; which++) {
    const sp_node *l = which ? q->from_named : q->from;
    const sp_node ***dst = which ? &c->named : &c->from;
    int *n = which ? &c->nnamed : &c->nfrom;
    if (!l) continue;
    if (!(*dst = spc_malloc(sizeof **dst * (size_t)(l->nkids + 1)))) return spc_oom(c), c->rc;
    for (int i = 0; i < l->nkids; i++) {
      int dup = 0;
      for (int j = 0; j < *n; j++) dup |= (*dst)[j]->sn == l->kids[i]->sn && !memcmp((*dst)[j]->s, l->kids[i]->s, (size_t)l->kids[i]->sn);
      if (!dup) (*dst)[(*n)++] = l->kids[i];
    }
  }
  group_pre(c, q->algebra, 0, 0);
  chain ch;
  peel(q->algebra, &ch);
  spc_rel *r = c->rc ? 0 : spc_compile(c, ch.inner, 0);
  if (r && q->form != SP_Q_ASK && order_rn(&ch)) r = spc_with_rn(c, r);
  int *ids = 0, nids = 0;
  spc_sb *b = spc_sb_new();
  unsigned char *forms = 0;
  if (r && q->form != SP_Q_SELECT && q->form != SP_Q_ASK) r = spc_rel_ids(c, r, 0);
  if (r && q->form == SP_Q_SELECT) {
    proj_ids(c, &ch, &ids, &nids);
    forms = spc_malloc((size_t)nids + 1);
    if (!forms) spc_oom(c);
    else memset(forms, 0, (size_t)nids + 1);
    if (!c->rc) select_sql(c, b, r, ids, nids, &ch, forms);
  } else if (r && q->form == SP_Q_ASK) {
    spc_sb_appendf(b, "SELECT EXISTS (SELECT 1 FROM (%s) AS s", r->sql);
    c->d->limit(c, b, ch.limit, ch.offset);
    spc_sb_appendall(b, ")");
  } else if (r && q->form == SP_Q_CONSTRUCT) {
    construct_sql(c, b, r, &ch);
  } else if (r && q->form == SP_Q_DESCRIBE) {
    if (q->star)
      for (int i = 0; i < r->nv; i++)
        if (c->vn[r->v[i]][0] == '?' && c->vn[r->v[i]][1] != '~') iadd(c, &ids, &nids, r->v[i]);
    for (int i = 0; q->describe && i < q->describe->nkids; i++)
      if (q->describe->kids[i]->type == SP_N_VAR) iadd(c, &ids, &nids, spc_var_id(c, q->describe->kids[i]));
    char *sol = c->rc ? 0 : ordered(c, r, &ch);
    if (sol) c->m->describe(c, b, sol, r, ids, nids, q->describe);
    spc_free(sol);
  }
  char *sql = spc_fin(c, b);
  spc_rel_free(r);
  if (c->rc) {
    spc_free(sql);
    spc_free(ids);
    spc_free(forms);
    return c->rc;
  }
  out->forms = forms;
  out->sql = sql;
  out->form = q->form;
  out->ids = ids;
  out->nids = nids;
  return SPC_OK;
}

void spc_plan_free(spc_plan *p) {
  spc_free(p->sql);
  spc_free(p->forms);
  spc_free(p->ids);
  memset(p, 0, sizeof *p);
}
