#include "internal.h"

#include <stdio.h>
#include <string.h>

typedef struct {
  sp_arena *a;
  sp_node *aggs;
  int nagg;
} tr;

static sp_node *node(tr *t, int type, const sp_node *at) { return sp_ar_node(t->a, type, at ? at->line : 0, at ? at->col : 0); }

static sp_node *node2(tr *t, int type, const sp_node *at, sp_node *x, sp_node *y) {
  sp_node *n = node(t, type, at);
  if (!sp_ar_add(t->a, n, x) || (y && !sp_ar_add(t->a, n, y))) return 0;
  return n;
}

static sp_node *hidden(tr *t, const sp_node *at, const char *pfx) {
  char b[48];
  snprintf(b, sizeof b, ".%s%d", pfx, ++t->a->nhidden);
  sp_node *v = node(t, SP_N_VAR, at);
  if (!v || !(v->s = sp_ar_dup(t->a, b, (int)strlen(b)))) return 0;
  v->sn = (int)strlen(b);
  v->flags = SP_NF_HIDDEN;
  return v;
}

static sp_node *copy(tr *t, const sp_node *n) {
  sp_node *c = sp_ar_alloc(t->a, sizeof *c);
  if (!c) return 0;
  *c = *n;
  c->kids = 0;
  c->nkids = 0;
  return c;
}

static int is_unit(const sp_node *n) { return n->type == SP_A_BGP && n->nkids == 0; }

static sp_node *join(tr *t, sp_node *l, sp_node *r) {
  if (!l || !r) return 0;
  if (is_unit(l)) return r;
  if (is_unit(r)) return l;
  if (l->type == SP_A_BGP && r->type == SP_A_BGP) {
    for (int i = 0; i < r->nkids; i++)
      if (!sp_ar_add(t->a, l, r->kids[i])) return 0;
    return l;
  }
  return node2(t, SP_A_JOIN, l, l, r);
}

static sp_node *term(tr *t, const sp_node *n) {
  if (n->type != SP_N_BNODE) return copy(t, n);
  sp_node *v = copy(t, n);
  if (!v) return 0;
  v->type = SP_N_VAR;
  v->sn = n->sn + 2;
  if (!(v->s = sp_ar_alloc(t->a, (size_t)v->sn + 1))) return 0;
  v->s[0] = '.';
  v->s[1] = '_';
  memcpy(v->s + 2, n->s, (size_t)n->sn);
  v->flags |= SP_NF_HIDDEN;
  return v;
}

static sp_node *pattern(tr *t, const sp_node *g);
static sp_node *query(tr *t, const sp_query *q);

static sp_node *expr(tr *t, const sp_node *e) {
  if (!e) return 0;
  if (e->type == SP_N_AGG && t->aggs) {
    sp_node *a = copy(t, e);
    for (int i = 0; a && i < e->nkids; i++)
      if (!sp_ar_add(t->a, a, expr(t, e->kids[i]))) return 0;
    sp_node *v = hidden(t, e, "agg");
    sp_node *as = node2(t, SP_N_AS, e, a, v);
    if (!as || !sp_ar_add(t->a, t->aggs, as)) return 0;
    return copy(t, v);
  }
  sp_node *c = copy(t, e);
  if (!c) return 0;
  if (e->type == SP_N_EXISTS || e->type == SP_N_NOTEXISTS) return sp_ar_add(t->a, c, pattern(t, e->kids[0])) ? c : 0;
  for (int i = 0; i < e->nkids; i++)
    if (!sp_ar_add(t->a, c, expr(t, e->kids[i]))) return 0;
  return c;
}

static sp_node *path_triple(tr *t, sp_node *bgp, sp_node *s, const sp_node *p, sp_node *o, sp_node **extra);

static int add_path(tr *t, sp_node **extra, sp_node *s, const sp_node *p, sp_node *o) {
  sp_node *n = node(t, SP_A_PATH, p), *pc = expr(t, p);
  if (!sp_ar_add(t->a, n, s) || !sp_ar_add(t->a, n, pc) || !sp_ar_add(t->a, n, o)) return 0;
  *extra = *extra ? node2(t, SP_A_JOIN, n, *extra, n) : n;
  return *extra != 0;
}

static sp_node *path_triple(tr *t, sp_node *bgp, sp_node *s, const sp_node *p, sp_node *o, sp_node **extra) {
  if (!s || !o) return 0;
  if (p->type == SP_N_IRI || p->type == SP_N_VAR) {
    sp_node *tp = node(t, SP_N_TRIPLE, s);
    if (!sp_ar_add(t->a, tp, s) || !sp_ar_add(t->a, tp, copy(t, p)) || !sp_ar_add(t->a, tp, o)) return 0;
    return sp_ar_add(t->a, bgp, tp) ? bgp : 0;
  }
  if (p->type == SP_N_PATH_INV && p->kids[0]->type == SP_N_IRI) return path_triple(t, bgp, o, p->kids[0], s, extra);
  if (p->type == SP_N_PATH_SEQ) {
    sp_node *x = s;
    for (int i = 0; i < p->nkids; i++) {
      sp_node *y = i + 1 == p->nkids ? o : hidden(t, p, "p");
      if (!path_triple(t, bgp, i ? copy(t, x) : x, p->kids[i], y, extra)) return 0;
      x = y;
    }
    return bgp;
  }
  if (p->type == SP_N_PATH_INV) return path_triple(t, bgp, o, p->kids[0], s, extra) ? bgp : 0;
  return add_path(t, extra, s, p, o) ? bgp : 0;
}

static sp_node *triples(tr *t, const sp_node *list) {
  sp_node *bgp = node(t, SP_A_BGP, list), *extra = 0;
  if (!bgp) return 0;
  for (int i = 0; i < list->nkids; i++) {
    const sp_node *tp = list->kids[i];
    if (!path_triple(t, bgp, term(t, tp->kids[0]), tp->kids[1], term(t, tp->kids[2]), &extra)) return 0;
  }
  return extra ? join(t, bgp, extra) : bgp;
}

static sp_node *table(tr *t, const sp_node *v) {
  sp_node *n = node(t, SP_A_TABLE, v);
  if (!n) return 0;
  for (int i = 0; i < v->nkids; i++) {
    const sp_node *row = v->kids[i];
    sp_node *c = copy(t, row);
    for (int k = 0; c && k < row->nkids; k++)
      if (!sp_ar_add(t->a, c, copy(t, row->kids[k]))) return 0;
    if (!sp_ar_add(t->a, n, c)) return 0;
  }
  return n;
}

static sp_node *group_pattern(tr *t, const sp_node *g) {
  sp_node *G = node(t, SP_A_BGP, g), *F = 0;
  if (!G) return 0;
  for (int i = 0; i < g->nkids; i++) {
    const sp_node *e = g->kids[i];
    switch (e->type) {
    case SP_N_LIST: G = join(t, G, triples(t, e)); break;
    case SP_N_OPTIONAL: {
      sp_node *A = pattern(t, e->kids[0]);
      if (!A) return 0;
      int own = 0;
      for (int k = 0; e->kids[0]->type == SP_N_GROUP && k < e->kids[0]->nkids; k++)
        if (e->kids[0]->kids[k]->type == SP_N_FILTER) own = 1;
      if (own && A->type == SP_A_FILTER) {
        sp_node *lj = node2(t, SP_A_LEFTJOIN, e, G, A->kids[0]);
        sp_node *f = A->kids[1];
        for (int k = 2; k < A->nkids; k++) f = node2(t, SP_N_AND, A->kids[k], f, A->kids[k]);
        G = lj && sp_ar_add(t->a, lj, f) ? lj : 0;
      } else {
        G = node2(t, SP_A_LEFTJOIN, e, G, A);
      }
      break;
    }
    case SP_N_MINUS: G = node2(t, SP_A_MINUS, e, G, pattern(t, e->kids[0])); break;
    case SP_N_GRAPH:
    case SP_N_SERVICE: {
      sp_node *n = node2(t, e->type == SP_N_GRAPH ? SP_A_GRAPH : SP_A_SERVICE, e, copy(t, e->kids[0]),
                         pattern(t, e->kids[1]));
      if (n) n->flags = e->flags;
      G = join(t, G, n);
      break;
    }
    case SP_N_UNION: {
      sp_node *u = pattern(t, e->kids[0]);
      for (int k = 1; u && k < e->nkids; k++) u = node2(t, SP_A_UNION, e, u, pattern(t, e->kids[k]));
      G = join(t, G, u);
      break;
    }
    case SP_N_GROUP:
    case SP_N_SUBSELECT: G = join(t, G, pattern(t, e)); break;
    case SP_N_FILTER:
      if (!F && !(F = node(t, SP_N_LIST, e))) return 0;
      if (!sp_ar_add(t->a, F, expr(t, e->kids[0]))) return 0;
      break;
    case SP_N_BIND: {
      sp_node *x = node(t, SP_A_EXTEND, e);
      if (!sp_ar_add(t->a, x, G) || !sp_ar_add(t->a, x, copy(t, e->kids[1])) || !sp_ar_add(t->a, x, expr(t, e->kids[0])))
        return 0;
      G = x;
      break;
    }
    case SP_N_VALUES: G = join(t, G, table(t, e)); break;
    default: break;
    }
    if (!G) return 0;
  }
  if (!F) return G;
  sp_node *f = node(t, SP_A_FILTER, g);
  if (!sp_ar_add(t->a, f, G)) return 0;
  for (int i = 0; i < F->nkids; i++)
    if (!sp_ar_add(t->a, f, F->kids[i])) return 0;
  return f;
}

static sp_node *pattern(tr *t, const sp_node *g) {
  if (!g) return 0;
  if (g->type == SP_N_SUBSELECT) {
    tr sub = {t->a, 0, 0};
    return query(&sub, g->sub);
  }
  if (g->type == SP_N_GROUP) {
    sp_node *saved = t->aggs;
    t->aggs = 0;
    sp_node *r = group_pattern(t, g);
    t->aggs = saved;
    return r;
  }
  return 0;
}

static int has_agg(const sp_node *n) {
  if (!n) return 0;
  if (n->type == SP_N_AGG) return 1;
  if (n->type == SP_N_EXISTS || n->type == SP_N_NOTEXISTS) return 0;
  for (int i = 0; i < n->nkids; i++)
    if (has_agg(n->kids[i])) return 1;
  return 0;
}

static int scope_add(tr *t, sp_node *list, const sp_node *v) {
  for (int i = 0; i < list->nkids; i++)
    if (!strcmp(list->kids[i]->s, v->s)) return 1;
  return sp_ar_add(t->a, list, copy(t, v));
}

static int scope(tr *t, sp_node *list, const sp_node *n) {
  switch (n->type) {
  case SP_N_VAR: return (n->flags & SP_NF_HIDDEN) || scope_add(t, list, n);
  case SP_N_BNODE: return 1;
  case SP_N_TRIPLE:
  case SP_N_LIST:
  case SP_N_GROUP:
  case SP_N_OPTIONAL:
  case SP_N_UNION:
  case SP_N_GRAPH:
  case SP_N_SERVICE:
  case SP_N_PATH_SEQ:
    for (int i = 0; i < n->nkids; i++)
      if (!scope(t, list, n->kids[i])) return 0;
    return 1;
  case SP_N_BIND: return scope(t, list, n->kids[1]);
  case SP_N_VALUES: return scope(t, list, n->kids[0]);
  case SP_N_SUBSELECT: {
    const sp_query *q = n->sub;
    if (q->star) return scope(t, list, q->where);
    for (int i = 0; i < q->proj->nkids; i++) {
      const sp_node *k = q->proj->kids[i];
      if (!scope(t, list, k->type == SP_N_AS ? k->kids[1] : k)) return 0;
    }
    return 1;
  }
  default: return 1;
  }
}

static sp_node *query(tr *t, const sp_query *q) {
  sp_node *P = pattern(t, q->where);
  if (!P) return 0;
  int agg = q->group_by != 0 || has_agg(q->having);
  for (int i = 0; q->proj && i < q->proj->nkids; i++)
    if (q->proj->kids[i]->type == SP_N_AS && has_agg(q->proj->kids[i]->kids[0])) agg = 1;
  for (int i = 0; q->order_by && i < q->order_by->nkids; i++)
    if (has_agg(q->order_by->kids[i])) agg = 1;
  sp_node *aggs = 0, *G = 0;
  if (agg) {
    sp_node *keys = node(t, SP_N_LIST, q->group_by);
    if (!keys || !(aggs = node(t, SP_N_LIST, q->group_by))) return 0;
    for (int i = 0; q->group_by && i < q->group_by->nkids; i++) {
      const sp_node *k = q->group_by->kids[i];
      if (k->type == SP_N_AS) {
        sp_node *x = node(t, SP_A_EXTEND, k);
        if (!sp_ar_add(t->a, x, P) || !sp_ar_add(t->a, x, copy(t, k->kids[1])) ||
            !sp_ar_add(t->a, x, expr(t, k->kids[0])) || !sp_ar_add(t->a, keys, copy(t, k->kids[1])))
          return 0;
        P = x;
      } else if (!sp_ar_add(t->a, keys, expr(t, k))) {
        return 0;
      }
    }
    G = node(t, SP_A_GROUP, q->where);
    if (!sp_ar_add(t->a, G, P) || !sp_ar_add(t->a, G, keys) || !sp_ar_add(t->a, G, aggs)) return 0;
    P = G;
  }
  t->aggs = aggs;
  if (q->having) {
    sp_node *f = node(t, SP_A_FILTER, q->having);
    if (!sp_ar_add(t->a, f, P)) return 0;
    for (int i = 0; i < q->having->nkids; i++)
      if (!sp_ar_add(t->a, f, expr(t, q->having->kids[i]))) return 0;
    P = f;
  }
  if (q->values) P = join(t, P, table(t, q->values));
  if (!P) return 0;
  sp_node *pv = 0;
  if (q->form == SP_Q_SELECT) {
    if (!(pv = node(t, SP_N_LIST, q->proj ? q->proj : q->where))) return 0;
    if (q->star) {
      if (!scope(t, pv, q->where)) return 0;
      if (q->values && !scope(t, pv, q->values->kids[0])) return 0;
    }
    for (int i = 0; q->proj && i < q->proj->nkids; i++) {
      const sp_node *k = q->proj->kids[i];
      if (k->type == SP_N_AS) {
        sp_node *x = node(t, SP_A_EXTEND, k);
        if (!sp_ar_add(t->a, x, P) || !sp_ar_add(t->a, x, copy(t, k->kids[1])) || !sp_ar_add(t->a, x, expr(t, k->kids[0])))
          return 0;
        P = x;
        k = k->kids[1];
      }
      if (!scope_add(t, pv, k)) return 0;
    }
  }
  if (q->order_by) {
    sp_node *o = node(t, SP_A_ORDER, q->order_by);
    if (!sp_ar_add(t->a, o, P)) return 0;
    for (int i = 0; i < q->order_by->nkids; i++)
      if (!sp_ar_add(t->a, o, expr(t, q->order_by->kids[i]))) return 0;
    P = o;
  }
  t->aggs = 0;
  if (pv && !(P = node2(t, SP_A_PROJECT, q->where, P, pv))) return 0;
  if (q->distinct == 1 && !(P = node2(t, SP_A_DISTINCT, q->where, P, 0))) return 0;
  if (q->distinct == 2 && !(P = node2(t, SP_A_REDUCED, q->where, P, 0))) return 0;
  if (q->limit >= 0 || q->offset >= 0) {
    if (!(P = node2(t, SP_A_SLICE, q->where, P, 0))) return 0;
    P->limit = q->limit;
    P->offset = q->offset;
  }
  return P;
}

int sp_algebra_query(sp_arena *a, sp_query *q) {
  tr t = {a, 0, 0};
  if (q->form == SP_Q_DESCRIBE && !q->where) {
    sp_node *u = sp_ar_node(a, SP_A_BGP, 0, 0);
    if (!u) return 0;
    q->algebra = u;
    return 1;
  }
  q->algebra = query(&t, q);
  return q->algebra != 0;
}

int sp_algebra_op(sp_arena *a, sp_op *op) {
  tr t = {a, 0, 0};
  op->algebra = pattern(&t, op->where);
  return op->algebra != 0;
}
