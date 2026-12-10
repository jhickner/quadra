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

static int need_dedupe(spm_quad *m, long long pid) { return !(m->as_of < 0 && m->host->pdup && !m->host->pdup(m->host->ctx, pid)); }

static const char *dedupe(int dup) { return dup ? "distinct " : ""; }

static void dflt_in(spm_quad *m, spc_sb *b, const char *col) {
  if (m->dflt_rel) {
    spc_sb_appendf(b, "%s in " ACL_IN, col);
    return;
  }
  spc_sb_appendf(b, "%s in (", col);
  idlist(b, m->dflt, m->ndflt);
  spc_sb_appendall(b, ")");
  acl_cond(m, b, col);
}

static int scan(spc *c, const sp_node *g, const char *q, spc_sb *from, spc_sb *where, long long *gid, int dup, int flat) {
  spm_quad *m = Q(c);
  char *src = spm_quad_scan_src(c, m);
  if (!src) return 0;
  if (!g && flat && (m->dflt_rel || m->ndflt > 1)) {
    char col[32];
    snprintf(col, sizeof col, "%s.g", q);
    spc_sb_appendf(from, "%s %s", src, q);
    spc_sb_appendall(where, " and ");
    dflt_in(m, where, col);
    spc_free(src);
    return 1;
  }
  if (!g) {
    if (m->dflt_rel) {
      spc_sb_appendf(from, "(select %sx.s, x.p, x.o, 0::bigint as g from %s x where x.g in " ACL_IN ") %s", dedupe(dup), src, q);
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
      spc_sb_appendf(from, "(select %sx.s, x.p, x.o, 0::bigint as g from %s x where x.g in (", dedupe(dup), src);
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


typedef struct {
  const char *tpl;
  const sp_node *arg;
  long long k;
  int exact;
  const char *model;
  const sp_node *mnode;
  int sv;
  int cv[4];
  const char *col[4];
  int ncol;
} knn_t;

static int same_node(const sp_node *a, const sp_node *b) { return a->type == b->type && a->s && b->s && !strcmp(a->s, b->s); }

static int is_cell(const sp_node *n) { return n->type == SP_N_BNODE || (n->type == SP_N_VAR && (n->flags & SP_NF_HIDDEN)); }

static int is_rdf(const sp_node *n, const char *local) {
  return n->type == SP_N_IRI && !strncmp(n->s, RDFNS, sizeof RDFNS - 1) && !strcmp(n->s + sizeof RDFNS - 1, local);
}

static int knn_item(spc *c, knn_t *kn, const sp_node *x, int first) {
  if (first) {
    if (x->type != SP_N_LIT && x->type != SP_N_IRI) return spc_error(c, spc_mprintf("vector search needs a text literal or an IRI first"));
    kn->arg = x;
    return 1;
  }
  if (x->type == SP_N_LIT && x->dt && strstr(x->dt, "integer")) {
    kn->k = atoll(x->s);
    if (kn->k < 1 || kn->k > 100000) return spc_error(c, spc_mprintf("vector search k must be 1..100000"));
    return 1;
  }
  if (x->type == SP_N_LIT && !strcmp(x->s, "exact")) return kn->exact = 1;
  if (x->type == SP_N_LIT && !strncmp(x->s, "model=", 6) && x->s[6]) {
    kn->model = x->s + 6;
    kn->mnode = x;
    return 1;
  }
  return spc_error(c, spc_mprintf("vector search options are k (an integer), \"exact\" and \"model=ID\""));
}

static int knn_parse(spc *c, const sp_node *n, int i, knn_t *kn, unsigned char *drop) {
  const sp_node *o = n->kids[i]->kids[2];
  kn->k = 10;
  if (!is_cell(o)) return knn_item(c, kn, o, 1);
  const sp_node *cell = o;
  for (int item = 0; cell && !is_rdf(cell, "nil"); item++) {
    const sp_node *val = 0, *next = 0;
    for (int j = 0; j < n->nkids; j++) {
      const sp_node *t = n->kids[j];
      if (j == i || !same_node(t->kids[0], cell)) continue;
      if (is_rdf(t->kids[1], "first")) val = t->kids[2], drop[j] = 1;
      else if (is_rdf(t->kids[1], "rest")) next = t->kids[2], drop[j] = 1;
    }
    if (!val || !next) return spc_error(c, spc_mprintf("vector search takes a list: (\"text\" k \"exact\" \"model=ID\")"));
    if (!knn_item(c, kn, val, item == 0)) return 0;
    cell = next;
  }
  if (!kn->arg) return spc_error(c, spc_mprintf("vector search list is empty"));
  return 1;
}

static void sqlstr(spc_sb *b, const char *s) {
  spc_sb_appendall(b, "'");
  for (const char *p = s; *p; p++) spc_sb_append(b, *p == '\'' ? "''" : p, *p == '\'' ? 2 : 1);
  spc_sb_appendall(b, "'");
}

static int scan(spc *c, const sp_node *g, const char *q, spc_sb *from, spc_sb *where, long long *gid, int dup, int flat);

static void knn_sql(spc *c, spc_sb *b, const knn_t *kn, const sp_node *g) {
  for (const char *p = kn->tpl; *p;) {
    if (*p != '{') {
      spc_sb_append(b, p++, 1);
      continue;
    }
    if (!strncmp(p, "{arg}", 5)) sqlstr(b, kn->arg->s), p += 5;
    else if (!strncmp(p, "{kind}", 6)) spc_sb_appendall(b, kn->arg->type == SP_N_IRI ? "1" : "3"), p += 6;
    else if (!strncmp(p, "{k}", 3)) spc_sb_appendf(b, "%lld", kn->k), p += 3;
    else if (!strncmp(p, "{exact}", 7)) spc_sb_appendall(b, kn->exact ? "true" : "false"), p += 7;
    else if (!strncmp(p, "{model}", 7)) sqlstr(b, kn->model ? kn->model : ""), p += 7;
    else if (!strncmp(p, "{nodes}", 7)) {
      spc_sb *from = spc_sb_new(), *where = spc_sb_new();
      long long gid = -3;
      char q[24];
      snprintf(q, sizeof q, "kv%d", ++c->al);
      spc_sb_appendall(where, "true");
      scan(c, g, q, from, where, &gid, -1, 1);
      char *fs = spc_fin(c, from), *ws = spc_fin(c, where);
      spc_sb_appendf(b, "(select %s.s from %s where %s)", q, fs ? fs : "", ws ? ws : "false");
      spc_free(fs);
      spc_free(ws);
      p += 7;
    } else if (!strncmp(p, "{quads}", 7)) {
      spc_sb *from = spc_sb_new(), *where = spc_sb_new();
      long long gid = -3;
      char q[24];
      snprintf(q, sizeof q, "kv%d", ++c->al);
      spc_sb_appendall(where, "true");
      scan(c, g, q, from, where, &gid, -1, 1);
      char *fs = spc_fin(c, from), *ws = spc_fin(c, where);
      spc_sb_appendf(b, "(select %s.s, %s.p, %s.o from %s where %s)", q, q, q, fs ? fs : "", ws ? ws : "false");
      spc_free(fs);
      spc_free(ws);
      p += 7;
    } else if (!strncmp(p, "{vis(", 5)) {
      const char *e = strstr(p, ")}");
      if (!e) {
        spc_error(c, spc_mprintf("internal: vector search template has an open {vis("));
        return;
      }
      spc_sb *from = spc_sb_new(), *where = spc_sb_new();
      long long gid = -3;
      char q[24];
      snprintf(q, sizeof q, "kv%d", ++c->al);
      spc_sb_appendall(where, "true");
      scan(c, g, q, from, where, &gid, need_dedupe(Q(c), -1), 0);
      char *fs = spc_fin(c, from), *ws = spc_fin(c, where);
      spc_sb_appendf(b, "exists (select 1 from %s where %s and %s.s = %.*s offset 0)", fs ? fs : "", ws ? ws : "false", q, (int)(e - p - 5), p + 5);
      spc_free(fs);
      spc_free(ws);
      p = e + 2;
    } else spc_sb_append(b, p++, 1);
  }
}

static int bound(spc *c, const sp_node *x, const unsigned char *b) { return x->type != SP_N_VAR || b[spc_var_id(c, x)]; }

static int vset(spc *c, const sp_node *bn, const sp_node *x, int k, const sp_node **tab, int *col) {
  if (!bn || x->type != SP_N_VAR || (x->flags & SP_NF_HIDDEN)) return 0;
  int v = spc_var_id(c, x);
  return v >= 0 && spc_vals(c, bn, v, k, tab, col);
}

static int vcount(spc *c, const sp_node *bn, const sp_node *x) {
  const sp_node *tab;
  int col, best = -1;
  for (int k = 0; vset(c, bn, x, k, &tab, &col); k++)
    if (best < 0 || tab->nkids - 1 < best) best = tab->nkids - 1;
  return best;
}

static void vin(spc *c, spc_sb *w, const char *col, const sp_node *bn, const sp_node *x) {
  const sp_node *tab;
  int ci;
  for (int k = 0; vset(c, bn, x, k, &tab, &ci); k++) {
    int any = 0;
    for (int r = 1; r < tab->nkids && !c->rc; r++) {
      const sp_node *t = tab->kids[r]->kids[ci];
      long long id = t->type == SP_N_IRI || t->type == SP_N_LIT ? lookup(c, t) : -1;
      if (id < 0) continue;
      if (any++) spc_sb_appendf(w, ", %lld", id);
      else spc_sb_appendf(w, " and %s in (%lld", col, id);
    }
    spc_sb_appendall(w, any ? ")" : " and false");
  }
}

static void tstat(spc *c, const sp_node *bn, const sp_node *t, long long pid, double *rows, double *ns, double *no, int *dup) {
  spm_quad *m = Q(c);
  const sp_node *p = t->kids[1], *tab;
  int ci;
  *rows = 0, *ns = *no = 1;
  if (p->type == SP_N_IRI) {
    if (pid >= 0) m->host->pstat(m->host->ctx, pid, rows, ns, no);
    if (dup) *dup = need_dedupe(m, pid);
    return;
  }
  if (!vset(c, bn, p, 0, &tab, &ci)) {
    m->host->pstat(m->host->ctx, -1, rows, ns, no);
    if (dup) *dup = need_dedupe(m, -1);
    return;
  }
  double sn = 0, ss = 0, so = 0;
  if (dup) *dup = 0;
  for (int r = 1; r < tab->nkids && !c->rc; r++) {
    const sp_node *x = tab->kids[r]->kids[ci];
    long long id = x->type == SP_N_IRI ? lookup(c, x) : -1;
    if (id < 0) continue;
    double n = 0, a = 1, b = 1;
    m->host->pstat(m->host->ctx, id, &n, &a, &b);
    sn += n, ss += a, so += b;
    if (dup) *dup |= need_dedupe(m, id);
  }
  if (sn > 0) *rows = sn, *ns = ss, *no = so;
}

static double vfrac(spc *c, const sp_node *bn, const sp_node *x, double nd) {
  int n = vcount(c, bn, x);
  if (n < 0 || nd <= 1) return 1;
  return n < nd ? n / nd : 1;
}

static int order_triples(spc *c, const sp_node *n, const sp_node *bn, int *ord) {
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
      tstat(c, bn, t, pid[i], &rows, &ns, &no, 0);
      int sb = bound(c, t->kids[0], bd), ob = bound(c, t->kids[2], bd);
      if (sb) rows /= ns > 1 ? ns : 1;
      else rows *= vfrac(c, bn, t->kids[0], ns);
      if (ob) rows /= no > 1 ? no : 1;
      else rows *= vfrac(c, bn, t->kids[2], no);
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

static spc_rel *bgp(spc *c, const sp_node *n, const sp_node *bn, const sp_node *g, knn_t *kn);

static void knn_alias(spc *c, const sp_node *node, const char *iri, knn_t *kn) {
  const spm_quad_host *h = Q(c)->host;
  const char *fn = h->knn_score ? h->knn_score(h->ctx, iri) : 0;
  if (node->type != SP_N_VAR || (node->flags & SP_NF_HIDDEN)) return;
  const sp_node *a[3] = {node, kn->arg, kn->mnode};
  if (fn && (kn->sv = spc_var_synthetic(c)) >= 0) spc_alias_add(c, fn, a, kn->mnode ? 3 : 2, kn->sv);
  const char *col = 0;
  for (int i = 0; h->knn_col && i < 4 && (fn = h->knn_col(h->ctx, iri, i, &col)); i++) {
    int v = spc_var_synthetic(c);
    if (v < 0) return;
    kn->cv[kn->ncol] = v;
    kn->col[kn->ncol++] = col;
    spc_alias_add(c, fn, a, kn->mnode ? 3 : 2, v);
  }
}

static spc_rel *m_bgp(spc *c, const sp_node *n, const sp_node *g) {
  if (!ds(c)) return 0;
  spm_quad *m = Q(c);
  int any = 0;
  for (int i = 0; m->host->knn && i < n->nkids; i++)
    any |= n->kids[i]->kids[1]->type == SP_N_IRI && m->host->knn(m->host->ctx, n->kids[i]->kids[1]->s);
  if (!any) return bgp(c, n, n, g, 0);
  int nt = n->nkids;
  unsigned char *drop = spc_malloc((size_t)nt + 1);
  knn_t *kn = spc_malloc(sizeof *kn * (size_t)(nt + 1)), *kk = spc_malloc(sizeof *kk * (size_t)(nt + 1));
  sp_node **kids = spc_malloc(sizeof *kids * (size_t)(nt + 1));
  if (!drop || !kn || !kk || !kids) {
    spc_free(drop), spc_free(kn), spc_free(kk), spc_free(kids);
    return spc_oom(c), (spc_rel *)0;
  }
  memset(drop, 0, (size_t)nt + 1);
  memset(kn, 0, sizeof *kn * (size_t)(nt + 1));
  for (int i = 0; i < nt && !c->rc; i++) {
    const sp_node *p = n->kids[i]->kids[1];
    const char *tpl = p->type == SP_N_IRI ? m->host->knn(m->host->ctx, p->s) : 0;
    if (tpl) {
      kn[i].tpl = tpl;
      kn[i].sv = -1;
      if (knn_parse(c, n, i, &kn[i], drop)) knn_alias(c, n->kids[i]->kids[0], p->s, &kn[i]);
    }
  }
  int k = 0;
  for (int i = 0; i < nt; i++)
    if (!drop[i]) kk[k] = kn[i], kids[k++] = n->kids[i];
  spc_rel *r = 0;
  if (!c->rc) {
    sp_node nn = *n;
    nn.kids = kids;
    nn.nkids = k;
    r = bgp(c, &nn, n, g, kk);
  }
  spc_free(drop), spc_free(kn), spc_free(kk), spc_free(kids);
  return r;
}

static spc_rel *bgp(spc *c, const sp_node *n, const sp_node *bn, const sp_node *g, knn_t *kn) {
  int nt = n->nkids;
  int *ord = spc_malloc(sizeof *ord * (size_t)(nt + 1));
  if (!ord) return spc_oom(c), (spc_rel *)0;
  for (int i = 0; i < nt; i++) ord[i] = i;
  if (nt > 1 && !kn && !Q(c)->fixed_order && !order_triples(c, n, bn, ord)) {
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
  spm_quad *m = Q(c);
  int multi = !g && (m->dflt_rel || m->ndflt > 1);
  double est = 1;
  for (int i = 0; i < nt && !c->rc; i++) {
    const sp_node *t = n->kids[ord[i]];
    char q[24];
    snprintf(q, sizeof q, "q%d", ++c->al);
    if (i) spc_sb_appendall(from, " cross join ");
    const knn_t *kt = kn && kn[ord[i]].tpl ? &kn[ord[i]] : 0;
    long long pid = t->kids[1]->type == SP_N_IRI ? lookup(c, t->kids[1]) : -1;
    int mode = 0, dup = 1;
    if (multi && !kt) {
      double rows = 0, ns = 1, no = 1, full = 1, per = 1;
      tstat(c, bn, t, pid, &rows, &ns, &no, &dup);
      for (int k = 0; k < 3; k += 2) {
        const sp_node *x = t->kids[k];
        double nd = k ? no : ns, d = nd > 1 ? 1 / nd : 1, f = vfrac(c, bn, x, nd);
        int v = x->type == SP_N_VAR || x->type == SP_N_BNODE ? spc_var_id(c, x) : -1;
        full *= v < 0 ? d : f;
        per *= v < 0 || (v < cap && first[v]) ? d : f;
      }
      full *= rows, per *= rows;
      mode = !dup ? 1 : i && est * per < full ? 2 : 0;
      est = i ? est * per : per;
      if (est < 1) est = 1;
    }
    spc_sb *lw = 0;
    if (kt) {
      spc_sb_appendall(from, "(");
      knn_sql(c, from, kt, g);
      spc_sb_appendf(from, ") %s", q);
    } else if (mode == 2) {
      lw = spc_sb_new();
      dflt_in(m, lw, "x.g");
    } else if (!scan(c, g, q, from, where, &gid, dup, mode == 1)) break;
    if (g && !kt) {
      if (!gfirst[0]) {
        snprintf(gfirst, sizeof gfirst, "%s.g", q);
      } else spc_sb_appendf(where, " and %s.g = %s", q, gfirst);
    }
    for (int k = 0; k < (kt ? 1 : 3); k++) {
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
          if (lw) {
            char xc[8];
            snprintf(xc, sizeof xc, "x.%s", pos[k]);
            vin(c, lw, xc, bn, x);
          } else if (nt > 1 || (multi && !kt && mode != 1)) vin(c, where, col, bn, x);
        } else if (lw && strncmp(first[v], col, strlen(q) + 1)) {
          spc_sb_appendf(lw, " and x.%s = %s", pos[k], first[v]);
        } else {
          spc_sb_appendf(where, " and %s = %s", col, first[v]);
        }
      } else {
        long long id = lookup(c, x);
        if (lw) spc_sb_appendf(lw, " and x.%s = %lld", pos[k], id);
        else spc_sb_appendf(where, " and %s = %lld", col, id);
      }
    }
    if (lw) {
      char *ls = spc_fin(c, lw), *src = spm_quad_scan_src(c, m);
      spc_sb_appendf(from, "lateral (select distinct x.s, x.p, x.o from %s x where %s) %s", src ? src : "quad_head", ls ? ls : "false", q);
      spc_free(ls);
      spc_free(src);
    }
    if (kt && kt->sv >= 0 && !c->rc) first[kt->sv] = spc_mprintf("%s.sc", q), spc_rel_addf(c, r, kt->sv, 0, 1);
    for (int j = 0; kt && j < kt->ncol && !c->rc; j++) first[kt->cv[j]] = spc_mprintf("%s.%s", q, kt->col[j]), spc_rel_addf(c, r, kt->cv[j], 0, 1);
  }
  spc_sb *b = spc_sb_new();
  spc_sb_appendall(b, "select ");
  int any = 0;
  if (g && !gfirst[0] && !c->rc) spc_error(c, spc_mprintf("vector search inside GRAPH needs another triple pattern in the same group"));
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

static void pair_src(spc *c, spc_sb *b, const char *cols, const char *pcond, const sp_node *ss, const sp_node *so, const sp_node *g, long long pid) {
  if (!ds(c)) return;
  spc_sb *from = spc_sb_new(), *where = spc_sb_new();
  long long gid = -3;
  spc_sb_appendall(where, "true");
  scan(c, g, "x", from, where, &gid, need_dedupe(Q(c), pid), 0);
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
  long long pid = lookup(c, p);
  snprintf(pc, sizeof pc, "x.p = %lld", pid);
  pair_src(c, b, "x.s as s, x.o as o", pc, ss, so, g, pid);
}

static void m_nodes(spc *c, spc_sb *b, const sp_node *g) {
  pair_src(c, b, "x.s as s, x.s as o", 0, 0, 0, g, -1);
  spc_sb_appendall(b, " union ");
  pair_src(c, b, "x.o as s, x.o as o", 0, 0, 0, g, -1);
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
  pair_src(c, b, "x.s as s, x.o as o", p, inv ? so : ss, inv ? ss : so, g, -1);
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
