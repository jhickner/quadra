#include "spm_quad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XSD "http://www.w3.org/2001/XMLSchema#"
#define RDFNS "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
#define VMAX "9223372036854775807"
#define ACL_IN "(select id from sp_acl)"

static spm_quad *Q(spc *c) { return (spm_quad *)c->mctx; }

void spm_quad_init(spm_quad *m, const spm_quad_host *h) {
  memset(m, 0, sizeof *m);
  m->host = h;
  m->as_of = -1;
}

void spm_quad_clear(spm_quad *m) {
  spc_free(m->acl);
  spc_free(m->dflt);
  spc_free(m->named);
  m->acl = m->dflt = m->named = 0;
  m->nacl = m->ndflt = m->nnamed = 0;
  m->ds_set = 0;
}

static long long lookup(spc *c, const sp_node *n) {
  spm_quad *m = Q(c);
  int k;
  const char *dt, *lang;
  if (n->type == SP_N_IRI) k = 1, dt = "", lang = "";
  else if (n->type == SP_N_LIT) {
    k = 3;
    if (n->lang && n->lang[0]) dt = RDFNS "langString", lang = n->lang;
    else dt = n->dt ? n->dt : XSD "string", lang = "";
  } else return -1;
  long long id = m->host->lookup(m->host->ctx, k, n->s, dt, lang);
  if (id == -2) spc_error(c, spc_mprintf("internal: term lookup failed"));
  return id;
}

static int acl_ok(spm_quad *m, long long id) {
  if (!m->acl_on || m->acl_rel) return 1;
  for (int i = 0; i < m->nacl; i++)
    if (m->acl[i] == id) return 1;
  return 0;
}

static int push_id(long long **a, int *n, long long id) {
  for (int i = 0; i < *n; i++)
    if ((*a)[i] == id) return 1;
  long long *na = spc_realloc(*a, sizeof *na * (size_t)(*n + 1));
  if (!na) return 0;
  *a = na;
  na[(*n)++] = id;
  return 1;
}

int spm_quad_dataset_ids(spm_quad *m, const long long *dflt, int ndflt, const long long *named, int nnamed, int explicit_ds) {
  spc_free(m->dflt);
  spc_free(m->named);
  m->dflt = m->named = 0;
  m->ndflt = m->nnamed = 0;
  for (int i = 0; i < ndflt; i++)
    if (dflt[i] >= 0 && acl_ok(m, dflt[i]) && !push_id(&m->dflt, &m->ndflt, dflt[i])) return 0;
  for (int i = 0; i < nnamed; i++)
    if (named[i] >= 0 && acl_ok(m, named[i]) && !push_id(&m->named, &m->nnamed, named[i])) return 0;
  m->explicit_ds = explicit_ds;
  m->dflt_rel = 0;
  m->ds_set = 1;
  return 1;
}

int spm_quad_dataset(spc *c, spm_quad *m, const sp_node *from, const sp_node *named) {
  int nf = from ? from->nkids : 0, nn = named ? named->nkids : 0;
  long long *f = spc_malloc(sizeof *f * (size_t)(nf + 1)), *g = spc_malloc(sizeof *g * (size_t)(nn + 1));
  if (!f || !g) {
    spc_free(f);
    spc_free(g);
    return spc_oom(c);
  }
  for (int i = 0; i < nf; i++) f[i] = lookup(c, from->kids[i]);
  for (int i = 0; i < nn; i++) g[i] = lookup(c, named->kids[i]);
  int ok = !c->rc;
  if (ok && (nf || nn)) ok = spm_quad_dataset_ids(m, f, nf, g, nn, 1);
  else if (ok) {
    long long z = 0;
    ok = spm_quad_dataset_ids(m, &z, 1, 0, 0, 0);
  }
  spc_free(f);
  spc_free(g);
  return ok ? 1 : spc_oom(c);
}

static int ds(spc *c) {
  spm_quad *m = Q(c);
  if (m->ds_set) return 1;
  int nf = c->nfrom, nn = c->nnamed;
  long long *f = spc_malloc(sizeof *f * (size_t)(nf + 1)), *g = spc_malloc(sizeof *g * (size_t)(nn + 1));
  if (!f || !g) {
    spc_free(f);
    spc_free(g);
    return spc_oom(c);
  }
  for (int i = 0; i < nf; i++) f[i] = lookup(c, c->from[i]);
  for (int i = 0; i < nn; i++) g[i] = lookup(c, c->named[i]);
  long long z = 0;
  int ok = !c->rc && (nf || nn ? spm_quad_dataset_ids(m, f, nf, g, nn, 1) : spm_quad_dataset_ids(m, &z, 1, 0, 0, 0));
  spc_free(f);
  spc_free(g);
  return ok ? 1 : (c->rc ? 0 : spc_oom(c));
}

char *spm_quad_scan_src(spc *c, spm_quad *m) {
  char *s = m->as_of < 0 ? spc_mprintf("quad_head")
                         : spc_mprintf("(select g, s, p, o from quad_head where added_in <= %lld union all select g, s, p, o from quad_hist "
                                       "where added_in <= %lld and retired_in > %lld)",
                                       m->as_of, m->as_of, m->as_of);
  if (!s) spc_oom(c);
  return s;
}

static void idlist(spc_sb *b, const long long *ids, int n) {
  for (int i = 0; i < n; i++) spc_sb_appendf(b, "%s%lld", i ? ", " : "", ids[i]);
}

static void acl_cond(spm_quad *m, spc_sb *b, const char *col) {
  if (!m->acl_on) return;
  if (m->acl_rel) {
    spc_sb_appendf(b, " and %s in " ACL_IN, col);
    return;
  }
  if (!m->nacl) {
    spc_sb_appendall(b, " and false");
    return;
  }
  spc_sb_appendf(b, " and %s in (", col);
  idlist(b, m->acl, m->nacl);
  spc_sb_appendall(b, ")");
}

static void graph_live(spm_quad *m, spc_sb *b, const char *a) {
  if (m->as_of < 0) spc_sb_appendf(b, "%s.retired_in = " VMAX, a);
  else spc_sb_appendf(b, "%s.added_in <= %lld and %s.retired_in > %lld", a, m->as_of, a, m->as_of);
}

static void named_check(spc *c, spc_sb *b, long long id) {
  spm_quad *m = Q(c);
  if (id < 0) {
    spc_sb_appendall(b, "false");
    return;
  }
  if (m->explicit_ds) {
    int in = 0;
    for (int i = 0; i < m->nnamed; i++) in |= m->named[i] == id;
    if (in && m->acl_rel) spc_sb_appendf(b, "%lld in " ACL_IN, id);
    else spc_sb_appendall(b, in ? "true" : "false");
    return;
  }
  spc_sb_appendf(b, "exists (select 1 from graph gr where gr.id = %lld and gr.id <> 0 and ", id);
  graph_live(m, b, "gr");
  acl_cond(m, b, "gr.id");
  spc_sb_appendall(b, ")");
}

static int scan(spc *c, const sp_node *g, const char *q, spc_sb *from, spc_sb *where, long long *gid) {
  spm_quad *m = Q(c);
  char *src = spm_quad_scan_src(c, m);
  if (!src) return 0;
  if (!g) {
    if (m->dflt_rel) {
      spc_sb_appendf(from, "(select distinct x.s, x.p, x.o, 0::bigint as g from %s x where x.g in " ACL_IN ") %s", src, q);
    } else if (m->ndflt == 1) {
      char col[32];
      snprintf(col, sizeof col, "%s.g", q);
      spc_sb_appendf(from, "%s %s", src, q);
      spc_sb_appendf(where, " and %s = %lld", col, m->dflt[0]);
      acl_cond(m, where, col);
    } else if (!m->ndflt) {
      spc_sb_appendf(from, "%s %s", src, q);
      spc_sb_appendall(where, " and false");
    } else {
      spc_sb_appendf(from, "(select distinct x.s, x.p, x.o, 0::bigint as g from %s x where x.g in (", src);
      idlist(from, m->dflt, m->ndflt);
      spc_sb_appendall(from, ")");
      acl_cond(m, from, "x.g");
      spc_sb_appendf(from, ") %s", q);
    }
    spc_free(src);
    return 1;
  }
  spc_sb_appendf(from, "%s %s", src, q);
  spc_free(src);
  if (g->type == SP_N_IRI) {
    if (*gid == -3) *gid = lookup(c, g);
    spc_sb_appendf(where, " and %s.g = %lld and ", q, *gid);
    named_check(c, where, *gid);
    return !c->rc;
  }
  if (m->explicit_ds) {
    spc_sb_appendf(where, " and %s.g in (", q);
    if (m->nnamed) idlist(where, m->named, m->nnamed);
    else spc_sb_appendall(where, "-1");
    spc_sb_appendall(where, ")");
  } else {
    spc_sb_appendf(where, " and %s.g <> 0", q);
  }
  char col[32];
  snprintf(col, sizeof col, "%s.g", q);
  acl_cond(m, where, col);
  return 1;
}

static int bound(spc *c, const sp_node *x, const unsigned char *b) { return x->type != SP_N_VAR || b[spc_var_id(c, x)]; }

static int order_triples(spc *c, const sp_node *n, int *ord) {
  spm_quad *m = Q(c);
  int nt = n->nkids, nb = c->nvn + nt * 3 + 8;
  unsigned char *used = spc_malloc((size_t)nt + 1), *bd = spc_malloc((size_t)nb);
  long long *pid = spc_malloc(sizeof *pid * (size_t)(nt + 1));
  if (!used || !bd || !pid) {
    spc_free(used);
    spc_free(bd);
    spc_free(pid);
    return spc_oom(c);
  }
  memset(used, 0, (size_t)nt + 1);
  memset(bd, 0, (size_t)nb);
  for (int i = 0; i < nt; i++) {
    const sp_node *t = n->kids[i];
    for (int j = 0; j < 3; j++)
      if (t->kids[j]->type == SP_N_VAR) spc_var_id(c, t->kids[j]);
    pid[i] = t->kids[1]->type == SP_N_IRI ? lookup(c, t->kids[1]) : -1;
  }
  if (c->nvn >= nb) {
    unsigned char *nbd = spc_realloc(bd, (size_t)c->nvn + 1);
    if (nbd) memset(nbd + nb, 0, (size_t)(c->nvn + 1 - nb)), bd = nbd;
  }
  for (int k = 0; k < nt && !c->rc; k++) {
    int best = -1, bconn = 0;
    double bcost = 0;
    for (int i = 0; i < nt; i++) {
      if (used[i]) continue;
      const sp_node *t = n->kids[i];
      double rows = 0, ns = 1, no = 1;
      if (!(t->kids[1]->type == SP_N_IRI && pid[i] < 0)) m->host->pstat(m->host->ctx, pid[i], &rows, &ns, &no);
      int sb = bound(c, t->kids[0], bd), ob = bound(c, t->kids[2], bd);
      if (sb) rows /= ns > 1 ? ns : 1;
      if (ob) rows /= no > 1 ? no : 1;
      int conn = k == 0;
      for (int j = 0; j < 3; j++) conn |= t->kids[j]->type == SP_N_VAR && bd[spc_var_id(c, t->kids[j])];
      if (best < 0 || (conn && !bconn) || (conn == bconn && rows < bcost)) best = i, bcost = rows, bconn = conn;
    }
    used[best] = 1;
    ord[k] = best;
    for (int j = 0; j < 3; j++)
      if (n->kids[best]->kids[j]->type == SP_N_VAR) bd[spc_var_id(c, n->kids[best]->kids[j])] = 1;
  }
  spc_free(used);
  spc_free(bd);
  spc_free(pid);
  return !c->rc;
}

static spc_rel *m_bgp(spc *c, const sp_node *n, const sp_node *g) {
  if (!ds(c)) return 0;
  int nt = n->nkids;
  int *ord = spc_malloc(sizeof *ord * (size_t)(nt + 1));
  if (!ord) return spc_oom(c), (spc_rel *)0;
  for (int i = 0; i < nt; i++) ord[i] = i;
  if (nt > 1 && !Q(c)->fixed_order && !order_triples(c, n, ord)) {
    spc_free(ord);
    return 0;
  }
  spc_rel *r = spc_rel_new(c);
  spc_sb *from = spc_sb_new(), *where = spc_sb_new();
  int cap = c->nvn + nt * 3 + 8;
  char **first = spc_malloc(sizeof *first * (size_t)cap);
  if (!r || !first) {
    spc_free(ord);
    spc_free(first);
    spc_rel_free(r);
    spc_sb_finish(from);
    spc_sb_finish(where);
    return spc_oom(c), (spc_rel *)0;
  }
  memset(first, 0, sizeof *first * (size_t)cap);
  spc_sb_appendall(where, "true");
  static const char *const pos[3] = {"s", "p", "o"};
  char gfirst[32] = {0};
  long long gid = -3;
  for (int i = 0; i < nt && !c->rc; i++) {
    const sp_node *t = n->kids[ord[i]];
    char q[24];
    snprintf(q, sizeof q, "q%d", ++c->al);
    if (i) spc_sb_appendall(from, " cross join ");
    if (!scan(c, g, q, from, where, &gid)) break;
    if (g) {
      if (!gfirst[0]) snprintf(gfirst, sizeof gfirst, "%s.g", q);
      else spc_sb_appendf(where, " and %s.g = %s", q, gfirst);
    }
    for (int k = 0; k < 3; k++) {
      const sp_node *x = t->kids[k];
      char col[32];
      snprintf(col, sizeof col, "%s.%s", q, pos[k]);
      if (x->type == SP_N_VAR || x->type == SP_N_BNODE) {
        int v = spc_var_id(c, x);
        if (v < 0) break;
        if (v >= cap) {
          char **nf = spc_realloc(first, sizeof *nf * (size_t)(v + 16));
          if (!nf) {
            spc_oom(c);
            break;
          }
          memset(nf + cap, 0, sizeof *nf * (size_t)(v + 16 - cap));
          first = nf;
          cap = v + 16;
        }
        if (!first[v]) {
          first[v] = spc_mprintf("%s", col);
          spc_rel_add(c, r, v, 0);
          const char *in[2] = {first[v], 0};
          spc_corr(c, where, v, in, 0);
        } else {
          spc_sb_appendf(where, " and %s = %s", col, first[v]);
        }
      } else {
        long long id = lookup(c, x);
        spc_sb_appendf(where, " and %s = %lld", col, id);
      }
    }
  }
  spc_sb *b = spc_sb_new();
  spc_sb_appendall(b, "select ");
  int any = 0;
  if (g) r->g = 1, spc_sb_appendf(b, "%s as gv_", gfirst), any = 1;
  for (int i = 0; i < r->nv; i++) spc_sb_appendf(b, "%s%s as v%d", any++ ? ", " : "", first[r->v[i]], r->v[i]);
  spc_no_cols(b, !any);
  char *fs = spc_fin(c, from), *ws = spc_fin(c, where);
  spc_sb_appendf(b, " from %s where %s", fs ? fs : "", ws ? ws : "false");
  spc_free(fs);
  spc_free(ws);
  for (int i = 0; i < cap; i++) spc_free(first[i]);
  spc_free(first);
  spc_free(ord);
  return spc_rel_done(c, r, b);
}

static void m_names(spc *c, spc_sb *b, const sp_node *g) {
  spm_quad *m = Q(c);
  if (!ds(c)) return;
  if (g->type == SP_N_IRI) {
    long long id = lookup(c, g);
    spc_sb_appendf(b, "select %lld::bigint as gv_ where ", id);
    named_check(c, b, id);
    return;
  }
  if (m->explicit_ds) {
    if (!m->nnamed) spc_sb_appendall(b, "select null::bigint as gv_ where false");
    else {
      spc_sb_appendall(b, "select gv_ from unnest(array[");
      idlist(b, m->named, m->nnamed);
      spc_sb_appendall(b, "]::bigint[]) as nm(gv_) where true");
      acl_cond(m, b, "gv_");
    }
    return;
  }
  spc_sb_appendall(b, "select gr.id as gv_ from graph gr where gr.id <> 0 and ");
  graph_live(m, b, "gr");
  acl_cond(m, b, "gr.id");
}

static void pair_src(spc *c, spc_sb *b, const char *cols, const char *pcond, const sp_node *ss, const sp_node *so, const sp_node *g) {
  if (!ds(c)) return;
  spc_sb *from = spc_sb_new(), *where = spc_sb_new();
  long long gid = -3;
  spc_sb_appendall(where, "true");
  scan(c, g, "x", from, where, &gid);
  if (pcond) spc_sb_appendf(where, " and %s", pcond);
  if (ss) spc_sb_appendf(where, " and x.s = %lld", lookup(c, ss));
  if (so) spc_sb_appendf(where, " and x.o = %lld", lookup(c, so));
  char *fs = spc_fin(c, from), *ws = spc_fin(c, where);
  spc_sb_appendf(b, "select %s, %s as gv from %s where %s", cols, g ? "x.g" : "0::bigint", fs ? fs : "", ws ? ws : "false");
  spc_free(fs);
  spc_free(ws);
}

static void m_pairs(spc *c, spc_sb *b, const sp_node *p, const sp_node *ss, const sp_node *so, const sp_node *g) {
  char pc[48];
  snprintf(pc, sizeof pc, "x.p = %lld", lookup(c, p));
  pair_src(c, b, "x.s as s, x.o as o", pc, ss, so, g);
}

static void m_nodes(spc *c, spc_sb *b, const sp_node *g) {
  pair_src(c, b, "x.s as s, x.s as o", 0, 0, 0, g);
  spc_sb_appendall(b, " union ");
  pair_src(c, b, "x.o as s, x.o as o", 0, 0, 0, g);
}

static void m_nps(spc *c, spc_sb *b, sp_node **iris, int n, const sp_node *ss, const sp_node *so, const sp_node *g, int inv) {
  spc_sb *pc = spc_sb_new();
  int any = 0;
  for (int i = 0; i < n; i++) {
    long long id = lookup(c, iris[i]);
    if (id < 0) continue;
    spc_sb_appendf(pc, "%s%lld", any++ ? ", " : "x.p not in (", id);
  }
  if (any) spc_sb_appendall(pc, ")");
  else spc_sb_appendall(pc, "true");
  char *p = spc_fin(c, pc);
  if (inv) spc_sb_appendall(b, "select o as s, s as o, gv from (");
  pair_src(c, b, "x.s as s, x.o as o", p, inv ? so : ss, inv ? ss : so, g);
  if (inv) spc_sb_appendf(b, ") as npi%d", ++c->al);
  spc_free(p);
}

static int m_closure(spc *c, spc_sb *b, const sp_node *p, const sp_node *ss, const sp_node *so, const sp_node *g, int zero) {
  spm_quad *m = Q(c);
  if (zero || p->type != SP_N_IRI || !m->host->closure_pred || !ds(c)) return 0;
  long long pid = lookup(c, p);
  if (pid < 0 || !m->host->closure_pred(m->host->ctx, pid)) return 0;
  spc_sb *gc = spc_sb_new();
  if (!g) {
    if (m->dflt_rel || m->ndflt != 1) {
      spc_free(spc_sb_finish(gc));
      return 0;
    }
    spc_sb_appendf(gc, "cl.g = %lld", m->dflt[0]);
    acl_cond(m, gc, "cl.g");
  } else if (g->type == SP_N_IRI) {
    long long gid = lookup(c, g);
    spc_sb_appendf(gc, "cl.g = %lld and ", gid);
    named_check(c, gc, gid);
  } else {
    if (m->explicit_ds) {
      spc_sb_appendall(gc, "cl.g in (");
      if (m->nnamed) idlist(gc, m->named, m->nnamed);
      else spc_sb_appendall(gc, "-1");
      spc_sb_appendall(gc, ")");
    } else {
      spc_sb_appendall(gc, "cl.g <> 0");
    }
    acl_cond(m, gc, "cl.g");
  }
  char *gs = spc_fin(c, gc);
  spc_sb_appendf(b, "select cl.a as s, cl.d as o, %s as gv from closure cl where cl.p = %lld and %s and ", g ? "cl.g" : "0::bigint", pid,
                 gs ? gs : "false");
  if (m->as_of < 0) spc_sb_appendall(b, "cl.retired_in = " VMAX);
  else spc_sb_appendf(b, "cl.added_in <= %lld and cl.retired_in > %lld", m->as_of, m->as_of);
  if (ss) spc_sb_appendf(b, " and cl.a = %lld", lookup(c, ss));
  if (so) spc_sb_appendf(b, " and cl.d = %lld", lookup(c, so));
  spc_free(gs);
  return 1;
}

static int m_path_const(spc *c, spc_sb *w, const sp_node *n, const char *col) {
  spc_sb_appendf(w, " AND %s = ", col);
  return c->d->const_slots(c, w, n);
}

static void m_describe(spc *c, spc_sb *b, const char *sol, const spc_rel *r, const int *ids, int nids, const sp_node *list) {
  spm_quad *m = Q(c);
  if (!ds(c)) return;
  char *src = spm_quad_scan_src(c, m);
  spc_sb *dc = spc_sb_new();
  if (m->dflt_rel) spc_sb_appendall(dc, "q.g in " ACL_IN);
  else if (!m->ndflt) spc_sb_appendall(dc, "false");
  else {
    spc_sb_appendall(dc, "q.g in (");
    idlist(dc, m->dflt, m->ndflt);
    spc_sb_appendall(dc, ")");
    acl_cond(m, dc, "q.g");
  }
  char *d = spc_fin(c, dc);
  spc_sb_appendf(b, "with recursive sol as (%s), r(id) as (select null::bigint where false", sol);
  for (int i = 0; list && i < list->nkids; i++)
    if (list->kids[i]->type == SP_N_IRI) spc_sb_appendf(b, " union select %lld::bigint", lookup(c, list->kids[i]));
  for (int i = 0; i < nids; i++)
    if (spc_rel_find(r, ids[i]) >= 0) spc_sb_appendf(b, " union select v%d from sol", ids[i]);
  spc_sb_appendf(b,
                 "), cb(id) as (select id from r where id is not null union select q.o from cb join %s q on q.s = cb.id and %s join term t on "
                 "t.id = q.o and t.kind = 2) select distinct q.s as s, q.p as p, q.o as o from %s q where q.s in (select id from cb) and %s",
                 src ? src : "quad_head", d ? d : "false", src ? src : "quad_head", d ? d : "false");
  spc_free(src);
  spc_free(d);
}

const spc_mapping spm_quad_mapping = {"quad", "0::bigint", 0, m_bgp, m_names, m_pairs, m_nodes, m_nps, m_closure, 0, m_path_const, 0, 0, m_describe};
