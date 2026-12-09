#include "spr.h"
#include "spd_sqlite.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RR_DEFAULT_GRAPH "http://www.w3.org/ns/r2rml#defaultGraph"
#define RDFNS "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
#define XSD "http://www.w3.org/2001/XMLSchema#"
#define OWLNS "http://www.w3.org/2002/07/owl#"
#define RDFSNS "http://www.w3.org/2000/01/rdf-schema#"
#define VKG_OWL_READINGS 64
#define ER_TYPING "SPARQL 1.1 Entailment Regimes \xC2\xA7" "7.1.3, Appendix B; PLAN \xC2\xA7" "10.8"
#define VKG_COMPOUND 400

enum { Q_CLASS = SPR_D_CLASS, Q_OBJP = SPR_D_OBJP, Q_DATAP = SPR_D_DATAP, Q_ANNP = SPR_D_ANNP, Q_DTYPE = SPR_D_DTYPE, Q_INDIV = 32, Q_PROP = Q_OBJP | Q_DATAP };

typedef struct {
  sp_node **x;
  int nx;
  const sp_node *src;
} alg;

typedef struct {
  sp_node *t[3];
  const sp_node *g;
  int gnames;
  int notop;
  char **gd;
} atom;

typedef struct {
  int kind, fixed, n, ns, ai, ishok;
  int *v;
  char **expr;
  unsigned char *ish;
} tpat;

typedef struct {
  sp_node *t[3];
  const sp_node *g;
  sp_node **excl;
  int nexcl;
} chk;

typedef struct {
  int n, ok;
  int *sk, *pk;
  char **sv, **pv;
} kgrows;

typedef struct {
  int var, spec, ns;
  char *lhs;
  signed char *ty;
} kjmark;

static const char *const POS[4] = {"s", "p", "o", "g"};

struct spr {
  spc *k;
  const spr_env *env;
  chk *chk;
  int nchk;
  const sp_node **ndv;
  unsigned *ndk;
  int nnd, cnd;
  tpat *tp;
  const char **ishs;
  char **ishe;
  unsigned char *ishv;
  int nish, meets;
  signed char *uq;
  const char **kts;
  char **kte;
  signed char *ktv;
  int nkt;
  kjmark *km;
  int nkm, datadep, kjused;
  kgrows *ar;
  unsigned char *arl;
  int likeci;
  char **kjp;
};

#define H(c) ((c)->env->host)
#define KA(c, i) ((c)->kjp[i])

static int is_lang(long long k) { return (k & SPR_K_HASHED) && (k & SPR_K_LANG); }
static int is_literal(long long k) { return k >= SPD_K_STRING; }
static int const_k(spr *c, const sp_node *n, long long *k) { return spd_sqlite_const_k(c->k, n, k); }
static spr *M(spc *c) { return (spr *)c->mctx; }

static sp_node *spr_term_node(spr *c, const sp_node *t) {
  if (!t || t->type != SP_N_VAR || t->s[0] != '.') return (sp_node *)t;
  if (t->s[1] == '_') return spc_tmp_node(c->k, SP_N_BNODE, 0, t->s + 2);
  if (t->s[1] == 'p') {
    char b[32];
    snprintf(b, sizeof b, "~%s", t->s + 2);
    return spc_tmp_node(c->k, c->env->owl2ql ? SP_N_VAR : SP_N_BNODE, 0, b);
  }
  return (sp_node *)t;
}

void spr_rows_free(spr_rows *r) {
  for (int i = 0; r->cell && i < r->n * r->ncols; i++) spc_free(r->cell[i]);
  spc_free(r->cell);
  spc_free(r->type);
  memset(r, 0, sizeof *r);
}

static int db_rows(spr *c, const char *sql, int maxrows, spr_rows *out) {
  memset(out, 0, sizeof *out);
  if (!H(c)->db || !H(c)->rows) return 0;
  return H(c)->rows(H(c)->db, sql, maxrows, out);
}

static void corr2(spr *c, spc_sb *w, int id, const char *kc, const char *vc, int site) {
  const char *in[2] = {kc, vc};
  spc_corr(c->k, w, id, in, site);
}


static int scope_put2(spr *c, spc_scope *s, int id, char *k, char *v, int maybe) {
  char *x[2] = {k, v};
  return spc_scope_put(c->k, s, id, x, maybe);
}



static void template_sql(spc_sb *b, const char *t, int iri, const char *e) {
  int nparts = 0;
  spc_sb_appendchar(b, 1, '(');
  while (*t) {
    int col = *t == '{';
    if (col) t++;
    if (nparts++) spc_sb_appendall(b, " || ");
    if (col) spc_sb_appendf(b, iri ? "vkg_iri_safe(vkg_nat_v%s(" : "vkg_nat_v%s(", e);
    else spc_sb_appendchar(b, 1, '\'');
    while (*t && (col ? *t != '}' : *t != '{')) {
      if (*t == '\\' && t[1]) t++;
      if (!col && *t == '\'') spc_sb_appendchar(b, 1, '\'');
      spc_sb_appendchar(b, 1, *t++);
    }
    if (col && *t == '}') t++;
    spc_sb_appendall(b, col ? (iri ? "))" : ")") : "'");
  }
  if (!nparts) spc_sb_appendall(b, "''");
  spc_sb_appendchar(b, 1, ')');
}

static void tm_key(spc_sb *b, const spr_tm *t) {
  if (t->kind == SPR_TM_NONE) spc_sb_appendall(b, "0");
  else if (t->kind == SPR_TM_CONST) spc_sb_appendf(b, "%lld", t->k);
  else if (t->type == SPR_TT_IRI) spc_sb_appendall(b, "1");
  else if (t->type == SPR_TT_BNODE) spc_sb_appendall(b, "2");
  else if (t->kind == SPR_TM_COLUMN && t->k == 0) spc_sb_appendf(b, "vkg_nat_k(%s)", t->v);
  else spc_sb_appendf(b, "%lld", t->k);
}

static void tm_val(spc_sb *b, const spr_tm *t, const char *base, const char *e) {
  if (t->kind == SPR_TM_NONE) {
    spc_sb_appendall(b, "''");
    return;
  }
  if (t->kind == SPR_TM_CONST) {
    spc_lit(b, t->v);
    return;
  }
  int typed = !(t->type == SPR_TT_IRI || t->type == SPR_TT_BNODE || (t->kind == SPR_TM_COLUMN && t->k == 0) || is_lang(t->k) ||
                t->k == SPD_K_STRING);
  if (t->type == SPR_TT_IRI) spc_sb_appendf(b, "vkg_gen_iri%s(", e);
  else if (t->type == SPR_TT_BNODE) spc_sb_appendall(b, "'r' || ");
  else if (typed) spc_sb_appendf(b, "vkg_typed%s(", e);
  if (t->kind == SPR_TM_COLUMN) spc_sb_appendf(b, "vkg_nat_v%s(%s)", e, t->v);
  else template_sql(b, t->v, t->type == SPR_TT_IRI, e);
  if (t->type == SPR_TT_IRI) {
    spc_sb_appendall(b, ", ");
    spc_lit(b, base ? base : "");
    spc_sb_appendchar(b, 1, ')');
  } else if (typed) {
    spc_sb_appendf(b, ", %lld)", t->k);
  }
}

char *spr_tm_key_sql(const spr_tm *t) {
  spc_sb *b = spc_sb_new();
  tm_key(b, t);
  return spc_sb_finish(b);
}

char *spr_tm_value_sql(const spr_tm *t, const char *base) {
  spc_sb *b = spc_sb_new();
  tm_val(b, t, base, "_n");
  return spc_sb_finish(b);
}

static void tm_sql(spc_sb *b, const spr_tm *t, const char *base, int pos, const char *e) {
  if (pos == 3) {
    tm_key(b, t);
    spc_sb_appendall(b, " AS gk0, ");
    tm_val(b, t, base, e);
    spc_sb_appendall(b, " AS graw");
    return;
  }
  tm_key(b, t);
  spc_sb_appendf(b, " AS %sk, ", POS[pos]);
  tm_val(b, t, base, e);
  spc_sb_appendf(b, " AS %sv", POS[pos]);
}

static int tm_disjoint(spr *c, const spr_tm *t, const sp_node *n, int *out) {
  *out = 0;
  if (!n || n->type == SP_N_VAR || n->type == SP_N_BNODE) return 1;
  long long k;
  if (!const_k(c, n, &k)) return 0;
  if (t->kind == SPR_TM_NONE) *out = 1;
  else if (t->kind == SPR_TM_CONST) *out = t->k != k || (int)strlen(t->v) != n->sn || memcmp(t->v, n->s, (size_t)n->sn);
  else if (t->type == SPR_TT_IRI) *out = k != SPD_K_IRI;
  else if (t->type == SPR_TT_BNODE) *out = 1;
  else *out = k == SPD_K_IRI || (t->k && t->k != k);
  return 1;
}

static int in_list(const sp_node **l, int n, const sp_node *x) {
  for (int i = 0; i < n; i++)
    if (l[i]->sn == x->sn && !memcmp(l[i]->s, x->s, (size_t)x->sn)) return 1;
  return 0;
}

static void graph_in(spr *c, spc_sb *b, const sp_node **list, int n) {
  spc_sb_appendall(b, " AND gk = 1 AND gv IN (");
  for (int i = 0; i < n; i++) spc_sb_appendf(b, "%s?%d", i ? ", " : "", spc_param(c->k, list[i]->s, list[i]->sn));
  spc_sb_appendchar(b, 1, ')');
}

static int atom_conds(spr *c, spc_sb *b, const atom *a, int spo) {
  spc_sb_appendall(b, "1");
  for (int p = 0; p < (spo ? 3 : 4); p++) {
    const sp_node *n = p < 3 ? a->t[p] : a->g;
    if (!n || n->type == SP_N_VAR || n->type == SP_N_BNODE) continue;
    long long k;
    if (!const_k(c, n, &k)) return 0;
    const char *cv = n->s;
    int cn = n->sn;
    char *own = 0;
    spr_term ct;
    if (c->env->owl2ql && p == 2 && is_literal(k)) {
      spr_term t = {k, 0, 0, n->s, n->sn};
      if (k & SPR_K_HASHED) t.t = H(c)->type_name(H(c)->conn, k, &t.tn);
      int rc = H(c)->owl_canon(&t, &ct, &own);
      if (rc < 0) return spc_oom(c->k);
      if (rc == 1) {
        if ((ct.k & SPR_K_HASHED) && ct.t && H(c)->type_note(H(c)->conn, ct.k, ct.t, ct.tn) == SPC_NOMEM) {
          spc_free(own);
          return spc_oom(c->k);
        }
        k = ct.k;
        cv = ct.v;
        cn = ct.vn;
      }
    }
    int idx = spc_param(c->k, cv, cn);
    spc_free(own);
    if (!idx) return 0;
    spc_sb_appendf(b, " AND %sk = %lld AND %sv = ?%d", POS[p], k, POS[p], idx);
  }
  int has_ds = c->k->nfrom || c->k->nnamed, tbox = c->env->owl2ql && !a->gnames;
  if (spo) return !c->k->rc;
  if (!a->g) {
    if (!has_ds) spc_sb_appendall(b, tbox ? " AND gk IN (0, -1)" : " AND gk = 0");
    else if (!c->k->nfrom) spc_sb_appendall(b, " AND 0");
    else {
      if (tbox) spc_sb_appendall(b, " AND (gk = -1 OR 1");
      graph_in(c, b, c->k->from, c->k->nfrom);
      if (tbox) spc_sb_appendall(b, ")");
    }
  } else {
    if (!has_ds) spc_sb_appendall(b, " AND gk = 1");
    else if (!c->k->nnamed) spc_sb_appendall(b, " AND 0");
    else graph_in(c, b, c->k->named, c->k->nnamed);
  }
  return !c->k->rc;
}

static int const_meet(spr *c, int ai, int pos, const sp_node *n);

static int arm_skip(spr *c, const atom *a, const spr_assert *as) {
  int skip = 0;
  for (int p = 0; p < 3 && !skip && !a->gnames; p++) {
    if (!tm_disjoint(c, &as->t[p], a->t[p], &skip)) return -1;
    if (!skip && a->t[p] && a->t[p]->type == SP_N_IRI && as->t[p].type == SPR_TT_IRI &&
        (as->t[p].kind == SPR_TM_TEMPLATE || as->t[p].kind == SPR_TM_COLUMN))
      skip = !const_meet(c, (int)(as - c->env->a), p, a->t[p]);
  }
  if (!skip && a->g && a->g->type == SP_N_IRI && !tm_disjoint(c, &as->t[3], a->g, &skip)) return -1;
  if (!skip && !c->k->nfrom && !c->k->nnamed) skip = a->g ? as->t[3].kind == SPR_TM_NONE : as->t[3].kind == SPR_TM_CONST;
  return skip;
}

static int atom_sql(spr *c, spc_sb *b, const atom *a);

#define OWL_NS "http://www.w3.org/2002/07/owl#"
#define VKG_COMPOUND 400

static void top_union(spr *c, spc_sb *b, const atom *a) {
  static sp_node ty = {.type = SP_N_IRI, .s = (char *)RDFNS "type", .sn = (int)sizeof(RDFNS "type") - 1};
  static sp_node th = {.type = SP_N_IRI, .s = (char *)OWL_NS "Thing", .sn = (int)sizeof(OWL_NS "Thing") - 1};
  const sp_node *p = a->t[1];
  if (!p || p->type != SP_N_IRI) return;
  int to = p->sn == (int)sizeof(OWL_NS "topObjectProperty") - 1 && !memcmp(p->s, OWL_NS "topObjectProperty", (size_t)p->sn);
  int td = p->sn == (int)sizeof(OWL_NS "topDataProperty") - 1 && !memcmp(p->s, OWL_NS "topDataProperty", (size_t)p->sn);
  if (to) {
    atom x = {{a->t[0], &ty, &th}, a->g, 0, 1, 0}, y = {{a->t[2], &ty, &th}, a->g, 0, 1, 0};
    spc_sb_appendf(b, " UNION SELECT x.sk, x.sv, %d, '%s', y.sk, y.sv, x.gk, x.gv FROM (", SPD_K_IRI, OWL_NS "topObjectProperty");
    atom_sql(c, b, &x);
    spc_sb_appendall(b, ") AS x, (");
    atom_sql(c, b, &y);
    spc_sb_appendall(b, ") AS y WHERE x.gk = y.gk AND x.gv = y.gv");
  }
  if (td) {
    atom x = {{a->t[0], &ty, &th}, a->g, 0, 1, 0}, l = {{0, 0, a->t[2]}, a->g, 0, 1, 0};
    spc_sb_appendf(b, " UNION SELECT x.sk, x.sv, %d, '%s', l.ok, l.ov, x.gk, x.gv FROM (", SPD_K_IRI, OWL_NS "topDataProperty");
    atom_sql(c, b, &x);
    spc_sb_appendf(b, ") AS x, (SELECT DISTINCT ok, ov, gk, gv FROM (");
    atom_sql(c, b, &l);
    spc_sb_appendf(b, ") WHERE ok > %d) AS l WHERE x.gk = l.gk AND x.gv = l.gv", SPD_K_BNODE);
  }
}

static sp_node V_S = {.type = SP_N_VAR, .s = "~s"}, V_P = {.type = SP_N_VAR, .s = "~p"}, V_O = {.type = SP_N_VAR, .s = "~o"};

static void member_sql(spr *c, spc_sb *b, const spr_cons *m, const sp_node *g);

static void diff_arm(spc_sb *b, int *n, const char *pa, const char *pb, const char *cond, const char *x, const char *y) {
  if ((*n)++) spc_sb_appendall(b, " UNION ALL ");
  spc_sb_appendf(b, "SELECT %sk AS ak, %sv AS av, %sk AS bk, %sv AS bv, x.gk AS gk, x.gv AS gv FROM %s, %s WHERE x.gk = y.gk AND "
                      "x.gv = y.gv AND %s", pa, pa, pb, pb, x, y, cond);
}

static int diff_union(spr *c, spc_sb *b, const atom *a) {
  atom n = *a;
  n.notop = 1;
  spc_sb_appendall(b, "SELECT * FROM (");
  if (!atom_sql(c, b, &n)) return 0;
  spc_sb_appendall(b, ")");
  spc_sb *w = spc_sb_new();
  if (!atom_conds(c, w, a, 1)) {
    spc_free(spc_fin(c->k, w));
    return 0;
  }
  char *conds = spc_fin(c->k, w);
  if (!conds) return spc_oom(c->k);
  spc_sb *d = spc_sb_new();
  const spr_cons *k = c->env->cons;
  int narms = 0;
  for (int i = 0; i < c->env->ncons && !c->k->rc;) {
    int j = i + 1;
    if (k[i].kind == SPR_CONS_MEMBER) {
      while (j < c->env->ncons && k[j].kind == SPR_CONS_MEMBER && !strcmp(k[j].a, k[i].a)) j++;
      spc_sb *s[2] = {spc_sb_new(), spc_sb_new()};
      int has[2] = {0, 0};
      for (int side = 0; side < 2; side++) {
        spc_sb_appendall(s[side], "(");
        for (int m = i; m < j; m++) {
          if ((k[m].inv >> 3 & 1) != side) continue;
          if (has[side]++) spc_sb_appendall(s[side], " UNION ");
          member_sql(c, s[side], &k[m], a->g);
        }
        spc_sb_appendf(s[side], ") AS %s", side ? "y" : "x");
      }
      char *xs = spc_fin(c->k, s[0]), *ys = spc_fin(c->k, s[1]);
      if (!xs || !ys) spc_oom(c->k);
      else if (has[0] && has[1]) diff_arm(d, &narms, "x.s", "y.s", "1", xs, ys);
      spc_free(xs);
      spc_free(ys);
    } else if (k[i].kind == SPR_CONS_ROLES || k[i].kind == SPR_CONS_DATA) {
      sp_node p = {.type = SP_N_IRI, .s = k[i].a, .sn = (int)strlen(k[i].a)}, q = {.type = SP_N_IRI, .s = k[i].b, .sn = (int)strlen(k[i].b)};
      atom e1 = {{&V_S, &p, &V_O}, a->g, 0, 1, 0}, e2 = {{&V_S, &q, &V_O}, a->g, 0, 1, 0};
      spc_sb *s[2] = {spc_sb_new(), spc_sb_new()};
      spc_sb_appendall(s[0], "(");
      atom_sql(c, s[0], &e1);
      spc_sb_appendall(s[0], ") AS x");
      spc_sb_appendall(s[1], "(");
      atom_sql(c, s[1], &e2);
      spc_sb_appendall(s[1], ") AS y");
      char *xs = spc_fin(c->k, s[0]), *ys = spc_fin(c->k, s[1]);
      if (!xs || !ys) {
        spc_oom(c->k);
      } else if (k[i].kind == SPR_CONS_DATA) {
        diff_arm(d, &narms, "x.s", "y.s", "x.ok = y.ok AND x.ov = y.ov", xs, ys);
      } else {
        int xi = k[i].inv & 1, yi = k[i].inv >> 1 & 1;
        const char *x1 = xi ? "x.o" : "x.s", *y1 = xi ? "x.s" : "x.o", *x2 = yi ? "y.o" : "y.s", *y2 = yi ? "y.s" : "y.o";
        char *cond[4] = {
          spc_mprintf("%sk = %sk AND %sv = %sv", y1, y2, y1, y2),
          spc_mprintf("%sk = %sk AND %sv = %sv", x1, x2, x1, x2),
          spc_mprintf("%sk = %sk AND %sv = %sv AND %sk = %sk AND %sv = %sv", x1, y2, x1, y2, y1, x2, y1, x2),
          spc_mprintf("%sk = %sk AND %sv = %sv AND %sk = %sk AND %sv = %sv", x1, y1, x1, y1, x2, y2, x2, y2)};
        const char *pa[4] = {x1, y1, x1, x1}, *pb[4] = {x2, y2, y1, x2};
        for (int m = 0; m < 4; m++) {
          if (!cond[m]) spc_oom(c->k);
          else diff_arm(d, &narms, pa[m], pb[m], cond[m], xs, ys);
          spc_free(cond[m]);
        }
      }
      spc_free(xs);
      spc_free(ys);
    }
    i = j;
  }
  char *arms = spc_fin(c->k, d);
  if (!arms && narms && !c->k->rc) spc_oom(c->k);
  if (!c->k->rc && narms)
    spc_sb_appendf(b, " UNION SELECT * FROM (SELECT iif(f.f, d.bk, d.ak) AS sk, iif(f.f, d.bv, d.av) AS sv, %d AS pk, '%s' AS pv, "
                        "iif(f.f, d.ak, d.bk) AS ok, iif(f.f, d.av, d.bv) AS ov, d.gk AS gk, d.gv AS gv FROM (%s) AS d, (SELECT 0 AS f "
                        "UNION ALL SELECT 1) AS f WHERE NOT (d.ak = d.bk AND d.av = d.bv)) WHERE %s",
                        SPD_K_IRI, OWL_NS "differentFrom", arms, conds);
  spc_free(arms);
  spc_free(conds);
  return !c->k->rc;
}

static int tbox_every_graph(spr *c, spc_sb *b, const atom *a) {
  spc_sb *w = spc_sb_new();
  if (!atom_conds(c, w, a, 1)) {
    spc_free(spc_fin(c->k, w));
    return 0;
  }
  char *conds = spc_fin(c->k, w);
  if (!conds) return spc_oom(c->k);
  spc_sb_appendf(b, " UNION SELECT t.sk, t.sv, t.pk, t.pv, t.ok, t.ov, n.gk, n.gv FROM (SELECT * FROM %s WHERE gk = -1 AND %s) AS t, (",
                      c->env->triples, conds);
  spc_free(conds);
  atom n = {{0, 0, 0}, a->g, 1, 0, 0};
  if (!atom_sql(c, b, &n)) return 0;
  spc_sb_appendall(b, ") AS n");
  return 1;
}

static int kg_eval(spr *c, const char *expr);
static char *inline_params(spr *c, const char *s, int from);
static int tm_meet(spr *c, int ai, int pa, int bi, int pb);
static int *atom_groups(spr *c, const char *conds, const int *keep, int nk);

static const char *qident(const char *s, spc_sb *out) {
  if (*s++ != '"') return 0;
  for (;; s++) {
    if (!*s) return 0;
    if (*s == '"') {
      if (s[1] != '"') return s + 1;
      s++;
    }
    spc_sb_appendchar(out, 1, *s);
  }
}

static char *tm_col(const spr_tm *t) {
  if (t->type != SPR_TT_IRI && t->type != SPR_TT_BNODE) return 0;
  spc_sb *e = spc_sb_new();
  if (t->kind == SPR_TM_COLUMN) {
    spc_sb_appendall(e, t->v);
  } else if (t->kind == SPR_TM_TEMPLATE) {
    int n = 0, in = 0;
    for (const char *p = t->v; *p; p++) {
      if (*p == '{') {
        n++;
        in = 1;
      } else if (*p == '}') {
        in = 0;
      } else {
        if (*p == '\\' && p[1]) p++;
        if (in) spc_sb_appendchar(e, 1, *p);
      }
    }
    if (n != 1 || in) {
      spc_free(spc_sb_finish(e));
      return 0;
    }
  } else {
    spc_free(spc_sb_finish(e));
    return 0;
  }
  char *x = spc_sb_finish(e), *r = 0;
  if (x && !strncmp(x, "c.", 2)) {
    spc_sb *o = spc_sb_new();
    const char *end = qident(x + 2, o);
    r = spc_sb_finish(o);
    if (!end || *end) {
      spc_free(r);
      r = 0;
    }
  }
  spc_free(x);
  return r;
}

static int rowid_col(spr *c, const char *schema, const char *table, const char *col) {
  spc_sb *q = spc_sb_new();
  spc_sb_appendall(q, "SELECT (SELECT count(*) FROM pragma_table_info(");
  spc_lit(q, table);
  spc_sb_appendall(q, ", ");
  spc_lit(q, schema);
  spc_sb_appendall(q, ") WHERE pk > 0) = 1 AND EXISTS (SELECT 1 FROM pragma_table_info(");
  spc_lit(q, table);
  spc_sb_appendall(q, ", ");
  spc_lit(q, schema);
  spc_sb_appendall(q, ") WHERE pk = 1 AND name = ");
  spc_lit(q, col);
  spc_sb_appendall(q, " COLLATE NOCASE AND upper(type) = 'INTEGER') AND NOT EXISTS (SELECT 1 FROM pragma_index_list(");
  spc_lit(q, table);
  spc_sb_appendall(q, ", ");
  spc_lit(q, schema);
  spc_sb_appendall(q, ") WHERE origin = 'pk')");
  char *sql = spc_sb_finish(q);
  spr_rows r;
  int v = sql && db_rows(c, sql, 1, &r) && r.n == 1 && r.cell[0] && atoi(r.cell[0]) == 1;
  if (sql) spr_rows_free(&r);
  spc_free(sql);
  return v;
}

static int arm_unique(spr *c, int ai) {
  if (!c->uq) {
    if (!(c->uq = spc_malloc((size_t)c->env->na))) return spc_oom(c->k);
    memset(c->uq, 0, (size_t)c->env->na);
  }
  if (c->uq[ai]) return c->uq[ai] == 1;
  const spr_assert *as = &c->env->a[ai];
  static const char head[] = "(SELECT * FROM ", tail[] = ") AS c WHERE 1";
  int v = 0;
  size_t n = strlen(as->src);
  if (H(c)->db && n > sizeof head + sizeof tail && !strncmp(as->src, head, sizeof head - 1) && !strcmp(as->src + n - (sizeof tail - 1), tail)) {
    spc_sb *sb = spc_sb_new(), *tb = spc_sb_new();
    const char *p = qident(as->src + sizeof head - 1, sb);
    p = p && *p == '.' ? qident(p + 1, tb) : 0;
    char *schema = spc_sb_finish(sb), *table = spc_sb_finish(tb);
    if (p && p == as->src + n - (sizeof tail - 1) && schema && table) {
      for (int k = 0; k < 4 && !v; k++) {
        if (k == 1) continue;
        char *col = tm_col(&as->t[k]);
        if (col) v = rowid_col(c, schema, table, col);
        spc_free(col);
      }
    }
    spc_free(schema);
    spc_free(table);
  }
  c->uq[ai] = v ? 1 : 2;
  return v;
}

static int atom_ua(spr *c, const char *conds, const int *keep, int nk) {
  if (nk > 64) return 0;
  for (int k = 0; k < nk; k++)
    if (!arm_unique(c, keep[k])) return 0;
  for (int x = 0; x < nk; x++)
    for (int y = x + 1; y < nk; y++) {
      int apart = 0;
      for (int p = 0; p < 3 && !apart; p++) apart = !tm_meet(c, keep[x], p, keep[y], p);
      if (!apart) return 0;
    }
  char *e = spc_mprintf("NOT EXISTS (SELECT 1 FROM %s WHERE %s)", c->env->triples, conds);
  if (!e) return spc_oom(c->k), 0;
  int v = kg_eval(c, e);
  spc_free(e);
  return v == 1;
}

static char *undeclared_sql(spr *c, const spr_assert *as, char **v, int raise);

static const char *gen_sfx(spr *c) {
  if (c->env->drop) return c->env->owl2ql || c->env->strict ? "_n" : "";
  return c->env->owl2ql ? "_o" : c->env->strict ? "_s" : "_e";
}

static int atom_sql(spr *c, spc_sb *b, const atom *a) {
  if (c->env->owl2ql && !a->gnames && !a->notop && a->t[1] && a->t[1]->type == SP_N_IRI &&
      a->t[1]->sn == (int)sizeof(OWL_NS "differentFrom") - 1 && !memcmp(a->t[1]->s, OWL_NS "differentFrom", (size_t)a->t[1]->sn))
    return diff_union(c, b, a);
  spc_sb *w = spc_sb_new();
  if (!atom_conds(c, w, a, 0)) {
    spc_free(spc_fin(c->k, w));
    return 0;
  }
  char *conds = spc_fin(c->k, w);
  if (!conds) return spc_oom(c->k);
  int merge = !a->g && c->k->nfrom > 1, distinct = !a->g && c->k->nfrom > 0;
  if (distinct) {
    spc_sb_appendall(b, "SELECT DISTINCT ");
    if (merge) {
      spc_sb *m = spc_sb_new();
      spc_sb_appendall(m, "CASE gv");
      for (int i = 0; i < c->k->nfrom; i++) spc_sb_appendf(m, " WHEN ?%d THEN 'm%d:'", spc_param(c->k, c->k->from[i]->s, c->k->from[i]->sn), i);
      spc_sb_appendall(m, " END");
      char *gi = spc_fin(c->k, m);
      spc_sb_appendf(b, "sk, iif(sk = 2, %s || sv, sv) AS sv, pk, pv, ok, iif(ok = 2, %s || ov, ov) AS ov", gi ? gi : "NULL", gi ? gi : "NULL");
      spc_free(gi);
    } else {
      spc_sb_appendall(b, "sk, sv, pk, pv, ok, ov");
    }
    spc_sb_appendall(b, ", 0 AS gk, '' AS gv FROM (");
  }
  if (a->gnames) spc_sb_appendall(b, "SELECT DISTINCT gk, gv FROM (");
  int tbox = c->env->owl2ql && !a->gnames, big = c->env->na >= VKG_COMPOUND, narm = 0;
  int *keep = spc_malloc(sizeof *keep * (size_t)(c->env->na + 1)), nk = 0;
  if (!keep) spc_oom(c->k);
  for (int i = 0; keep && i < c->env->na && !c->k->rc; i++) {
    int skip = arm_skip(c, a, &c->env->a[i]);
    if (skip < 0) break;
    if (skip || (a->gd && a->gd[i] && !strcmp(a->gd[i], "0"))) continue;
    keep[nk++] = i;
  }
  int ua = !c->k->rc && !tbox && nk && atom_ua(c, conds, keep, nk);
  int *grp = !ua && !tbox && nk && !c->k->rc ? atom_groups(c, conds, keep, nk) : 0;
  const char *un = ua || grp ? "UNION ALL" : "UNION";
  char **body = spc_malloc(sizeof *body * (size_t)(nk + 1));
  if (!body) spc_oom(c->k);
  for (int k = 0; body && k < nk; k++) body[k] = 0;
  for (int k = 0; body && k < nk && !c->k->rc; k++) {
    int i = keep[k];
    const spr_assert *as = &c->env->a[i];
    spc_sb *ab = spc_sb_new();
    if (tbox && as->t[2].type != SPR_TT_IRI && as->t[2].type != SPR_TT_BNODE)
      spc_sb_appendf(ab, " * FROM (SELECT sk, sv, pk, pv, iif(ok > %d, vkg_k(vkg_owl_canon(vkg_term(ok, ov))), ok) AS ok, "
                          "iif(ok > %d, vkg_v(vkg_owl_canon(vkg_term(ok, ov))), ov) AS ov, iif(graw = '%s', 0, gk0) AS gk, "
                          "iif(graw = '%s', '', graw) AS gv FROM (SELECT ", SPD_K_BNODE, SPD_K_BNODE, RR_DEFAULT_GRAPH, RR_DEFAULT_GRAPH);
    else
      spc_sb_appendf(ab, " * FROM (SELECT sk, sv, pk, pv, ok, ov, iif(graw = '%s', 0, gk0) AS gk, "
                          "iif(graw = '%s', '', graw) AS gv FROM (SELECT ", RR_DEFAULT_GRAPH, RR_DEFAULT_GRAPH);
    for (int p = 0; p < 4; p++) {
      if (p) spc_sb_appendall(ab, ", ");
      tm_sql(ab, &as->t[p], c->env->base, p, gen_sfx(c));
    }
    spc_sb_appendf(ab, " FROM %s)) WHERE %s", as->src, conds);
    if (a->gd && a->gd[i] && strcmp(a->gd[i], "1")) spc_sb_appendf(ab, " AND %s", a->gd[i]);
    spc_sb_appendall(ab, " AND sv IS NOT NULL AND pv IS NOT NULL AND ov IS NOT NULL AND gv IS NOT NULL");
    if (c->env->owl2ql) {
      char *cols[4] = {"sv", "pv", "ov", "gv"};
      char *und = undeclared_sql(c, as, cols, !c->env->drop);
      if (und) spc_sb_appendf(ab, " AND (%s) IS NULL", und);
      spc_free(und);
    }
    body[k] = spc_fin(c->k, ab);
  }
  if (big) spc_sb_appendall(b, "SELECT * FROM (");
  if (grp && body && !c->k->rc) {
    spc_sb_appendf(b, "SELECT sk, sv, pk, pv, ok, ov, gk, gv FROM %s WHERE 0", c->env->triples);
    for (int g = 0; g <= nk && !c->k->rc; g++) {
      int first = g, cnt = 0;
      for (int k = 0; k <= nk; k++)
        if (grp[k] == g) {
          if (k < first) first = k;
          cnt++;
        }
      if (!cnt) continue;
      if (big && ++narm % VKG_COMPOUND == 0)
        spc_sb_appendf(b, ") UNION ALL SELECT * FROM (SELECT sk, sv, pk, pv, ok, ov, gk, gv FROM %s WHERE 0", c->env->triples);
      if (cnt == 1 && first == nk)
        spc_sb_appendf(b, " UNION ALL SELECT DISTINCT sk, sv, pk, pv, ok, ov, gk, gv FROM %s WHERE %s", c->env->triples, conds);
      else if (cnt == 1)
        spc_sb_appendf(b, " UNION ALL SELECT%s%s", arm_unique(c, keep[first]) ? "" : " DISTINCT", body[first]);
      else {
        spc_sb_appendall(b, " UNION ALL SELECT * FROM (");
        int m = 0;
        if (grp[nk] == g) spc_sb_appendf(b, "SELECT sk, sv, pk, pv, ok, ov, gk, gv FROM %s WHERE %s", c->env->triples, conds), m++;
        for (int k = 0; k < nk; k++)
          if (grp[k] == g) spc_sb_appendf(b, "%sSELECT%s", m++ ? " UNION " : "", body[k]);
        spc_sb_appendall(b, ")");
      }
    }
  } else if (body && !c->k->rc) {
    spc_sb_appendf(b, "SELECT sk, sv, pk, pv, ok, ov, %s, gv FROM %s WHERE %s", tbox ? "max(gk, 0) AS gk" : "gk", c->env->triples, conds);
    if (tbox && a->g && !tbox_every_graph(c, b, a)) {
      for (int k = 0; k < nk; k++) spc_free(body[k]);
      spc_free(body);
      spc_free(grp);
      spc_free(keep);
      spc_free(conds);
      return 0;
    }
    for (int k = 0; k < nk && !c->k->rc; k++) {
      if (big && ++narm % VKG_COMPOUND == 0)
        spc_sb_appendf(b, ") %s SELECT * FROM (SELECT sk, sv, pk, pv, ok, ov, gk, gv FROM %s WHERE 0", un, c->env->triples);
      spc_sb_appendf(b, " %s SELECT%s", un, body[k]);
    }
  }
  for (int k = 0; body && k < nk; k++) spc_free(body[k]);
  spc_free(body);
  spc_free(grp);
  spc_free(keep);
  if (tbox && !a->notop) top_union(c, b, a);
  if (big) spc_sb_appendall(b, ")");
  if (a->gnames) spc_sb_appendall(b, ")");
  if (distinct) spc_sb_appendall(b, ")");
  spc_free(conds);
  return !c->k->rc;
}

static void check_note(spr *c, const atom *a, sp_node **excl, int nexcl) {
  if (c->k->rc) return;
  chk *nc = spc_realloc(c->chk, sizeof *nc * (size_t)(c->nchk + 1));
  sp_node **ex = nexcl ? spc_malloc(sizeof *ex * (size_t)nexcl) : 0;
  if (nc) c->chk = nc;
  if (!nc || (nexcl && !ex)) {
    spc_free(ex);
    spc_oom(c->k);
    return;
  }
  if (nexcl) memcpy(ex, excl, sizeof *ex * (size_t)nexcl);
  chk *k = &c->chk[c->nchk++];
  for (int i = 0; i < 3; i++) k->t[i] = a->t[i];
  k->g = a->g;
  k->excl = ex;
  k->nexcl = nexcl;
}

static void hex_lit(spc_sb *b, const char *v, int n) {
  spc_sb_appendall(b, "CAST(X'");
  for (int i = 0; i < n; i++) spc_sb_appendf(b, "%02X", (unsigned char)v[i]);
  spc_sb_appendall(b, "' AS TEXT)");
}


static char *undeclared_sql(spr *c, const spr_assert *as, char **v, int raise) {
  const spr_tm *p = &as->t[1], *o = &as->t[2];
  if (p->kind == SPR_TM_COLUMN && p->v && !strcmp(p->v, "z.vkg_sup")) return 0;
  if (o->kind == SPR_TM_COLUMN && o->v && !strcmp(o->v, "z.vkg_sup")) return 0;
  int pconst = p->kind == SPR_TM_CONST, istype = pconst && p->v && !strcmp(p->v, RDFNS "type");
  if (pconst && (!istype || o->kind == SPR_TM_CONST)) return 0;
  const char *decl = "SELECT sv FROM %s WHERE gk = -1 AND pk = %d AND pv = '" RDFNS "type' AND ok = %d AND ov IN (%s)";
  char *props = spc_mprintf(decl, c->env->triples, SPD_K_IRI, SPD_K_IRI,
                                "'" OWL_NS "ObjectProperty', '" OWL_NS "DatatypeProperty', '" OWL_NS "AnnotationProperty'");
  char *classes = spc_mprintf(decl, c->env->triples, SPD_K_IRI, SPD_K_IRI, "'" OWL_NS "Class'");
  char *r = 0;
  if (props && classes) {
    const char *fn = raise ? "vkg_undeclared" : "coalesce";
    if (istype)
      r = spc_mprintf("iif((%s) NOT IN (%s), %s(%s, 'class'), NULL)", v[2], classes, fn, v[2]);
    else
      r = spc_mprintf("iif((%s) = '" RDFNS "type', iif((%s) NOT IN (%s), %s(%s, 'class'), NULL), "
                          "iif((%s) NOT IN (%s), %s(%s, 'property'), NULL))",
                          v[1], v[2], classes, fn, v[2], v[1], props, fn, v[1]);
  }
  spc_free(props);
  spc_free(classes);
  if (!r) spc_oom(c->k);
  return r;
}


static sp_node *triple3(spr *c, sp_node *s, sp_node *p, sp_node *o) {
  sp_node *t = spc_tmp_node(c->k, SP_N_TRIPLE, 3, 0);
  if (t) t->kids[0] = s, t->kids[1] = p, t->kids[2] = o;
  return t;
}

static void names_sql(spr *c, spc_sb *b, const sp_node *g) {
  if (c->k->nnamed) {
    if (g->type == SP_N_IRI) {
      if (in_list(c->k->named, c->k->nnamed, g)) spc_sb_appendf(b, "SELECT ?%d AS gv_", spc_param(c->k, g->s, g->sn));
      else spc_sb_appendall(b, "SELECT NULL AS gv_ WHERE 0");
    } else {
      spc_sb_appendall(b, "SELECT column1 AS gv_ FROM (VALUES ");
      for (int i = 0; i < c->k->nnamed; i++) spc_sb_appendf(b, "%s(?%d)", i ? ", " : "", spc_param(c->k, c->k->named[i]->s, c->k->named[i]->sn));
      spc_sb_appendall(b, ")");
    }
  } else if (c->k->nfrom) {
    spc_sb_appendall(b, "SELECT NULL AS gv_ WHERE 0");
  } else {
    atom a = {{0, 0, 0}, g, 1, 0, 0};
    spc_sb_appendall(b, "SELECT gv AS gv_ FROM (");
    atom_sql(c, b, &a);
    spc_sb_appendall(b, ")");
  }
}

static int iri_is(const sp_node *n, const char *iri) {
  return n->type == SP_N_IRI && n->sn == (int)strlen(iri) && !memcmp(n->s, iri, (size_t)n->sn);
}

static int is_qvar(const sp_node *n) { return n->type == SP_N_VAR || n->type == SP_N_BNODE; }

static unsigned decl_kind(const sp_node *o) {
  static const struct {
    const char *iri;
    unsigned k;
  } d[] = {{OWLNS "Class", Q_CLASS},
           {OWLNS "ObjectProperty", Q_OBJP},
           {OWLNS "DatatypeProperty", Q_DATAP},
           {OWLNS "AnnotationProperty", Q_ANNP},
           {OWLNS "NamedIndividual", Q_INDIV},
           {RDFSNS "Datatype", Q_DTYPE}};
  for (size_t i = 0; i < sizeof d / sizeof *d; i++)
    if (iri_is(o, d[i].iri)) return d[i].k;
  return 0;
}

static int same_var(const sp_node *a, const sp_node *b) {
  return a->type == b->type && a->sn == b->sn && !memcmp(a->s, b->s, (size_t)a->sn);
}

static unsigned var_decl(alg *x, const sp_node *v) {
  unsigned k = 0;
  for (int i = 0; i < x->nx; i++) {
    sp_node **t = x->x[i]->kids;
    if (is_qvar(t[0]) && same_var(t[0], v) && iri_is(t[1], RDFNS "type")) k |= decl_kind(t[2]);
  }
  return k;
}

static unsigned const_kind(spr *c, const sp_node *n) {
  if (n->type != SP_N_IRI) return 0;
  int lo = 0, hi = c->env->ndecl;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    const spr_decl *d = &c->env->decl[mid];
    int m = memcmp(d->iri, n->s, (size_t)(d->n < n->sn ? d->n : n->sn));
    if (!m) m = (d->n > n->sn) - (d->n < n->sn);
    if (!m) return d->k;
    if (m < 0) lo = mid + 1;
    else hi = mid;
  }
  return 0;
}

static const char *kind_name(unsigned want) {
  return want == Q_CLASS ? "owl:Class" : want == Q_OBJP ? "owl:ObjectProperty" : want == Q_DATAP ? "owl:DatatypeProperty"
       : want == Q_PROP ? "owl:ObjectProperty or owl:DatatypeProperty" : "owl:ObjectProperty, owl:DatatypeProperty or owl:AnnotationProperty";
}

static int owl_const(spr *c, const sp_node *n, unsigned want, const char *what) {
  if (n->type != SP_N_IRI)
    return spc_error(c->k, spc_mprintf("unsupported: owl2ql query: a literal is used in %s position (SPARQL 1.1 Entailment Regimes "
                                    "\xC2\xA7" "7.1.2, Appendix B)", what));
  if (const_kind(c, n) & want) return 1;
  return spc_error(c->k, spc_mprintf("unsupported: owl2ql query: <%.*s> is used in %s position but the queried ontology does not "
                                  "declare it rdf:type %s (SPARQL 1.1 Entailment Regimes \xC2\xA7" "7.2 C3, Appendix B; PLAN \xC2\xA7" "1)",
                                  n->sn, n->s, what, kind_name(want)));
}

static int need_add(spr *c, const sp_node *v, unsigned k) {
  for (int i = 0; i < c->nnd; i++)
    if (same_var(c->ndv[i], v)) {
      if (!(c->ndk[i] &= k))
        return spc_error(c->k, spc_mprintf("unsupported: owl2ql query: ?%.*s has no legal typing; its positions require different "
                                        "entity kinds (%s)", v->sn, v->s, ER_TYPING));
      return 1;
    }
  if (c->nnd == c->cnd) {
    int n = c->cnd ? 2 * c->cnd : 8;
    const sp_node **nv = spc_realloc(c->ndv, sizeof *nv * (size_t)n);
    if (nv) c->ndv = nv;
    unsigned *nk = nv ? spc_realloc(c->ndk, sizeof *nk * (size_t)n) : 0;
    if (!nk) return spc_oom(c->k);
    c->ndk = nk;
    c->cnd = n;
  }
  c->ndv[c->nnd] = v;
  c->ndk[c->nnd++] = k;
  return 1;
}

static int owl_pos(spr *c, alg *x, const sp_node *n, unsigned want, const char *what) {
  if (!is_qvar(n)) return owl_const(c, n, want, what);
  if (n->type == SP_N_BNODE) {
    spc_error(c->k, spc_mprintf("not implemented: owl2ql query: a blank node in %s position is a class or property expression "
                             "template (OWL 2 Mapping to RDF Graphs \xC2\xA7" "3.2.4, \xC2\xA7" "3.2.5; PLAN \xC2\xA7" "9 phase 6)", what));
    return 0;
  }
  unsigned d = var_decl(x, n);
  if (d & want) return 1;
  if (d & (Q_CLASS | Q_PROP | Q_ANNP | Q_DTYPE | Q_INDIV))
    return spc_error(c->k, spc_mprintf("unsupported: owl2ql query: ?%.*s is used in %s position but the basic graph pattern declares "
                                    "it as another kind (%s)", n->sn, n->s, what, ER_TYPING));
  return need_add(c, n, want);
}

static int reserved_iri(const sp_node *n) {
  static const char *const ns[] = {OWLNS, RDFSNS, RDFNS, "http://www.w3.org/2001/XMLSchema#"};
  for (size_t i = 0; i < sizeof ns / sizeof *ns; i++)
    if (n->type == SP_N_IRI && n->sn > (int)strlen(ns[i]) && !memcmp(n->s, ns[i], strlen(ns[i]))) return 1;
  return 0;
}

static int is_datatype_iri(const sp_node *n) {
  static const char *const ns[] = {"http://www.w3.org/2001/XMLSchema#", RDFSNS "Literal", RDFNS "PlainLiteral", RDFNS "XMLLiteral",
                                   RDFNS "langString", OWLNS "real", OWLNS "rational"};
  for (size_t i = 0; i < sizeof ns / sizeof *ns; i++)
    if (n->type == SP_N_IRI && n->sn >= (int)strlen(ns[i]) && !memcmp(n->s, ns[i], strlen(ns[i]))) return 1;
  return 0;
}

enum { R_CLASS = 1, R_PROP = 2, R_INDIV = 4, R_LIT = 8 };

static void role_note(const sp_node **vs, unsigned *rs, int *nv, const sp_node *n, unsigned r) {
  if (n->type != SP_N_VAR || !r) return;
  for (int i = 0; i < *nv; i++)
    if (same_var(vs[i], n)) {
      rs[i] |= r;
      return;
    }
  vs[*nv] = n;
  rs[(*nv)++] = r;
}

static int owl_pred(spr *c, alg *x, sp_node **t, unsigned *orole) {
  *orole = 0;
  if (is_qvar(t[1])) {
    unsigned d = var_decl(x, t[1]);
    if (t[1]->type == SP_N_VAR && !(d & (Q_PROP | Q_ANNP))) return owl_pos(c, x, t[1], Q_PROP | Q_ANNP, "a property") ? 3 : 0;
    if (!owl_pos(c, x, t[1], Q_PROP | Q_ANNP, "a property")) return 0;
    if (!(d & Q_PROP)) return 2;
    unsigned k = d & Q_PROP;
    *orole = k == Q_OBJP ? R_INDIV : k == Q_DATAP ? R_LIT : 0;
    return 1;
  }
  if (!owl_const(c, t[1], Q_PROP | Q_ANNP, "a predicate")) return 0;
  unsigned k = const_kind(c, t[1]);
  if (!(k & Q_PROP)) return 2;
  if ((k & Q_PROP) == Q_OBJP && t[2]->type == SP_N_LIT)
    return spc_error(c->k, spc_mprintf("unsupported: owl2ql query: object property <%.*s> has a literal object, so the triple pattern "
                                    "cannot be parsed into an ObjectPropertyAssertion (SPARQL 1.1 Entailment Regimes \xC2\xA7" "7.2 C3, "
                                    "Appendix B)", t[1]->sn, t[1]->s));
  if ((k & Q_PROP) == Q_DATAP && t[2]->type == SP_N_IRI)
    return spc_error(c->k, spc_mprintf("unsupported: owl2ql query: data property <%.*s> has an IRI object, so the triple pattern "
                                    "cannot be parsed into a DataPropertyAssertion (SPARQL 1.1 Entailment Regimes \xC2\xA7" "7.2 C3, "
                                    "Appendix B)", t[1]->sn, t[1]->s));
  *orole = (k & Q_PROP) == Q_OBJP ? R_INDIV : (k & Q_PROP) == Q_DATAP ? R_LIT : 0;
  return 1;
}

static int owl_bgp(spr *c, alg *x) {
  static const char *const cls_p[] = {RDFSNS "subClassOf", OWLNS "equivalentClass", OWLNS "disjointWith"};
  static const char *const prop_p[] = {RDFSNS "subPropertyOf", OWLNS "equivalentProperty", OWLNS "propertyDisjointWith"};
  static const char *const tops[] = {OWLNS "topObjectProperty", OWLNS "bottomObjectProperty", OWLNS "topDataProperty",
                                     OWLNS "bottomDataProperty", OWLNS "deprecated", OWLNS "versionInfo", OWLNS "priorVersion",
                                     OWLNS "backwardCompatibleWith", OWLNS "incompatibleWith"};
  int instance = 0, later = 0, nv = 0, npa = 0;
  c->nnd = 0;
  const sp_node **vs = spc_malloc(sizeof *vs * (size_t)(3 * x->nx + 1));
  unsigned *rs = spc_malloc(sizeof *rs * (size_t)(3 * x->nx + 1));
  int *pa = spc_malloc(sizeof *pa * (size_t)(x->nx + 1));
  if (!vs || !rs || !pa) {
    spc_free(vs);
    spc_free(rs);
    spc_free(pa);
    return spc_oom(c->k);
  }
  for (int i = 0; i < x->nx && !c->k->rc; i++) {
    sp_node **t = x->x[i]->kids;
    int done = 0;
    if (t[0]->type == SP_N_LIT) {
      spc_error(c->k, spc_mprintf("unsupported: owl2ql query: a literal is used in subject position, so the triple pattern cannot be "
                               "parsed into an OWL axiom or assertion (OWL 2 Mapping to RDF Graphs \xC2\xA7" "3; SPARQL 1.1 Entailment "
                               "Regimes Appendix B)"));
      break;
    }
    if (iri_is(t[1], RDFNS "type")) {
      unsigned k = decl_kind(t[2]);
      if (k && t[0]->type == SP_N_BNODE) owl_pos(c, x, t[0], k, "an entity");
      else if (k) continue;
      else if (!is_qvar(t[2]) && reserved_iri(t[2]) && t[0]->type == SP_N_BNODE) later = 1;
      else if (!is_qvar(t[2]) && reserved_iri(t[2]) && !iri_is(t[2], OWLNS "Thing") && !iri_is(t[2], OWLNS "Nothing")) {
        spc_error(c->k, spc_mprintf("unsupported: owl2ql query: <%.*s> is reserved vocabulary, not an OWL class, so the triple "
                                 "pattern cannot be parsed into a ClassAssertion (OWL 2 Structural Specification \xC2\xA7" "2.4; "
                                 "SPARQL 1.1 Entailment Regimes Appendix B, CP 4)", t[2]->sn, t[2]->s));
      } else if (owl_pos(c, x, t[2], Q_CLASS, "a class")) {
        instance = 1;
        role_note(vs, rs, &nv, t[0], R_INDIV);
        role_note(vs, rs, &nv, t[2], R_CLASS);
      }
      continue;
    }
    for (size_t j = 0; j < 3 && !done; j++)
      if (iri_is(t[1], cls_p[j])) {
        done = 1;
        if (owl_pos(c, x, t[0], Q_CLASS, "a class")) owl_pos(c, x, t[2], Q_CLASS, "a class");
        role_note(vs, rs, &nv, t[0], R_CLASS);
        role_note(vs, rs, &nv, t[2], R_CLASS);
      }
    for (size_t j = 0; j < 3 && !done; j++)
      if (iri_is(t[1], prop_p[j])) {
        done = 1;
        if (owl_pos(c, x, t[0], Q_PROP, "a property")) owl_pos(c, x, t[2], Q_PROP, "a property");
        role_note(vs, rs, &nv, t[0], R_PROP);
        role_note(vs, rs, &nv, t[2], R_PROP);
      }
    for (size_t j = 0; j < sizeof tops / sizeof *tops && !done; j++)
      if (iri_is(t[1], tops[j])) {
        done = 1;
        instance = 1;
        if (j < 4) {
          role_note(vs, rs, &nv, t[0], R_INDIV);
          role_note(vs, rs, &nv, t[2], j < 2 ? R_INDIV : R_LIT);
        }
      }
    if (done) continue;
    if (iri_is(t[1], OWLNS "differentFrom")) {
      if (t[2]->type == SP_N_LIT)
        spc_error(c->k, spc_mprintf("unsupported: owl2ql query: owl:differentFrom has a literal object, so the triple pattern cannot "
                                 "be parsed into a DifferentIndividuals axiom (OWL 2 Mapping to RDF Graphs \xC2\xA7" "3; SPARQL 1.1 "
                                 "Entailment Regimes \xC2\xA7" "7.2 C3, Appendix B)"));
      else if (t[0]->type == SP_N_BNODE || t[2]->type == SP_N_BNODE)
        spc_error(c->k, spc_mprintf("not implemented: owl2ql query: a blank node in an owl:differentFrom triple pattern would need "
                                 "inequality over anonymous individuals (PLAN \xC2\xA7" "9 phase 6)"));
      instance = 1;
      role_note(vs, rs, &nv, t[0], R_INDIV);
      role_note(vs, rs, &nv, t[2], R_INDIV);
      continue;
    }
    if (iri_is(t[1], OWLNS "inverseOf")) {
      if (owl_pos(c, x, t[0], Q_OBJP, "an object property")) owl_pos(c, x, t[2], Q_OBJP, "an object property");
      role_note(vs, rs, &nv, t[0], R_PROP);
      role_note(vs, rs, &nv, t[2], R_PROP);
    } else if (iri_is(t[1], RDFSNS "domain") || iri_is(t[1], RDFSNS "range")) {
      if (!owl_pos(c, x, t[0], Q_PROP, "a property")) break;
      role_note(vs, rs, &nv, t[0], R_PROP);
      if (is_qvar(t[2]) && (var_decl(x, t[2]) & Q_DTYPE)) later = 1;
      else if (is_datatype_iri(t[2])) later = 1;
      else if (owl_pos(c, x, t[2], Q_CLASS, "a class")) role_note(vs, rs, &nv, t[2], R_CLASS);
    } else if (iri_is(t[1], RDFNS "first") || iri_is(t[1], RDFNS "rest")) {
      later = 1;
    } else if (is_qvar(t[1]) || !(t[1]->type == SP_N_IRI && ((t[1]->sn > (int)strlen(OWLNS) && !memcmp(t[1]->s, OWLNS, strlen(OWLNS))) ||
                                                               (t[1]->sn > (int)strlen(RDFSNS) && !memcmp(t[1]->s, RDFSNS, strlen(RDFSNS)))))) {
      unsigned orole;
      int r = owl_pred(c, x, t, &orole);
      if (r == 1) {
        instance = 1;
        role_note(vs, rs, &nv, t[0], R_INDIV);
        role_note(vs, rs, &nv, t[1], R_PROP);
        role_note(vs, rs, &nv, t[2], orole);
      } else if (r == 2) {
        instance = 1;
      } else if (r == 3) {
        instance = 1;
        pa[npa++] = i;
        role_note(vs, rs, &nv, t[1], R_PROP);
      }
    } else if (t[1]->sn > (int)strlen(OWLNS) && !memcmp(t[1]->s, OWLNS, strlen(OWLNS))) {
      later = 1;
    }
  }
  for (int j = 0; j < npa && !c->k->rc; j++) {
    sp_node **t = x->x[pa[j]]->kids;
    unsigned k = Q_OBJP | Q_DATAP | Q_ANNP, so = 0, oo = 0;
    for (int i = 0; i < nv; i++) {
      if (same_var(vs[i], t[0])) so = rs[i];
      if (same_var(vs[i], t[2])) oo = rs[i];
    }
    if (t[2]->type == SP_N_LIT) k &= Q_DATAP | Q_ANNP;
    else if (t[2]->type == SP_N_IRI) k &= Q_OBJP | Q_ANNP;
    else if (oo & R_INDIV) k &= Q_OBJP;
    else if (oo & R_LIT) k &= Q_DATAP;
    if (is_qvar(t[0]) && (var_decl(x, t[0]) & (Q_CLASS | Q_PROP | Q_ANNP | Q_DTYPE))) so |= R_CLASS;
    if (is_qvar(t[2]) && (var_decl(x, t[2]) & (Q_CLASS | Q_PROP | Q_ANNP | Q_DTYPE))) oo |= R_CLASS;
    if ((oo | so) & (R_CLASS | R_PROP)) k &= Q_ANNP;
    if (!k)
      spc_error(c->k, spc_mprintf("unsupported: owl2ql query: ?%.*s has no legal typing as an object, data or annotation property "
                               "(%s)", t[1]->sn, t[1]->s, ER_TYPING));
    else need_add(c, t[1], k);
  }
  spc_free(pa);
  static const char *const rname[] = {"a class", "a property", "an individual", "a literal"};
  for (int i = 0; i < nv && !c->k->rc; i++) {
    unsigned r = rs[i];
    if (!(r & (r - 1)) || r == (R_INDIV | R_LIT)) continue;
    int a = 0, b;
    while (!(r & (1u << a))) a++;
    for (b = a + 1; !(r & (1u << b)); b++) {}
    spc_error(c->k, spc_mprintf("unsupported: owl2ql query: ?%.*s used as both %s and %s (SPARQL 1.1 Entailment Regimes \xC2\xA7" "7.1.3, "
                             "\xC2\xA7" "7.2 C3; PLAN \xC2\xA7" "10.5)", vs[i]->sn, vs[i]->s, rname[a], rname[b]));
  }
  spc_free(vs);
  spc_free(rs);
  if (c->k->rc) return 0;
  if (later)
    return spc_error(c->k, spc_mprintf("not implemented: owl2ql query: this axiom template (OWL 2 Mapping to RDF Graphs \xC2\xA7" "3.2.4, "
                                    "\xC2\xA7" "3.2.5; PLAN \xC2\xA7" "9 phase 6)"));
  for (int i = 0; i < x->nx && instance; i++)
    for (int p = 0; p < 3; p++)
      if (x->x[i]->kids[p]->type == SP_N_BNODE) return 2;
  return 1;
}

static spc_rel *c_bgp_raw(spr *c, alg *x, const sp_node *g);

static spc_rel *c_bgp_typed(spr *c, alg *x, const sp_node *g) {
  static const char *const decl[] = {OWLNS "Class", OWLNS "ObjectProperty", OWLNS "DatatypeProperty", OWLNS "AnnotationProperty"};
  static const unsigned bits[] = {Q_CLASS, Q_OBJP, Q_DATAP, Q_ANNP};
  int nn = c->nnd;
  const sp_node **nv = spc_malloc(sizeof *nv * (size_t)nn);
  unsigned *nk = spc_malloc(sizeof *nk * (size_t)nn);
  sp_node **arr = spc_malloc(sizeof *arr * (size_t)(x->nx + nn));
  sp_node *ty = spc_tmp_node(c->k, SP_N_IRI, 0, RDFNS "type");
  spc_rel *acc = 0;
  if (!nv || !nk || !arr || !ty) {
    spc_oom(c->k);
    goto done;
  }
  memcpy(nv, c->ndv, sizeof *nv * (size_t)nn);
  memcpy(nk, c->ndk, sizeof *nk * (size_t)nn);
  memcpy(arr, x->x, sizeof *arr * (size_t)x->nx);
  long total = 1;
  for (int j = 0; j < nn; j++) {
    int m = 0;
    for (int b = 0; b < 4; b++) m += (nk[j] & bits[b]) != 0;
    total *= m;
    if (total > VKG_OWL_READINGS) {
      spc_error(c->k, spc_mprintf("limit: owl2ql query: the untyped variables of a basic graph pattern have more than %d typed "
                               "readings (PLAN \xC2\xA7" "10.12)", VKG_OWL_READINGS));
      goto done;
    }
  }
  for (long r = 0; r < total && !c->k->rc; r++) {
    long q = r;
    for (int j = 0; j < nn && !c->k->rc; j++) {
      int opts[4], m = 0;
      for (int b = 0; b < 4; b++)
        if (nk[j] & bits[b]) opts[m++] = b;
      sp_node *d = spc_tmp_node(c->k, SP_N_IRI, 0, decl[opts[q % m]]);
      q /= m;
      arr[x->nx + j] = d ? triple3(c, (sp_node *)nv[j], ty, d) : 0;
    }
    if (c->k->rc) break;
    alg y = *x;
    y.x = arr;
    y.nx = x->nx + nn;
    spc_rel *one = c_bgp_raw(c, &y, g);
    acc = acc ? spc_union(c->k, acc, one) : one;
    if (!acc) break;
  }
done:
  spc_free(nv);
  spc_free(nk);
  spc_free(arr);
  if (c->k->rc) {
    spc_rel_free(acc);
    return 0;
  }
  return acc;
}

#define VKG_TW_LIMIT 128
#define VKG_TW_SETS 4096
#define TW_LIM "PLAN \xC2\xA7" "10.10"

enum { TW_NEVER, TW_TYPE, TW_PROP };

typedef struct {
  int nst;
  unsigned char *data, *valid;
  int *coff, *ch;
  unsigned char *lab;
} twtree;

typedef struct {
  uint64_t t;
  uint64_t *qa;
  const sp_node **roots;
  int nroots;
  unsigned char *gen;
} twit;

typedef struct {
  spr *c;
  alg *x;
  const sp_node *g;
  twtree tr;
  const sp_node **bn;
  int nb;
  int *akind, *alab;
  int aw, nl;
  twit *w;
  int nw, capw;
  int *pst, *ppar, np, capp;
  int *iv, *vmap, *assign, *order, *bp, niv;
  uint64_t *qa;
} twctx;

static void member_sql(spr *c, spc_sb *b, const spr_cons *m, const sp_node *g);

static int tw_bn(twctx *t, const sp_node *n) {
  if (n->type != SP_N_BNODE) return -1;
  for (int i = 0; i < t->nb; i++)
    if (same_var(t->bn[i], n)) return i;
  return -1;
}

static int tw_grow(void *pp, int *cap, int need, size_t sz) {
  if (need <= *cap) return 1;
  int n = *cap ? *cap : 16;
  while (n < need) n *= 2;
  void *np = spc_realloc(*(void **)pp, sz * (size_t)n);
  if (!np) return 0;
  *(void **)pp = np;
  *cap = n;
  return 1;
}

static int tw_tree(twctx *t) {
  spr *c = t->c;
  const spr_cons *k = c->env->cons;
  int n = c->env->ncons, nst = 0;
  for (int i = 0; i < n; i++) {
    int s = k[i].kind == SPR_CONS_TWCHILD ? k[i].inv : k[i].kind >= SPR_CONS_GEN ? atoi(k[i].a) : -1;
    if (s + 1 > nst) nst = s + 1;
  }
  twtree *tr = &t->tr;
  tr->nst = nst;
  tr->data = spc_malloc((size_t)nst + 1);
  tr->valid = spc_malloc((size_t)nst + 1);
  tr->coff = spc_malloc(sizeof *tr->coff * (size_t)(nst + 2));
  int nch = 0;
  for (int i = 0; i < n; i++) nch += k[i].kind == SPR_CONS_TWCHILD;
  tr->ch = spc_malloc(sizeof *tr->ch * (size_t)(nch + 1));
  tr->lab = spc_malloc((size_t)nst * (size_t)t->nl + 1);
  if (!tr->data || !tr->valid || !tr->coff || !tr->ch || !tr->lab) return spc_oom(c->k);
  memset(tr->data, 0, (size_t)nst + 1);
  memset(tr->valid, 0, (size_t)nst + 1);
  memset(tr->coff, 0, sizeof *tr->coff * (size_t)(nst + 2));
  memset(tr->lab, 0, (size_t)nst * (size_t)t->nl + 1);
  for (int i = 0; i < n; i++)
    if (k[i].kind == SPR_CONS_TWCHILD) {
      int p = atoi(k[i].a);
      tr->coff[(p < 0 ? nst : p) + 1]++;
      tr->valid[k[i].inv] = 1;
      tr->data[k[i].inv] = k[i].b[0] == 'd';
    }
  for (int s = 0; s <= nst; s++) tr->coff[s + 1] += tr->coff[s];
  int *fill = spc_malloc(sizeof *fill * (size_t)(nst + 1));
  if (!fill) return spc_oom(c->k);
  memcpy(fill, tr->coff, sizeof *fill * (size_t)(nst + 1));
  for (int i = 0; i < n; i++)
    if (k[i].kind == SPR_CONS_TWCHILD) {
      int p = atoi(k[i].a);
      tr->ch[fill[p < 0 ? nst : p]++] = k[i].inv;
    }
  spc_free(fill);
  for (int i = 0; i < n; i++) {
    if (k[i].kind != SPR_CONS_TWCLASS && k[i].kind != SPR_CONS_TWROLE) continue;
    int s = atoi(k[i].a), bn = (int)strlen(k[i].b);
    unsigned char bit = k[i].kind == SPR_CONS_TWCLASS ? 4 : k[i].inv ? 2 : 1;
    for (int a = 0; a < t->x->nx; a++) {
      if (t->akind[a] != (k[i].kind == SPR_CONS_TWCLASS ? TW_TYPE : TW_PROP)) continue;
      const sp_node *l = t->x->x[a]->kids[t->akind[a] == TW_TYPE ? 2 : 1];
      if (l->sn == bn && !memcmp(l->s, k[i].b, (size_t)bn)) tr->lab[(size_t)s * (size_t)t->nl + (size_t)t->alab[a]] |= bit;
    }
  }
  return 1;
}

static int tw_child(twctx *t, int n, int st) {
  for (int i = 0; i < t->np; i++)
    if (t->ppar[i] == n && t->pst[i] == st) return i;
  int c1 = t->capp, c2 = t->capp;
  if (!tw_grow(&t->pst, &c1, t->np + 1, sizeof *t->pst) || !tw_grow(&t->ppar, &c2, t->np + 1, sizeof *t->ppar)) return spc_oom(t->c->k), -1;
  t->capp = c1;
  t->pst[t->np] = st;
  t->ppar[t->np] = n;
  return t->np++;
}

static int tw_node(twctx *t, const sp_node *n, int upto) {
  int b = tw_bn(t, n);
  if (b < 0 || t->vmap[b] < 0) return 0;
  int v = t->vmap[b];
  for (int k = 0; k < upto; k++)
    if (t->order[k] == v) return t->assign[v];
  return -1;
}

static int tw_atom_ok(twctx *t, int a, int upto) {
  sp_node **x = t->x->x[a]->kids;
  int l = t->alab[a], ns = tw_node(t, x[0], upto);
  if (ns < 0) return 1;
  const twtree *tr = &t->tr;
  if (t->akind[a] == TW_TYPE) {
    int st = t->pst[ns];
    return st >= 0 && !tr->data[st] && (tr->lab[(size_t)st * (size_t)t->nl + (size_t)l] & 4);
  }
  if (t->akind[a] != TW_PROP) return 0;
  int no = tw_node(t, x[2], upto);
  if (no < 0) return 1;
  if (no > 0 && t->ppar[no] == ns && t->pst[no] >= 0 && (tr->lab[(size_t)t->pst[no] * (size_t)t->nl + (size_t)l] & 1)) return 1;
  if (ns > 0 && t->ppar[ns] == no && t->pst[ns] >= 0 && !tr->data[t->pst[ns]] && (tr->lab[(size_t)t->pst[ns] * (size_t)t->nl + (size_t)l] & 2))
    return 1;
  return 0;
}

static int tw_atoms_ok(twctx *t, int upto) {
  for (int a = 0; a < t->x->nx; a++)
    if ((t->qa[a >> 6] >> (a & 63) & 1) && !tw_atom_ok(t, a, upto)) return 0;
  return 1;
}

static int tw_dfs(twctx *t, int k) {
  if (t->c->k->rc) return 0;
  if (k == t->niv) return tw_atoms_ok(t, k);
  int u = t->order[k], nw = t->assign[t->bp[k]], p = t->ppar[nw], st = t->pst[nw];
  if (p > 0) {
    t->assign[u] = p;
    if (tw_atoms_ok(t, k + 1) && tw_dfs(t, k + 1)) return 1;
  }
  if (st < 0 || t->tr.data[st]) return 0;
  for (int i = t->tr.coff[st]; i < t->tr.coff[st + 1] && !t->c->k->rc; i++) {
    int cn = tw_child(t, nw, t->tr.ch[i]);
    if (cn < 0) return 0;
    t->assign[u] = cn;
    if (tw_atoms_ok(t, k + 1) && tw_dfs(t, k + 1)) return 1;
  }
  return 0;
}

static int tw_try(twctx *t, int anchor, int st, int detached) {
  t->np = 0;
  if (tw_child(t, -1, -1) < 0) return 0;
  int n0 = detached ? tw_child(t, -2, st) : tw_child(t, 0, st);
  if (n0 < 0) return 0;
  int nq = 0, *seen = t->bp;
  for (int i = 0; i < t->niv; i++) seen[i] = -1;
  t->order[nq] = anchor;
  t->assign[anchor] = n0;
  seen[anchor] = -2;
  int *par = spc_malloc(sizeof *par * (size_t)t->niv);
  if (!par) return spc_oom(t->c->k);
  par[nq++] = anchor;
  for (int h = 0; h < nq; h++) {
    int u = t->order[h];
    for (int a = 0; a < t->x->nx; a++) {
      if (!(t->qa[a >> 6] >> (a & 63) & 1) || t->akind[a] == TW_TYPE) continue;
      sp_node **x = t->x->x[a]->kids;
      int bs = tw_bn(t, x[0]), bo = tw_bn(t, x[2]);
      int vs = bs >= 0 ? t->vmap[bs] : -1, vo = bo >= 0 ? t->vmap[bo] : -1, v = vs == u ? vo : vo == u ? vs : -1;
      if (v < 0 || seen[v] != -1) continue;
      seen[v] = u;
      t->order[nq] = v;
      par[nq++] = u;
    }
  }
  for (int i = 0; i < t->niv; i++) t->bp[i] = par[i];
  spc_free(par);
  if (nq != t->niv) return 0;
  return tw_atoms_ok(t, 1) && tw_dfs(t, 1);
}

static int tw_same(const sp_node *a, const sp_node *b) {
  return a->type == b->type && a->sn == b->sn && !memcmp(a->s, b->s, (size_t)a->sn) &&
         ((!a->dt && !b->dt) || (a->dt && b->dt && !strcmp(a->dt, b->dt))) && ((!a->lang && !b->lang) || (a->lang && b->lang && !strcmp(a->lang, b->lang)));
}

static int tw_test(twctx *t, uint64_t T) {
  spr *c = t->c;
  alg *x = t->x;
  int aw = t->aw, nroots = 0, consts = 0, anchor = -1;
  uint64_t *qa = spc_malloc(sizeof *qa * (size_t)aw);
  const sp_node **roots = spc_malloc(sizeof *roots * (size_t)(2 * x->nx + 1));
  if (!qa || !roots) {
    spc_free(qa);
    spc_free(roots);
    return spc_oom(c->k);
  }
  memset(qa, 0, sizeof *qa * (size_t)aw);
  t->niv = 0;
  for (int i = 0; i < t->nb; i++) t->vmap[i] = (T >> i & 1) ? t->niv++ : -1;
  int bad = 0;
  for (int a = 0; a < x->nx && !bad; a++) {
    sp_node **k = x->x[a]->kids;
    int bs = tw_bn(t, k[0]), bo = t->akind[a] == TW_TYPE ? -1 : tw_bn(t, k[2]);
    int is = bs >= 0 && (T >> bs & 1), io = bo >= 0 && (T >> bo & 1);
    if (!is && !io) continue;
    qa[a >> 6] |= (uint64_t)1 << (a & 63);
    if (t->akind[a] == TW_NEVER || (t->akind[a] == TW_PROP && tw_same(k[0], k[2]))) bad = 1;
    for (int p = 0; p < 3 && !bad; p += 2) {
      if (p == 2 && t->akind[a] == TW_TYPE) break;
      const sp_node *n = k[p];
      int b = tw_bn(t, n);
      if (b >= 0 && (T >> b & 1)) continue;
      if (anchor < 0) anchor = t->vmap[p ? bs : bo];
      if (n->type == SP_N_LIT) bad = 1;
      int dup = 0;
      for (int r = 0; r < nroots && !dup; r++) dup = tw_same(roots[r], n);
      if (dup) continue;
      if (n->type == SP_N_IRI && ++consts > 1) bad = 1;
      roots[nroots++] = n;
    }
  }
  unsigned char *gen = bad ? 0 : spc_malloc((size_t)t->tr.nst + 1);
  int found = 0;
  if (!bad && !gen) spc_oom(c->k);
  if (gen) {
    memset(gen, 0, (size_t)t->tr.nst + 1);
    t->qa = qa;
    if (nroots) {
      for (int i = t->tr.coff[t->tr.nst]; i < t->tr.coff[t->tr.nst + 1] && !c->k->rc; i++)
        if (tw_try(t, anchor, t->tr.ch[i], 0)) gen[t->tr.ch[i]] = found = 1;
    } else {
      unsigned char *ok = spc_malloc((size_t)t->tr.nst + 1);
      int *stack = spc_malloc(sizeof *stack * (size_t)(t->tr.nst + 1));
      unsigned char *vis = spc_malloc((size_t)t->tr.nst + 1);
      if (!ok || !stack || !vis) spc_oom(c->k);
      if (ok) memset(ok, 0, (size_t)t->tr.nst + 1);
      for (int s = 0; s < t->tr.nst && !c->k->rc; s++) {
        if (!t->tr.valid[s] || t->tr.data[s]) continue;
        for (int v = 0; v < t->niv && !ok[s] && !c->k->rc; v++) ok[s] = (unsigned char)tw_try(t, v, s, 1);
      }
      for (int i = t->tr.coff[t->tr.nst]; i < t->tr.coff[t->tr.nst + 1] && !c->k->rc; i++) {
        int g0 = t->tr.ch[i], ns = 0, hit = 0;
        memset(vis, 0, (size_t)t->tr.nst + 1);
        stack[ns++] = g0;
        vis[g0] = 1;
        while (ns && !hit) {
          int s = stack[--ns];
          hit = ok[s];
          for (int j = t->tr.coff[s]; j < t->tr.coff[s + 1] && !t->tr.data[s]; j++)
            if (!vis[t->tr.ch[j]]) vis[t->tr.ch[j]] = 1, stack[ns++] = t->tr.ch[j];
        }
        if (hit) gen[g0] = found = 1;
      }
      spc_free(ok);
      spc_free(stack);
      spc_free(vis);
    }
    t->qa = 0;
  }
  if (!found || c->k->rc || !tw_grow(&t->w, &t->capw, t->nw + 1, sizeof *t->w)) {
    if (found && !c->k->rc) spc_oom(c->k);
    spc_free(qa);
    spc_free(roots);
    spc_free(gen);
    return !c->k->rc;
  }
  t->w[t->nw++] = (twit){T, qa, roots, nroots, gen};
  return 1;
}

static int tw_witnesses(twctx *t) {
  spr *c = t->c;
  uint64_t *adj = spc_malloc(sizeof *adj * (size_t)t->nb), *set = 0, *stack = 0;
  int cap = 1024, nset = 0, ns = 0, caps = 0;
  set = spc_malloc(sizeof *set * (size_t)cap);
  if (!adj || !set) {
    spc_free(adj);
    spc_free(set);
    return spc_oom(c->k);
  }
  memset(adj, 0, sizeof *adj * (size_t)t->nb);
  memset(set, 0, sizeof *set * (size_t)cap);
  for (int a = 0; a < t->x->nx; a++) {
    if (t->akind[a] == TW_TYPE) continue;
    sp_node **k = t->x->x[a]->kids;
    int s = tw_bn(t, k[0]), o = tw_bn(t, k[2]);
    if (s >= 0 && o >= 0 && s != o) {
      adj[s] |= (uint64_t)1 << o;
      adj[o] |= (uint64_t)1 << s;
    }
  }
  for (int v = 0; v < t->nb && !c->k->rc; v++) {
    if (!tw_grow(&stack, &caps, ns + 1, sizeof *stack)) {
      spc_oom(c->k);
      break;
    }
    stack[ns++] = (uint64_t)1 << v;
    while (ns && !c->k->rc) {
      uint64_t m = stack[--ns];
      unsigned h = (unsigned)((m * 0x9E3779B97F4A7C15ull) >> 40) & (unsigned)(cap - 1);
      while (set[h] && set[h] != m) h = (h + 1) & (unsigned)(cap - 1);
      if (set[h]) continue;
      if (++nset > VKG_TW_SETS) {
        spc_error(c->k, spc_mprintf("limit: owl2ql query: tree-witness rewriting needs more than %d connected sets of blank nodes (%s)",
                                 VKG_TW_SETS, TW_LIM));
        break;
      }
      set[h] = m;
      if (2 * nset > cap) {
        int nc = 2 * cap;
        uint64_t *n2 = spc_malloc(sizeof *n2 * (size_t)nc);
        if (!n2) {
          spc_oom(c->k);
          break;
        }
        memset(n2, 0, sizeof *n2 * (size_t)nc);
        for (int i = 0; i < cap; i++)
          if (set[i]) {
            unsigned g = (unsigned)((set[i] * 0x9E3779B97F4A7C15ull) >> 40) & (unsigned)(nc - 1);
            while (n2[g]) g = (g + 1) & (unsigned)(nc - 1);
            n2[g] = set[i];
          }
        spc_free(set);
        set = n2;
        cap = nc;
      }
      if (!tw_test(t, m)) break;
      for (int x = 0; x < t->nb; x++) {
        if (!(m >> x & 1)) continue;
        uint64_t nx = adj[x] & ~m;
        for (int y = 0; y < t->nb; y++)
          if (nx >> y & 1) {
            if (!tw_grow(&stack, &caps, ns + 1, sizeof *stack)) {
              spc_oom(c->k);
              break;
            }
            stack[ns++] = m | (uint64_t)1 << y;
          }
      }
    }
  }
  spc_free(adj);
  spc_free(set);
  spc_free(stack);
  return !c->k->rc;
}

static int tw_free_of(const twctx *t, const uint64_t *used, int i) {
  for (int j = 0; j < t->aw; j++)
    if (used[j] & t->w[i].qa[j]) return 0;
  return 1;
}

static long tw_count(twctx *t, int i, uint64_t *used) {
  if (i == t->nw) return 1;
  long n = tw_count(t, i + 1, used);
  if (n > VKG_TW_LIMIT || !tw_free_of(t, used, i)) return n;
  uint64_t *u2 = spc_malloc(sizeof *u2 * (size_t)t->aw);
  if (!u2) return spc_oom(t->c->k), VKG_TW_LIMIT + 1;
  for (int j = 0; j < t->aw; j++) u2[j] = used[j] | t->w[i].qa[j];
  n += tw_count(t, i + 1, u2);
  spc_free(u2);
  return n;
}

static spc_rel *tw_member(twctx *t, const twit *w) {
  spr *c = t->c;
  spc_rel *r = spc_rel_new(c->k);
  if (!r) return 0;
  r->g = t->g != 0;
  spc_sb *b = spc_sb_new();
  spc_sb_appendall(b, "SELECT DISTINCT ");
  int first = 1;
  if (t->g) spc_sep(b, &first), spc_sb_appendall(b, "m.gv AS gv_");
  for (int i = 0; i < w->nroots && !c->k->rc; i++) {
    if (!is_qvar(w->roots[i])) continue;
    int id = spc_var_id(c->k, w->roots[i]);
    if (id < 0 || spc_rel_find(r, id) >= 0) continue;
    spc_rel_add(c->k, r, id, 0);
    spc_sep(b, &first);
    spc_sb_appendf(b, "m.sk AS v%dk, m.sv AS v%dv", id, id);
  }
  spc_no_cols(b, first);
  spc_sb_appendall(b, " FROM (");
  int arms = 0;
  const spr_cons *k = c->env->cons;
  for (int i = 0; i < c->env->ncons && !c->k->rc;) {
    int j = i + 1;
    if (k[i].kind != SPR_CONS_GEN) {
      i = j;
      continue;
    }
    while (j < c->env->ncons && k[j].kind == SPR_CONS_GEN && !strcmp(k[j].a, k[i].a)) j++;
    int s = atoi(k[i].a), pos = 0;
    for (int m = i; m < j; m++) pos += !(k[m].inv >> 3 & 1);
    if (pos && s >= 0 && s < t->tr.nst && w->gen[s]) {
      spc_sb_appendall(b, arms++ ? " UNION SELECT * FROM (" : "SELECT * FROM (");
      for (int side = 0; side < 2; side++)
        for (int m = i, n = 0; m < j; m++) {
          if ((k[m].inv >> 3 & 1) != side) continue;
          spc_sb_appendall(b, side ? " EXCEPT " : n ? " UNION " : "");
          n++;
          member_sql(c, b, &k[m], t->g);
        }
      spc_sb_appendall(b, ")");
    }
    i = j;
  }
  if (!arms) spc_sb_appendall(b, "SELECT NULL AS sk, NULL AS sv, NULL AS gk, NULL AS gv WHERE 0");
  spc_sb_appendall(b, ") AS m WHERE 1");
  for (int i = 0; i < w->nroots && !c->k->rc; i++) {
    const sp_node *n = w->roots[i];
    if (is_qvar(n)) {
      int id = spc_var_id(c->k, n);
      if (id >= 0) corr2(c, b, id, "m.sk", "m.sv", 0);
      continue;
    }
    long long kk;
    if (const_k(c, n, &kk)) spc_sb_appendf(b, " AND m.sk = %lld AND m.sv = ?%d", kk, spc_param(c->k, n->s, n->sn));
  }
  return spc_rel_done(c->k, r, b);
}

static spc_rel *c_bgp_rest(spr *c, alg *x, const sp_node *g) {
  if (!x->nx) return spc_unit(c->k, g);
  return c->nnd ? c_bgp_typed(c, x, g) : c_bgp_raw(c, x, g);
}

static spc_rel *tw_build(twctx *t, int i, uint64_t *used, int *chosen, int nch, spc_rel *acc) {
  spr *c = t->c;
  if (c->k->rc) {
    spc_rel_free(acc);
    return 0;
  }
  if (i == t->nw) {
    alg y = *t->x;
    sp_node **arr = spc_malloc(sizeof *arr * (size_t)(t->x->nx + 1));
    if (!arr) {
      spc_oom(c->k);
      spc_rel_free(acc);
      return 0;
    }
    y.x = arr;
    y.nx = 0;
    for (int a = 0; a < t->x->nx; a++)
      if (!(used[a >> 6] >> (a & 63) & 1)) arr[y.nx++] = t->x->x[a];
    spc_rel *r = c_bgp_rest(c, &y, t->g);
    spc_free(arr);
    for (int j = 0; j < nch && r; j++) r = spc_join(c->k, r, tw_member(t, &t->w[chosen[j]]), 0, 0, 0);
    if (!r) {
      spc_rel_free(acc);
      return 0;
    }
    return acc ? spc_union(c->k, acc, r) : r;
  }
  acc = tw_build(t, i + 1, used, chosen, nch, acc);
  if (!acc || !tw_free_of(t, used, i)) return acc;
  uint64_t *u2 = spc_malloc(sizeof *u2 * (size_t)t->aw);
  if (!u2) {
    spc_oom(c->k);
    spc_rel_free(acc);
    return 0;
  }
  for (int j = 0; j < t->aw; j++) u2[j] = used[j] | t->w[i].qa[j];
  chosen[nch] = i;
  acc = tw_build(t, i + 1, u2, chosen, nch + 1, acc);
  spc_free(u2);
  return acc;
}

static spc_rel *c_bgp_tw(spr *c, alg *x, const sp_node *g) {
  static const char *const tops[] = {OWLNS "topObjectProperty", OWLNS "topDataProperty"};
  twctx t;
  memset(&t, 0, sizeof t);
  t.c = c;
  t.x = x;
  t.g = g;
  t.aw = (x->nx + 63) / 64;
  spc_rel *r = 0;
  t.bn = spc_malloc(sizeof *t.bn * (size_t)(2 * x->nx + 1));
  t.akind = spc_malloc(sizeof *t.akind * (size_t)(x->nx + 1));
  t.alab = spc_malloc(sizeof *t.alab * (size_t)(x->nx + 1));
  uint64_t *used = spc_malloc(sizeof *used * (size_t)t.aw);
  int *chosen = 0;
  if (!t.bn || !t.akind || !t.alab || !used) {
    spc_oom(c->k);
    goto done;
  }
  memset(used, 0, sizeof *used * (size_t)t.aw);
  for (int a = 0; a < x->nx; a++) {
    sp_node **k = x->x[a]->kids;
    int type = iri_is(k[1], RDFNS "type");
    t.akind[a] = type && k[2]->type == SP_N_IRI ? TW_TYPE : !type && k[1]->type == SP_N_IRI && (const_kind(c, k[1]) & Q_PROP) ? TW_PROP : TW_NEVER;
    int touch = k[0]->type == SP_N_BNODE || (!type && k[2]->type == SP_N_BNODE);
    if (touch && (is_qvar(k[1]) || (type && is_qvar(k[2])))) {
      spc_error(c->k, spc_mprintf("not implemented: owl2ql query: a blank node in an instance atom whose predicate or class is a variable "
                               "(PLAN \xC2\xA7" "9 phase 6)"));
      goto done;
    }
    for (size_t j = 0; j < 2 && touch; j++)
      if (iri_is(k[1], tops[j])) {
        spc_error(c->k, spc_mprintf("not implemented: owl2ql query: %s on a blank node (PLAN \xC2\xA7" "9 phase 6)",
                                 j ? "owl:topDataProperty" : "owl:topObjectProperty"));
        goto done;
      }
    const sp_node *l = k[type ? 2 : 1];
    t.alab[a] = -1;
    for (int b = 0; b < a && t.alab[a] < 0; b++)
      if (t.akind[b] == t.akind[a] && same_var(x->x[b]->kids[t.akind[b] == TW_TYPE ? 2 : 1], l)) t.alab[a] = t.alab[b];
    if (t.alab[a] < 0) t.alab[a] = t.nl++;
    for (int p = 0; p < 3; p += 2) {
      if (k[p]->type != SP_N_BNODE || (p == 2 && type) || tw_bn(&t, k[p]) >= 0) continue;
      if (t.nb == 64) {
        spc_error(c->k, spc_mprintf("limit: owl2ql query: tree-witness rewriting supports at most 64 blank nodes in a basic graph "
                                 "pattern (%s)", TW_LIM));
        goto done;
      }
      t.bn[t.nb++] = k[p];
    }
  }
  t.vmap = spc_malloc(sizeof *t.vmap * (size_t)(t.nb + 1));
  t.iv = spc_malloc(sizeof *t.iv * (size_t)(t.nb + 1));
  t.assign = spc_malloc(sizeof *t.assign * (size_t)(t.nb + 1));
  t.order = spc_malloc(sizeof *t.order * (size_t)(t.nb + 1));
  t.bp = spc_malloc(sizeof *t.bp * (size_t)(t.nb + 1));
  if (!t.vmap || !t.iv || !t.assign || !t.order || !t.bp) {
    spc_oom(c->k);
    goto done;
  }
  if (!tw_tree(&t) || !tw_witnesses(&t)) goto done;
  long n = tw_count(&t, 0, used);
  if (n > VKG_TW_LIMIT) {
    spc_error(c->k, spc_mprintf("limit: owl2ql query: tree-witness rewriting needs more than %d union branches (%s)", VKG_TW_LIMIT, TW_LIM));
    goto done;
  }
  if (!(chosen = spc_malloc(sizeof *chosen * (size_t)(t.nw + 1)))) {
    spc_oom(c->k);
    goto done;
  }
  r = tw_build(&t, 0, used, chosen, 0, 0);
done:
  for (int i = 0; i < t.nw; i++) {
    spc_free(t.w[i].qa);
    spc_free(t.w[i].roots);
    spc_free(t.w[i].gen);
  }
  spc_free(t.w);
  spc_free(t.bn);
  spc_free(t.akind);
  spc_free(t.alab);
  spc_free(t.vmap);
  spc_free(t.iv);
  spc_free(t.assign);
  spc_free(t.order);
  spc_free(t.bp);
  spc_free(t.pst);
  spc_free(t.ppar);
  spc_free(t.tr.data);
  spc_free(t.tr.valid);
  spc_free(t.tr.coff);
  spc_free(t.tr.ch);
  spc_free(t.tr.lab);
  spc_free(used);
  spc_free(chosen);
  if (c->k->rc) {
    spc_rel_free(r);
    return 0;
  }
  return r;
}

static int term_occ(alg *x, const sp_node *n) {
  int k = 0;
  for (int i = 0; i < x->nx; i++)
    for (int p = 0; p < 3; p++) k += same_var(x->x[i]->kids[p], n);
  return k;
}

static int sp_find(alg *x, const unsigned char *used, const sp_node *s, const char *p, const char *p2, int *out) {
  int n = 0;
  for (int i = 0; i < x->nx; i++) {
    sp_node **t = x->x[i]->kids;
    if (used[i] || !same_var(t[0], s) || !(iri_is(t[1], p) || (p2 && iri_is(t[1], p2)))) continue;
    *out = i;
    n++;
  }
  return n;
}

static int all_different(spr *c, alg *y, sp_node ***arr) {
  int nx = y->nx, nadd = 0, capadd = 0;
  unsigned char *used = spc_malloc((size_t)nx + 1), *mark = spc_malloc((size_t)nx + 1);
  sp_node **mem = spc_malloc(sizeof *mem * (size_t)(nx + 1)), **add = 0;
  if (!used || !mark || !mem) {
    spc_oom(c->k);
    goto done;
  }
  memset(used, 0, (size_t)nx);
  sp_node *df = 0;
  for (int i = 0; i < nx && !c->k->rc; i++) {
    sp_node **t = y->x[i]->kids;
    if (used[i] || t[0]->type != SP_N_BNODE || !iri_is(t[1], RDFNS "type") || !iri_is(t[2], OWLNS "AllDifferent")) continue;
    memcpy(mark, used, (size_t)nx);
    mark[i] = 1;
    int j = -1, nm = 0, ok = term_occ(y, t[0]) == 2 && sp_find(y, mark, t[0], OWLNS "distinctMembers", OWLNS "members", &j) == 1;
    const sp_node *l = ok ? y->x[j]->kids[2] : 0;
    if (ok) mark[j] = 1;
    while (ok && !iri_is(l, RDFNS "nil")) {
      int f = -1, r = -1, ty = -1, nt = 0;
      ok = l->type == SP_N_BNODE && nm < nx && sp_find(y, mark, l, RDFNS "first", 0, &f) == 1 && sp_find(y, mark, l, RDFNS "rest", 0, &r) == 1;
      if (!ok) break;
      for (int q = 0; q < nx; q++) {
        sp_node **u = y->x[q]->kids;
        if (!mark[q] && same_var(u[0], l) && iri_is(u[1], RDFNS "type") && iri_is(u[2], RDFNS "List")) ty = q, nt++;
      }
      ok = nt <= 1 && term_occ(y, l) == 3 + nt;
      if (!ok) break;
      mark[f] = mark[r] = 1;
      if (nt) mark[ty] = 1;
      mem[nm++] = y->x[f]->kids[2];
      l = y->x[r]->kids[2];
    }
    if (!ok || nm < 2) continue;
    if (!df && !(df = spc_tmp_node(c->k, SP_N_IRI, 0, OWLNS "differentFrom"))) break;
    for (int a = 0; a < nm && !c->k->rc; a++)
      for (int b = a + 1; b < nm && !c->k->rc; b++) {
        sp_node *tr = triple3(c, mem[a], df, mem[b]);
        if (!tr || !tw_grow(&add, &capadd, nadd + 1, sizeof *add)) {
          spc_oom(c->k);
          break;
        }
        add[nadd++] = tr;
      }
    memcpy(used, mark, (size_t)nx);
  }
  if (c->k->rc || !nadd) goto done;
  sp_node **na = spc_malloc(sizeof *na * (size_t)(nx + nadd));
  if (!na) {
    spc_oom(c->k);
    goto done;
  }
  int n = 0;
  for (int i = 0; i < nx; i++)
    if (!used[i]) na[n++] = y->x[i];
  memcpy(na + n, add, sizeof *add * (size_t)nadd);
  y->x = *arr = na;
  y->nx = n + nadd;
done:
  spc_free(used);
  spc_free(mark);
  spc_free(mem);
  spc_free(add);
  return !c->k->rc;
}

#define BX_DEPTH 64

enum { BX_CE, BX_DR, BX_OPE, BX_DPE, BX_IND, BX_LIT, BX_FACET };
enum { BT_CLASS = 1, BT_RESTR = 2, BT_DTYPE = 4, BT_DRANGE = 8, BT_RCLASS = 16, BT_LIST = 32 };

typedef struct {
  spr *c;
  alg *y;
  unsigned char *mark;
  int depth;
} bxs;

static unsigned bx_types(bxs *b, const sp_node *n, int take) {
  static const char *const ty[] = {OWLNS "Class", OWLNS "Restriction", RDFSNS "Datatype", OWLNS "DataRange", RDFSNS "Class", RDFNS "List"};
  unsigned m = 0;
  for (int i = 0; i < b->y->nx; i++) {
    sp_node **t = b->y->x[i]->kids;
    if (b->mark[i] || !same_var(t[0], n) || !iri_is(t[1], RDFNS "type")) continue;
    for (int j = 0; j < 6; j++)
      if (iri_is(t[2], ty[j])) {
        m |= 1u << j;
        if (take) b->mark[i] = 1;
      }
  }
  return m;
}

static int bx_pick(bxs *b, const sp_node *n, const char *const *ps, int np, int *w) {
  int at = -1;
  for (int j = 0; j < np; j++) {
    int i, k = sp_find(b->y, b->mark, n, ps[j], 0, &i);
    if (k > 1 || (k && at >= 0)) return -1;
    if (k) at = i, *w = j;
  }
  if (at >= 0) b->mark[at] = 1;
  return at;
}

static const sp_node *bx_obj(bxs *b, int i) { return b->y->x[i]->kids[2]; }

static int bx_nnint(bxs *b, const sp_node *n) {
  long long k;
  if (n->type != SP_N_LIT || !const_k(b->c, n, &k)) return 0;
  spr_term t = {k, 0, 0, n->s, n->sn};
  if (k & SPR_K_HASHED) t.t = H(b->c)->type_name(H(b->c)->conn, k, &t.tn);
  int r = H(b->c)->owl_member(&t, H(b->c)->owl_dt_find(XSD "nonNegativeInteger", (int)strlen(XSD "nonNegativeInteger")));
  if (r < 0) spc_oom(b->c->k);
  return r == 1;
}

static int bx_true(const sp_node *n) {
  return n->type == SP_N_LIT && !n->lang && n->dt && !strcmp(n->dt, XSD "boolean") && n->sn == 4 && !memcmp(n->s, "true", 4);
}

static int bx_facet(bxs *b, const sp_node *z) {
  int at = -1;
  for (int i = 0; i < b->y->nx && z->type == SP_N_BNODE; i++) {
    if (b->mark[i] || !same_var(b->y->x[i]->kids[0], z)) continue;
    if (at >= 0) return 0;
    at = i;
  }
  if (at < 0 || b->y->x[at]->kids[1]->type != SP_N_IRI || b->y->x[at]->kids[2]->type != SP_N_LIT) return 0;
  b->mark[at] = 1;
  return 1;
}

static int bx_node(bxs *b, const sp_node *n, int kind);

static int bx_list(bxs *b, const sp_node *l, int kind, int *len) {
  static const char *const first[] = {RDFNS "first"}, *const rest[] = {RDFNS "rest"};
  int w;
  for (*len = 0; !iri_is(l, RDFNS "nil"); ++*len) {
    if (l->type != SP_N_BNODE) return 0;
    int f = bx_pick(b, l, first, 1, &w), r = f < 0 ? -1 : bx_pick(b, l, rest, 1, &w);
    if (r < 0 || (bx_types(b, l, 1) & ~BT_LIST) || !bx_node(b, bx_obj(b, f), kind)) return 0;
    l = bx_obj(b, r);
  }
  return 1;
}

static int bx_restr(bxs *b, const sp_node *n) {
  static const char *const vp[] = {OWLNS "someValuesFrom", OWLNS "allValuesFrom", OWLNS "hasValue", OWLNS "hasSelf",
                                   OWLNS "minQualifiedCardinality", OWLNS "maxQualifiedCardinality", OWLNS "qualifiedCardinality",
                                   OWLNS "minCardinality", OWLNS "maxCardinality", OWLNS "cardinality"};
  static const char *const on[] = {OWLNS "onProperty", OWLNS "onProperties"}, *const qual[] = {OWLNS "onClass", OWLNS "onDataRange"};
  int w = 0, wp = 0, wq = -1, len, v = bx_pick(b, n, vp, 10, &w), p = v < 0 ? -1 : bx_pick(b, n, on, 2, &wp);
  if (p < 0) return 0;
  const sp_node *z = bx_obj(b, v), *y = bx_obj(b, p);
  int q = w >= 4 && w <= 6 ? bx_pick(b, n, qual, 2, &wq) : -1;
  if (wp) return w < 2 && bx_list(b, y, BX_DPE, &len) && len >= 1 && bx_node(b, z, BX_DR);
  int obj = bx_node(b, y, BX_OPE) ? 1 : bx_node(b, y, BX_DPE) ? 0 : -1;
  if (obj < 0) return 0;
  switch (w) {
  case 0:
  case 1: return bx_node(b, z, obj ? BX_CE : BX_DR);
  case 2: return bx_node(b, z, obj ? BX_IND : BX_LIT);
  case 3: return obj && bx_true(z);
  case 4:
  case 5:
  case 6: return q >= 0 && wq == !obj && bx_nnint(b, z) && bx_node(b, bx_obj(b, q), obj ? BX_CE : BX_DR);
  default: return bx_nnint(b, z);
  }
}

static int bx_ce(bxs *b, const sp_node *n) {
  static const char *const ops[] = {OWLNS "intersectionOf", OWLNS "unionOf", OWLNS "complementOf", OWLNS "oneOf"};
  unsigned m = bx_types(b, n, 1);
  if (m & BT_RESTR) return !(m & ~(BT_RESTR | BT_CLASS | BT_RCLASS)) && bx_restr(b, n);
  int w = 0, len, i = (m & BT_CLASS) && !(m & ~(BT_CLASS | BT_RCLASS)) ? bx_pick(b, n, ops, 4, &w) : -1;
  if (i < 0) return 0;
  if (w == 2) return bx_node(b, bx_obj(b, i), BX_CE);
  return bx_list(b, bx_obj(b, i), w == 3 ? BX_IND : BX_CE, &len);
}

static int bx_dr(bxs *b, const sp_node *n) {
  static const char *const ops[] = {OWLNS "intersectionOf", OWLNS "unionOf", OWLNS "datatypeComplementOf", OWLNS "oneOf", OWLNS "onDatatype"};
  static const char *const wr[] = {OWLNS "withRestrictions"};
  unsigned m = bx_types(b, n, 1);
  int w = 0, len, i;
  if (m & BT_DRANGE) {
    i = !(m & ~(BT_DRANGE | BT_RCLASS)) ? bx_pick(b, n, ops + 3, 1, &w) : -1;
    return i >= 0 && bx_list(b, bx_obj(b, i), BX_LIT, &len);
  }
  i = (m & BT_DTYPE) && !(m & ~(BT_DTYPE | BT_RCLASS)) ? bx_pick(b, n, ops, 5, &w) : -1;
  if (i < 0) return 0;
  const sp_node *o = bx_obj(b, i);
  if (w < 2) return bx_list(b, o, BX_DR, &len) && len >= 2;
  if (w == 2) return bx_node(b, o, BX_DR);
  if (w == 3) return bx_list(b, o, BX_LIT, &len) && len >= 1;
  int j = bx_pick(b, n, wr, 1, &w);
  return j >= 0 && o->type == SP_N_IRI && bx_node(b, o, BX_DR) && bx_list(b, bx_obj(b, j), BX_FACET, &len) && len >= 1;
}

static int bx_ope(bxs *b, const sp_node *n) {
  static const char *const inv[] = {OWLNS "inverseOf"};
  int w, i = bx_types(b, n, 0) ? -1 : bx_pick(b, n, inv, 1, &w);
  return i >= 0 && bx_obj(b, i)->type == SP_N_IRI && bx_node(b, bx_obj(b, i), BX_OPE);
}

static int bx_node(bxs *b, const sp_node *n, int kind) {
  if (kind == BX_IND) return n->type == SP_N_IRI;
  if (kind == BX_LIT) return n->type == SP_N_LIT;
  if (kind == BX_FACET) return bx_facet(b, n);
  if (n->type == SP_N_IRI) {
    unsigned k = const_kind(b->c, n);
    if (kind == BX_CE) return (k & Q_CLASS) || iri_is(n, OWLNS "Thing") || iri_is(n, OWLNS "Nothing");
    if (kind == BX_DR) return (k & Q_DTYPE) || H(b->c)->owl_dt_find(n->s, n->sn) >= 0;
    if (kind == BX_OPE) return (k & Q_OBJP) || iri_is(n, OWLNS "topObjectProperty") || iri_is(n, OWLNS "bottomObjectProperty");
    return (k & Q_DATAP) || iri_is(n, OWLNS "topDataProperty") || iri_is(n, OWLNS "bottomDataProperty");
  }
  if (n->type != SP_N_BNODE || kind == BX_DPE || b->depth >= BX_DEPTH || b->c->k->rc) return 0;
  b->depth++;
  int r = kind == BX_CE ? bx_ce(b, n) : kind == BX_DR ? bx_dr(b, n) : bx_ope(b, n);
  b->depth--;
  return r;
}

static int expr_drop(spr *c, alg *y, sp_node ***arr) {
  int nx = y->nx, n = 0;
  unsigned char *mark = spc_malloc((size_t)nx + 1), *snap = spc_malloc((size_t)nx + 1);
  if (!mark || !snap) {
    spc_free(mark);
    spc_free(snap);
    return spc_oom(c->k);
  }
  memset(mark, 0, (size_t)nx);
  bxs b = {c, y, mark, 0};
  for (int i = 0; i < nx && !c->k->rc; i++) {
    const sp_node *s = y->x[i]->kids[0];
    if (mark[i] || s->type != SP_N_BNODE) continue;
    int root = 1;
    for (int j = 0; j < nx && root; j++) root = !same_var(y->x[j]->kids[2], s);
    unsigned m = bx_types(&b, s, 0);
    int kind = m & (BT_CLASS | BT_RESTR) ? BX_CE : m & (BT_DTYPE | BT_DRANGE) ? BX_DR : m ? -1 : BX_OPE;
    if (!root || kind < 0) continue;
    memcpy(snap, mark, (size_t)nx);
    int ok = bx_node(&b, s, kind);
    for (int j = 0; j < nx && ok; j++)
      for (int p = 0; p < 3 && ok; p += 2) {
        const sp_node *u = y->x[j]->kids[p];
        if (mark[j] == snap[j] || u->type != SP_N_BNODE) continue;
        int in = 0;
        for (int q = 0; q < nx; q++) in += mark[q] != snap[q] && (same_var(y->x[q]->kids[0], u) + same_var(y->x[q]->kids[2], u));
        ok = in == term_occ(y, u);
      }
    if (!ok) memcpy(mark, snap, (size_t)nx);
  }
  for (int i = 0; i < nx; i++) n += !mark[i];
  sp_node **na = !c->k->rc && n < nx ? spc_malloc(sizeof *na * (size_t)(n + 1)) : 0;
  if (!c->k->rc && n < nx && !na) spc_oom(c->k);
  if (na) {
    for (int i = 0, k = 0; i < nx; i++)
      if (!mark[i]) na[k++] = y->x[i];
    y->x = *arr = na;
    y->nx = n;
  }
  spc_free(mark);
  spc_free(snap);
  return !c->k->rc;
}

static spc_rel *c_bgp_owl(spr *c, alg *x, const sp_node *g) {
  int r = owl_bgp(c, x);
  if (!r) return 0;
  if (r == 2) return c_bgp_tw(c, x, g);
  if (c->nnd) return c_bgp_typed(c, x, g);
  return c_bgp_raw(c, x, g);
}

static spc_rel *c_bgp(spr *c, alg *x, const sp_node *g) {
  if (!x->nx) return spc_unit(c->k, g);
  if (!c->env->owl2ql) return c_bgp_raw(c, x, g);
  alg y = *x;
  sp_node **arr = 0, **kept = 0;
  spc_rel *r = all_different(c, &y, &arr) && expr_drop(c, &y, &kept) ? y.nx ? c_bgp_owl(c, &y, g) : spc_unit(c->k, g) : 0;
  spc_free(arr);
  spc_free(kept);
  return r;
}

#define VKG_MEETS 20000

static int tm_kind(const spr_tm *t) {
  if (t->kind == SPR_TM_NONE) return 0;
  if (t->kind == SPR_TM_CONST) return t->k == SPD_K_IRI ? SPR_TT_IRI : t->k == SPD_K_BNODE ? SPR_TT_BNODE : SPR_TT_LITERAL;
  return t->type;
}

static int col_intish(spr *c, const char *src, const char *expr) {
  for (int i = 0; i < c->nish; i++)
    if (c->ishs[i] == src && !strcmp(c->ishe[i], expr)) return c->ishv[i];
  int v = 0;
  char *q = H(c)->db && H(c)->decl_int ? spc_mprintf("SELECT %s FROM %s", expr, src) : 0;
  if (q) v = H(c)->decl_int(H(c)->db, q) == 1;
  spc_free(q);
  const char **ns = spc_realloc(c->ishs, sizeof *ns * (size_t)(c->nish + 1));
  if (ns) c->ishs = ns;
  char **ne = ns ? spc_realloc(c->ishe, sizeof *ne * (size_t)(c->nish + 1)) : 0;
  if (ne) c->ishe = ne;
  unsigned char *nv = ne ? spc_realloc(c->ishv, (size_t)(c->nish + 1)) : 0;
  if (nv) c->ishv = nv;
  char *e = nv ? spc_mprintf("%s", expr) : 0;
  if (e) {
    c->ishs[c->nish] = src;
    c->ishe[c->nish] = e;
    c->ishv[c->nish++] = (unsigned char)v;
  }
  return v;
}

static tpat *pat_of(spr *c, int ai, int pos) {
  if (!c->tp) {
    c->tp = spc_malloc(sizeof *c->tp * (size_t)c->env->na * 3);
    if (!c->tp) return 0;
    memset(c->tp, 0, sizeof *c->tp * (size_t)c->env->na * 3);
  }
  tpat *p = &c->tp[ai * 3 + pos];
  if (p->kind) return p;
  const spr_assert *as = &c->env->a[ai];
  const spr_tm *t = &as->t[pos];
  int kind = tm_kind(t);
  if (kind != SPR_TT_IRI || !t->v) {
    p->kind = kind ? kind : 4;
    return p;
  }
  size_t len = strlen(t->v);
  p->v = spc_malloc(sizeof *p->v * (len * 2 + 2));
  p->expr = spc_malloc(sizeof *p->expr * (len + 1));
  p->ish = spc_malloc(len + 1);
  char *buf = spc_malloc(len + 1);
  int ok = p->v && p->expr && p->ish && buf;
  p->fixed = t->kind == SPR_TM_CONST;
  p->ai = ai;
  for (const char *s = t->v; ok && *s;) {
    if (t->kind == SPR_TM_CONST || (t->kind == SPR_TM_TEMPLATE && *s != '{')) {
      if (t->kind == SPR_TM_TEMPLATE && *s == '\\' && s[1]) s++;
      p->v[p->n++] = (unsigned char)*s++;
      continue;
    }
    int bn = 0;
    if (t->kind == SPR_TM_COLUMN) {
      memcpy(buf, s, len);
      bn = (int)len;
      s += len;
    } else {
      for (s++; *s && *s != '}'; s++) {
        if (*s == '\\' && s[1]) s++;
        buf[bn++] = *s;
      }
      if (*s) s++;
    }
    buf[bn] = 0;
    if (!(p->expr[p->ns] = spc_mprintf("%s", buf))) {
      ok = 0;
      break;
    }
    p->ish[p->ns] = 0;
    p->v[p->n++] = -(2 * p->ns + 1);
    p->v[p->n++] = -(2 * p->ns + 2);
    p->ns++;
  }
  spc_free(buf);
  p->kind = ok ? SPR_TT_IRI : 4;
  return p;
}

static int pat_ish(spr *c, tpat *p) {
  if (!p->ishok) {
    for (int k = 0; k < p->ns; k++) p->ish[k] = (unsigned char)col_intish(c, c->env->a[p->ai].src, p->expr[k]);
    p->ishok = 1;
  }
  int any = 0;
  for (int k = 0; k < p->ns; k++) any |= p->ish[k];
  return any;
}

static int pat_at(const tpat *p, const char *base, int bl, int k, int useint, int *star) {
  *star = 0;
  if (k < bl) return (unsigned char)base[k];
  int v = p->v[k - bl];
  if (v >= 0) return v;
  int s = (-v - 1) / 2, in = useint && p->ish[s];
  *star = (-v - 1) % 2 || !in;
  return in ? 256 : 257;
}

static int cls_meet(int x, int y) {
  if (x == 257 || y == 257 || (x == 256 && y == 256)) return 1;
  if (x == 256) return y == '-' || (y >= '0' && y <= '9');
  if (y == 256) return x == '-' || (x >= '0' && x <= '9');
  return x == y;
}

static int pat_meet(spr *c, const tpat *A, int ab, const tpat *B, int bb, int useint) {
  const char *base = c->env->base ? c->env->base : "";
  int bl = (int)strlen(base), la = ab ? bl : 0, lb = bb ? bl : 0, na = A->n + la, nb = B->n + lb;
  long long w = nb + 1, cells = (long long)(na + 1) * w;
  if (cells > (1 << 22)) return 1;
  unsigned char *seen = spc_malloc((size_t)(cells + 7) / 8);
  int *st = spc_malloc(sizeof *st * (size_t)cells);
  if (!seen || !st) {
    spc_free(seen);
    spc_free(st);
    return 1;
  }
  memset(seen, 0, (size_t)(cells + 7) / 8);
  int top = 0, hit = 0;
  seen[0] = 1;
  st[top++] = 0;
  while (top && !hit) {
    int cur = st[--top], i = (int)(cur / w), j = (int)(cur % w), as = 0, bs = 0;
    if (i == na && j == nb) {
      hit = 1;
      break;
    }
    int ac = i < na ? pat_at(A, base, la, i, useint, &as) : -1, bc = j < nb ? pat_at(B, base, lb, j, useint, &bs) : -1;
    int nx[3][2] = {{i + 1, j}, {i, j + 1}, {as ? i : i + 1, bs ? j : j + 1}}, on[3] = {i < na && as, j < nb && bs, i < na && j < nb && cls_meet(ac, bc)};
    for (int k = 0; k < 3; k++) {
      if (!on[k]) continue;
      int idx = (int)(nx[k][0] * w + nx[k][1]);
      if (seen[idx >> 3] & (1 << (idx & 7))) continue;
      seen[idx >> 3] |= (unsigned char)(1 << (idx & 7));
      st[top++] = idx;
    }
  }
  spc_free(seen);
  spc_free(st);
  return hit;
}

static int const_meet(spr *c, int ai, int pos, const sp_node *n) {
  tpat *A = pat_of(c, ai, pos);
  if (!A || A->kind != SPR_TT_IRI) return 1;
  tpat k = {SPR_TT_IRI, 1, n->sn, 0, 0, 1, spc_malloc(sizeof(int) * (size_t)n->sn + 1), 0, 0};
  if (!k.v) return 1;
  for (int i = 0; i < n->sn; i++) k.v[i] = (unsigned char)n->s[i];
  int hasbase = c->env->base && *c->env->base, hit = 0;
  for (int x = 0; x <= hasbase && !hit; x++) hit = pat_meet(c, A, x, &k, 0, 0);
  spc_free(k.v);
  return hit;
}

static int tm_meet(spr *c, int ai, int pa, int bi, int pb) {
  tpat *A = pat_of(c, ai, pa), *B = A ? pat_of(c, bi, pb) : 0;
  if (!A || !B || A->kind == 4 || B->kind == 4) return 1;
  if (A->kind != B->kind) return 0;
  if (A->kind != SPR_TT_IRI) return 1;
  int hasbase = c->env->base && *c->env->base;
  for (int useint = 0; useint < 2; useint++) {
    if (useint && !(pat_ish(c, A) | pat_ish(c, B))) break;
    int hit = 0;
    for (int x = 0; x <= (hasbase && !A->fixed) && !hit; x++)
      for (int y = 0; y <= (hasbase && !B->fixed) && !hit; y++) {
        if (++c->meets > VKG_MEETS) return 1;
        hit = pat_meet(c, A, x, B, y, useint);
      }
    if (!hit) return useint ? 2 : 0;
  }
  return 1;
}

static void int_guard(spr *c, spc_sb *g, int ai, int pos) {
  tpat *p = pat_of(c, ai, pos);
  if (p && p->kind == SPR_TT_IRI) pat_ish(c, p);
  for (int k = 0; p && p->kind == SPR_TT_IRI && k < p->ns; k++) {
    if (!p->ish[k]) continue;
    char *e = spc_mprintf(" OR EXISTS (SELECT 1 FROM %s AND typeof(%s) NOT IN ('integer', 'null'))", c->env->a[ai].src, p->expr[k]);
    if (!e) {
      spc_oom(c->k);
      return;
    }
    if (!strstr(spc_sb_value(g) ? spc_sb_value(g) : "", e)) spc_sb_appendall(g, e);
    spc_free(e);
  }
}

static int open_atom(spr *c, const atom *a) {
  if (a->gnames) return 1;
  const sp_node *p = a->t[1];
  return c->env->owl2ql && p && p->type == SP_N_IRI &&
         (iri_is(p, OWL_NS "differentFrom") || iri_is(p, OWL_NS "topObjectProperty") || iri_is(p, OWL_NS "topDataProperty"));
}

static char *inline_params(spr *c, const char *s, int from);

static int kg_eval(spr *c, const char *expr) {
  if (!H(c)->db) return -1;
  c->datadep = 1;
  char *iq = inline_params(c, expr, 0);
  char *q = iq ? spc_mprintf("SELECT %s", iq) : 0;
  spc_free(iq);
  if (!q) {
    spc_oom(c->k);
    return -1;
  }
  spr_rows r;
  int v = -1;
  if (db_rows(c, q, 1, &r) && r.n >= 1 && r.type[0] == SPR_INT) v = atoll(r.cell[0]) != 0;
  spr_rows_free(&r);
  spc_free(q);
  return v;
}

static void kgrows_free(kgrows *r) {
  for (int i = 0; i < r->n; i++) {
    spc_free(r->sv[i]);
    spc_free(r->pv[i]);
  }
  spc_free(r->sk);
  spc_free(r->pk);
  spc_free(r->sv);
  spc_free(r->pv);
  memset(r, 0, sizeof *r);
}

#define VKG_KGROWS 2000

static int kgrows_query(spr *c, char *q, kgrows *r) {
  memset(r, 0, sizeof *r);
  if (!H(c)->db) {
    spc_free(q);
    return 0;
  }
  c->datadep = 1;
  spr_rows rs;
  int ok = q && db_rows(c, q, VKG_KGROWS + 1, &rs) && rs.ncols >= 4;
  spc_free(q);
  if (ok && rs.n > VKG_KGROWS) ok = 0;
  if (ok) {
    r->sk = spc_malloc(sizeof *r->sk * (VKG_KGROWS + 1));
    r->pk = spc_malloc(sizeof *r->pk * (VKG_KGROWS + 1));
    r->sv = spc_malloc(sizeof *r->sv * (VKG_KGROWS + 1));
    r->pv = spc_malloc(sizeof *r->pv * (VKG_KGROWS + 1));
    ok = r->sk && r->pk && r->sv && r->pv;
  }
  for (int i = 0; ok && i < rs.n; i++) {
    char **row = rs.cell + (size_t)i * (size_t)rs.ncols;
    r->sk[r->n] = row[0] ? atoi(row[0]) : 0;
    r->pk[r->n] = row[2] ? atoi(row[2]) : 0;
    r->sv[r->n] = spc_mprintf("%s", row[1] ? row[1] : "");
    r->pv[r->n] = spc_mprintf("%s", row[3] ? row[3] : "");
    if (!r->sv[r->n] || !r->pv[r->n]) ok = 0;
    r->n++;
  }
  spr_rows_free(&rs);
  if (!ok) kgrows_free(r);
  r->ok = ok;
  return ok;
}

static int kgrows_load(spr *c, const char *conds, kgrows *r) {
  char *ic = inline_params(c, conds, 0);
  char *q = ic ? spc_mprintf("SELECT DISTINCT sk, sv, pk, pv FROM %s WHERE %s LIMIT %d", c->env->triples, ic, VKG_KGROWS + 1) : 0;
  spc_free(ic);
  return kgrows_query(c, q, r);
}

static const kgrows *arm_rows(spr *c, int y) {
  const spr_assert *as = &c->env->a[y];
  if (as->t[0].kind != SPR_TM_COLUMN || !H(c)->db) return 0;
  if (!c->ar) {
    c->ar = spc_malloc(sizeof *c->ar * (size_t)c->env->na);
    c->arl = spc_malloc((size_t)c->env->na);
    if (!c->ar || !c->arl) {
      spc_free(c->ar);
      spc_free(c->arl);
      c->ar = 0, c->arl = 0;
      spc_oom(c->k);
      return 0;
    }
    memset(c->ar, 0, sizeof *c->ar * (size_t)c->env->na);
    memset(c->arl, 0, (size_t)c->env->na);
  }
  if (!c->arl[y]) {
    c->arl[y] = 1;
    spc_sb *b = spc_sb_new();
    spc_sb_appendall(b, "SELECT DISTINCT sk, sv, pk, pv FROM (SELECT ");
    tm_sql(b, &as->t[0], c->env->base, 0, gen_sfx(c));
    spc_sb_appendall(b, ", ");
    tm_sql(b, &as->t[1], c->env->base, 1, gen_sfx(c));
    spc_sb_appendf(b, " FROM %s) WHERE sv IS NOT NULL AND pv IS NOT NULL LIMIT %d", as->src, VKG_KGROWS + 1);
    kgrows_query(c, spc_fin(c->k, b), &c->ar[y]);
  }
  return c->ar[y].ok ? &c->ar[y] : 0;
}

static int rows_rows_apart(const kgrows *x, const kgrows *y) {
  if (!x->ok || !y->ok) return 0;
  for (int i = 0; i < x->n; i++)
    for (int j = 0; j < y->n; j++)
      if (x->sk[i] == y->sk[j] && x->pk[i] == y->pk[j] && !strcmp(x->sv[i], y->sv[j]) && !strcmp(x->pv[i], y->pv[j])) return 0;
  return 1;
}

static int pat_is(const tpat *A, const char *s) {
  size_t n = strlen(s);
  if ((size_t)A->n != n) return 0;
  for (int i = 0; i < A->n; i++)
    if (A->v[i] != (unsigned char)s[i]) return 0;
  return 1;
}

static int pat_prefix_off(const tpat *A, const char *s) {
  int k = 0;
  while (k < A->n && A->v[k] >= 0) k++;
  int abs = 0;
  for (int i = 0; i + 2 < k && !abs; i++) abs = A->v[i] == ':' && A->v[i + 1] == '/' && A->v[i + 2] == '/';
  if (!abs && !A->fixed) return 0;
  for (int i = 0; i < k; i++)
    if (!s[i] || A->v[i] != (unsigned char)s[i]) return 1;
  return 0;
}

static int rows_arm_apart(spr *c, const kgrows *r, int y) {
  if (!r->ok) return 0;
  tpat *S = pat_of(c, y, 0), *P = S ? pat_of(c, y, 1) : 0;
  if (!S || !P) return 0;
  for (int i = 0; i < r->n; i++) {
    int apart = 0;
    if (P->kind == SPR_TT_IRI && P->fixed) apart = r->pk[i] != SPD_K_IRI || !pat_is(P, r->pv[i]);
    if (!apart && S->kind == SPR_TT_BNODE) apart = r->sk[i] != SPD_K_BNODE;
    if (!apart && S->kind == SPR_TT_IRI) {
      if (r->sk[i] != SPD_K_IRI || pat_prefix_off(S, r->sv[i])) apart = 1;
      else {
        sp_node n = {.type = SP_N_IRI, .s = r->sv[i], .sn = (int)strlen(r->sv[i])};
        apart = !const_meet(c, y, 0, &n);
      }
    }
    if (!apart) return 0;
  }
  return 1;
}

static int arms_apart(spr *c, int x, int y) {
  if (x < 0 || y < 0 || x == y) return 0;
  tpat *A[3], *B[3];
  for (int p = 0; p < 3; p++) {
    A[p] = pat_of(c, x, p);
    B[p] = A[p] ? pat_of(c, y, p) : 0;
    if (!A[p] || !B[p] || A[p]->kind == 4 || B[p]->kind == 4) {
      A[p] = B[p] = 0;
      continue;
    }
    if (A[p]->kind != B[p]->kind) return 1;
    if (A[p]->kind != SPR_TT_IRI) {
      A[p] = B[p] = 0;
      continue;
    }
    if (A[p]->fixed && B[p]->fixed) {
      if (A[p]->n != B[p]->n || memcmp(A[p]->v, B[p]->v, sizeof *A[p]->v * (size_t)A[p]->n)) return 1;
      A[p] = B[p] = 0;
    }
  }
  for (int p = 0; p < 3; p++)
    if (A[p] && !tm_meet(c, x, p, y, p)) return 1;
  return 0;
}

static int kg_apart(spr *c, const kgrows *r, int y) {
  const kgrows *ry = arm_rows(c, y);
  return ry ? rows_rows_apart(r, ry) : rows_arm_apart(c, r, y);
}

static int pair_apart(spr *c, int x, int y) {
  if (arms_apart(c, x, y)) return 1;
  if (x < 0 || y < 0 || x == y) return 0;
  const kgrows *rx = arm_rows(c, x), *ry = arm_rows(c, y);
  if (rx && ry) return rows_rows_apart(rx, ry);
  if (rx) return rows_arm_apart(c, rx, y);
  if (ry) return rows_arm_apart(c, ry, x);
  return 0;
}

static int uf_find(int *u, int i) {
  while (u[i] != i) i = u[i] = u[u[i]];
  return i;
}

static void uf_join(int *u, int a, int b) {
  a = uf_find(u, a), b = uf_find(u, b);
  if (a != b) u[a > b ? a : b] = a < b ? a : b;
}

static int *atom_groups(spr *c, const char *conds, const int *keep, int nk) {
  kgrows kr;
  if (!kgrows_load(c, conds, &kr)) return 0;
  int *u = spc_malloc(sizeof *u * (size_t)(nk + 1));
  if (!u) {
    kgrows_free(&kr);
    spc_oom(c->k);
    return 0;
  }
  for (int i = 0; i <= nk; i++) u[i] = i;
  for (int i = 0; kr.n && i < nk && !c->k->rc; i++)
    if (!kg_apart(c, &kr, keep[i])) uf_join(u, nk, i);
  kgrows_free(&kr);
  for (int i = 0; i < nk && !c->k->rc; i++)
    for (int j = 0; j < i; j++)
      if (uf_find(u, i) != uf_find(u, j) && !pair_apart(c, keep[i], keep[j])) uf_join(u, i, j);
  int *cnt = spc_malloc(sizeof *cnt * (size_t)(nk + 1)), big = 0;
  if (cnt) memset(cnt, 0, sizeof *cnt * (size_t)(nk + 1));
  for (int i = 0; cnt && i <= nk; i++) big |= ++cnt[uf_find(u, i)] >= VKG_COMPOUND;
  spc_free(cnt);
  if (!cnt || big || c->k->rc) {
    spc_free(u);
    return 0;
  }
  for (int i = 0; i <= nk; i++) u[i] = uf_find(u, i);
  return u;
}

static void arm_guards(spr *c, atom *at, int n) {
  int na = c->env->na;
  if (n < 2 || !na || c->k->rc) return;
  unsigned char *cand = spc_malloc((size_t)n * (size_t)na), *op = spc_malloc((size_t)n);
  char **kg = spc_malloc(sizeof *kg * (size_t)n);
  int *cy = spc_malloc(sizeof *cy * (size_t)na);
  if (kg) memset(kg, 0, sizeof *kg * (size_t)n);
  if (!cand || !op || !kg || !cy) {
    spc_oom(c->k);
    goto done;
  }
  for (int i = 0; i < n; i++) {
    op[i] = (unsigned char)open_atom(c, &at[i]);
    for (int x = 0; x < na; x++) {
      int s = arm_skip(c, &at[i], &c->env->a[x]);
      if (s < 0) goto done;
      cand[i * na + x] = !s;
    }
  }
  for (int i = 0; i < n && !c->k->rc; i++) {
    if (op[i]) continue;
    for (int x = 0; x < na && !c->k->rc; x++) {
      if (!cand[i * na + x]) continue;
      int dead = 0;
      for (int p = 0; p < 3 && !dead && !c->k->rc; p++) {
        const sp_node *v = at[i].t[p];
        if (!is_qvar(v)) continue;
        for (int j = 0; j < n && !dead && !c->k->rc; j++) {
          if (j == i || op[j]) continue;
          for (int q = 0; q < 3 && !dead && !c->k->rc; q++) {
            if (!is_qvar(at[j].t[q]) || !same_var(v, at[j].t[q])) continue;
            int live = 0, ncy = 0;
            for (int y = 0; y < na && !live; y++) {
              if (!cand[j * na + y]) continue;
              int r = tm_meet(c, x, p, y, q);
              if (r == 1) live = 1;
              else if (r == 2) cy[ncy++] = y;
            }
            if (live) continue;
            if (!kg[j]) {
              spc_sb *w = spc_sb_new();
              if (!atom_conds(c, w, &at[j], 1)) {
                spc_free(spc_fin(c->k, w));
                goto done;
              }
              if (!(kg[j] = spc_fin(c->k, w))) {
                spc_oom(c->k);
                goto done;
              }
            }
            if (!at[i].gd) {
              if (!(at[i].gd = spc_malloc(sizeof *at[i].gd * (size_t)na))) {
                spc_oom(c->k);
                goto done;
              }
              memset(at[i].gd, 0, sizeof *at[i].gd * (size_t)na);
            }
            spc_sb *es = spc_sb_new();
            const spr_tm *xt = &c->env->a[x].t[p];
            spc_sb_appendf(es, "EXISTS (SELECT 1 FROM %s WHERE %s", c->env->triples, kg[j]);
            if (xt->kind == SPR_TM_CONST && xt->k == SPD_K_IRI) {
              spc_sb_appendf(es, " AND %sk = %d AND %sv = ", POS[q], SPD_K_IRI, POS[q]);
              spc_lit(es, xt->v);
            }
            spc_sb_appendall(es, ")");
            char *ex = spc_fin(c->k, es);
            if (!ex) {
              spc_oom(c->k);
              goto done;
            }
            int kv = kg_eval(c, ex);
            if (kv == 1) {
              spc_free(ex);
              if (!(at[i].gd[x] = spc_mprintf("1"))) spc_oom(c->k);
              dead = 1;
              continue;
            }
            spc_sb *gs = spc_sb_new();
            spc_sb_appendf(gs, "(%s", kv == 0 ? "0" : ex);
            spc_free(ex);
            for (int k = 0; k < ncy && !c->k->rc; k++) {
              int_guard(c, gs, x, p);
              int_guard(c, gs, cy[k], q);
            }
            spc_sb_appendall(gs, ")");
            char *g = spc_fin(c->k, gs);
            if (g && !strcmp(g, "(0)")) {
              spc_free(g);
              g = spc_mprintf("0");
            }
            if (!(at[i].gd[x] = g)) spc_oom(c->k);
            dead = 1;
          }
        }
      }
    }
  }
done:
  for (int i = 0; kg && i < n; i++) spc_free(kg[i]);
  spc_free(kg);
  spc_free(cy);
  spc_free(cand);
  spc_free(op);
}

#define KJ_COMBOS 64
#define KJ_STEPS 200000

typedef struct {
  spr *c;
  atom *at;
  int n;
  int *vid;
  int **cand;
  int *ncand;
  int *ord;
  int *pick;
  int *combos;
  int ncombo, capcombo, steps, over;
  long long *mk;
  signed char *mv;
  int mcap, mn;
} kjctx;


void spr_ktcache_clear(spr_ktcache *k) {
  for (int i = 0; i < k->n; i++) spc_free(k->k[i]);
  spc_free(k->k);
  spc_free(k->h);
  spc_free(k->v);
  spc_free(k->ver);
  memset(k, 0, sizeof *k);
}

static void kt_put(spr_ktcache *k, char *key, unsigned h, int v) {
  if (!key) return;
  char **nk = spc_realloc(k->k, sizeof *nk * (size_t)(k->n + 1));
  if (nk) k->k = nk;
  unsigned *nh = nk ? spc_realloc(k->h, sizeof *nh * (size_t)(k->n + 1)) : 0;
  if (nh) k->h = nh;
  signed char *nv = nh ? spc_realloc(k->v, (size_t)(k->n + 1)) : 0;
  if (nv) k->v = nv;
  if (!nv) {
    spc_free(key);
    return;
  }
  k->k[k->n] = key;
  k->h[k->n] = h;
  k->v[k->n++] = (signed char)v;
}

static int kj_keep(spr *c, const char *src, const char *expr, int v) {
  const char **ns = spc_realloc(c->kts, sizeof *ns * (size_t)(c->nkt + 1));
  if (ns) c->kts = ns;
  char **ne = ns ? spc_realloc(c->kte, sizeof *ne * (size_t)(c->nkt + 1)) : 0;
  if (ne) c->kte = ne;
  signed char *nv = ne ? spc_realloc(c->ktv, (size_t)(c->nkt + 1)) : 0;
  if (nv) c->ktv = nv;
  char *e = nv ? spc_mprintf("%s", expr) : 0;
  if (!e) return spc_oom(c->k), 0;
  c->kts[c->nkt] = src;
  c->kte[c->nkt] = e;
  c->ktv[c->nkt++] = (signed char)v;
  return 1;
}

static int kj_known(spr *c, const char *src, const char *expr) {
  for (int i = 0; i < c->nkt; i++)
    if ((c->kts[i] == src || !strcmp(c->kts[i], src)) && !strcmp(c->kte[i], expr)) return 1;
  spr_ktcache *kc = H(c)->db && c->env->ktc && c->env->ver && c->env->ktc->ver && !strcmp(c->env->ktc->ver, c->env->ver) ? c->env->ktc : 0;
  char *key = kc ? spc_mprintf("%s%c%s", src, 1, expr) : 0;
  int hit = 0;
  for (int i = 0; key && i < kc->n && !hit; i++) hit = !strcmp(kc->k[i], key);
  spc_free(key);
  return hit;
}

static void kj_types(spr *c, const char *src, const char **ex, int ne) {
  if (ne < 2 || !H(c)->db) return;
  c->datadep = 1;
  spr_ktcache *kc = c->env->ktc && c->env->ver ? c->env->ktc : 0;
  if (kc && (!kc->ver || strcmp(kc->ver, c->env->ver))) {
    spr_ktcache_clear(kc);
    if (!(kc->ver = spc_mprintf("%s", c->env->ver))) kc = 0;
  }
  spc_sb *b = spc_sb_new();
  spc_sb_appendall(b, "SELECT ");
  for (int i = 0; i < ne; i++)
    spc_sb_appendf(b, "%smin(CASE WHEN (%s) IS NOT NULL THEN typeof(%s) END), max(CASE WHEN (%s) IS NOT NULL THEN typeof(%s) END)", i ? ", " : "", ex[i],
                   ex[i], ex[i], ex[i]);
  spc_sb_appendf(b, " FROM %s", src);
  char *q = spc_fin(c->k, b);
  spr_rows rs;
  int ok = q && db_rows(c, q, 1, &rs) && rs.n >= 1;
  for (int i = 0; ok && i < ne && !c->k->rc; i++) {
    const char *lo = rs.cell[2 * i], *hi = rs.cell[2 * i + 1];
    int v = -1;
    if (!lo && !hi) v = 0;
    else if (lo && hi && !strcmp(lo, hi) && !strcmp(lo, "integer")) v = 1;
    else if (lo && hi && !strcmp(lo, hi) && !strcmp(lo, "text")) v = 2;
    if (kc) {
      char *key = spc_mprintf("%s%c%s", src, 1, ex[i]);
      unsigned h = 2166136261u;
      for (const char *p = key; p && *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
      kt_put(kc, key, h, v);
    }
    kj_keep(c, src, ex[i], v);
  }
  if (ok) spr_rows_free(&rs);
  spc_free(q);
}

static int kj_probe(spr *c, int x, const char *raw, int fold) {
  const char *src = c->env->a[x].src;
  char *tag = fold ? spc_mprintf("%c%s", fold + 1, raw) : 0;
  if (fold && !tag) return spc_oom(c->k), -1;
  const char *expr = fold ? tag : raw;
  for (int i = 0; i < c->nkt; i++)
    if ((c->kts[i] == src || !strcmp(c->kts[i], src)) && !strcmp(c->kte[i], expr)) {
      spc_free(tag);
      return c->ktv[i];
    }
  int v = -1;
  if (H(c)->db) c->datadep = 1;
  spr_ktcache *kc = H(c)->db && c->env->ktc && c->env->ver ? c->env->ktc : 0;
  if (kc && (!kc->ver || strcmp(kc->ver, c->env->ver))) {
    spr_ktcache_clear(kc);
    if (!(kc->ver = spc_mprintf("%s", c->env->ver))) kc = 0;
  }
  char *key = kc ? spc_mprintf("%s%c%s", src, 1, expr) : 0;
  unsigned h = 2166136261u;
  for (const char *p = key; p && *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
  int hit = 0;
  for (int i = 0; key && i < kc->n && !hit; i++)
    if (kc->h[i] == h && !strcmp(kc->k[i], key)) hit = 1, v = kc->v[i];
  if (hit) {
    spc_free(key);
    key = 0;
  }
  char *q = hit || !H(c)->db ? 0
           : fold == 2 ? spc_mprintf("SELECT NOT EXISTS (SELECT 1 FROM %s GROUP BY %s HAVING count(*) > 1 AND min(%s) IS NOT NULL)", src, raw, raw)
           : fold ? spc_mprintf("SELECT EXISTS (SELECT 1 FROM %s AND (instr(%s, char(304)) OR instr(%s, char(8490))))", src, raw, raw)
                  : spc_mprintf("SELECT min(typeof(%s)), max(typeof(%s)) FROM %s AND (%s) IS NOT NULL", raw, raw, src, raw);
  spr_rows rs;
  if (q && db_rows(c, q, 1, &rs) && rs.n >= 1) {
    if (fold) v = rs.cell[0] ? atoi(rs.cell[0]) : 0;
    else {
      const char *lo = rs.cell[0], *hi = rs.cell[1];
      if (!lo && !hi) v = 0;
      else if (lo && hi && !strcmp(lo, hi) && !strcmp(lo, "integer")) v = 1;
      else if (lo && hi && !strcmp(lo, hi) && !strcmp(lo, "text")) v = 2;
    }
  }
  if (q) spr_rows_free(&rs);
  spc_free(q);
  if (key) kt_put(kc, key, h, v);
  int kept = kj_keep(c, src, expr, v);
  spc_free(tag);
  return kept ? v : -1;
}

static int kj_coltype(spr *c, int x, const char *expr) { return kj_probe(c, x, expr, 0); }

static int kj_invertible(const tpat *p) {
  int first = -1, colon = 0;
  for (int i = 0; i < p->n; i++) {
    if (p->v[i] < 0) {
      if (first < 0) first = i;
      continue;
    }
    if (p->v[i] == ':') colon = 1;
  }
  if (first < 0) return 0;
  if (colon) {
    int i = 0;
    if (i >= first || !((p->v[i] >= 'a' && p->v[i] <= 'z') || (p->v[i] >= 'A' && p->v[i] <= 'Z'))) return 0;
    for (i = 1; i < first && p->v[i] != ':'; i++) {
      int ch = p->v[i];
      if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '+' || ch == '.' || ch == '-')) return 0;
    }
    if (i >= first) return 0;
  }
  for (int i = first; i < p->n; i++) {
    if (p->v[i] >= 0 || (-p->v[i] - 1) % 2 == 0) continue;
    int j = i + 1, sep = 0;
    for (; j < p->n && p->v[j] >= 0; j++) {
      int ch = p->v[j];
      if (ch < 128 && !((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) && !strchr("-._~%", ch)) sep = 1;
    }
    if (j < p->n && !sep) return 0;
  }
  return 1;
}

static tpat *kj_pat(spr *c, int x, int p) {
  const spr_tm *t = &c->env->a[x].t[p];
  if (t->kind != SPR_TM_TEMPLATE || t->type != SPR_TT_IRI) return 0;
  tpat *P = pat_of(c, x, p);
  if (!P || P->kind != SPR_TT_IRI || P->fixed || !P->ns || !kj_invertible(P)) return 0;
  return P;
}

static int kj_keyeq(spr *c, int x, int p, int y, int q) {
  tpat *A = kj_pat(c, x, p), *B = A ? kj_pat(c, y, q) : 0;
  if (!A || !B || A->n != B->n || A->ns != B->ns || memcmp(A->v, B->v, sizeof *A->v * (size_t)A->n)) return 0;
  for (int k = 0; k < A->ns; k++) {
    int ta = kj_coltype(c, x, A->expr[k]), tb = ta < 0 ? -1 : kj_coltype(c, y, B->expr[k]);
    if (ta < 0 || tb < 0 || (ta && tb && ta != tb)) return 0;
  }
  return 1;
}

static int kj_coleq(spr *c, int x, int p, int y, int q) {
  const spr_tm *a = &c->env->a[x].t[p], *b = &c->env->a[y].t[q];
  if (a->kind != SPR_TM_COLUMN || b->kind != SPR_TM_COLUMN || a->type != SPR_TT_LITERAL || b->type != SPR_TT_LITERAL || a->k || b->k)
    return 0;
  int ta = kj_coltype(c, x, a->v), tb = ta > 0 ? kj_coltype(c, y, b->v) : -1;
  return ta > 0 && ta == tb;
}

static int kj_tpl(spr *c, int x, int p) { return x >= 0 && c->env->a[x].t[p].kind == SPR_TM_TEMPLATE; }

static int kj_meet(kjctx *k, int x, int p, int y, int q) {
  int na = k->c->env->na;
  long long key = ((long long)(x * 4 + p) * na * 4 + (y * 4 + q)) + 1;
  if (k->mn * 2 >= k->mcap) {
    int cap = k->mcap ? k->mcap * 2 : 1024;
    long long *nk = spc_malloc(sizeof *nk * (size_t)cap);
    signed char *nv = spc_malloc((size_t)cap);
    if (!nk || !nv) {
      spc_free(nk);
      spc_free(nv);
      return 1;
    }
    memset(nk, 0, sizeof *nk * (size_t)cap);
    for (int i = 0; i < k->mcap; i++) {
      if (!k->mk[i]) continue;
      int h = (int)((unsigned long long)k->mk[i] * 0x9E3779B97F4A7C15ULL >> 33) & (cap - 1);
      while (nk[h]) h = (h + 1) & (cap - 1);
      nk[h] = k->mk[i];
      nv[h] = k->mv[i];
    }
    spc_free(k->mk);
    spc_free(k->mv);
    k->mk = nk, k->mv = nv, k->mcap = cap;
  }
  int h = (int)((unsigned long long)key * 0x9E3779B97F4A7C15ULL >> 33) & (k->mcap - 1);
  while (k->mk[h] && k->mk[h] != key) h = (h + 1) & (k->mcap - 1);
  if (k->mk[h]) return k->mv[h];
  int r = tm_meet(k->c, x, p, y, q) != 0;
  k->mk[h] = key;
  k->mv[h] = (signed char)r;
  k->mn++;
  return r;
}

static int kj_fits(kjctx *k, int d, int i, int x) {
  for (int p = 0; p < 3; p++) {
    int v = k->vid[i * 3 + p];
    if (v < 0) continue;
    for (int q = 0; q < p; q++)
      if (k->vid[i * 3 + q] == v && !kj_meet(k, x, q, x, p)) return 0;
    for (int e = 0; e < d; e++) {
      int j = k->ord[e], y = k->pick[j];
      if (y < 0) continue;
      for (int q = 0; q < 3; q++)
        if (k->vid[j * 3 + q] == v && !kj_meet(k, y, q, x, p)) return 0;
    }
  }
  return 1;
}

static void kj_dfs(kjctx *k, int d) {
  if (k->over || k->c->k->rc) return;
  if (d == k->n) {
    if (k->ncombo >= KJ_COMBOS) {
      k->over = 1;
      return;
    }
    if (k->ncombo == k->capcombo) {
      int cap = k->capcombo ? k->capcombo * 2 : 8;
      int *nc = spc_realloc(k->combos, sizeof *nc * (size_t)cap * (size_t)k->n);
      if (!nc) {
        spc_oom(k->c->k);
        return;
      }
      k->combos = nc, k->capcombo = cap;
    }
    memcpy(k->combos + (size_t)k->ncombo++ * (size_t)k->n, k->pick, sizeof *k->pick * (size_t)k->n);
    return;
  }
  int i = k->ord[d];
  for (int a = 0; a < k->ncand[i] && !k->over && !k->c->k->rc; a++) {
    if (++k->steps > KJ_STEPS) {
      k->over = 1;
      return;
    }
    int x = k->cand[i][a];
    k->pick[i] = x;
    if (x >= 0 && !kj_fits(k, d, i, x)) continue;
    kj_dfs(k, d + 1);
  }
}

static int kj_order(kjctx *k) {
  unsigned char *done = spc_malloc((size_t)k->n);
  if (!done) return spc_oom(k->c->k);
  memset(done, 0, (size_t)k->n);
  for (int d = 0; d < k->n; d++) {
    int best = -1, bconn = -1;
    for (int i = 0; i < k->n; i++) {
      if (done[i]) continue;
      int conn = 0;
      for (int p = 0; p < 3 && !conn; p++)
        for (int e = 0; e < d && !conn; e++)
          for (int q = 0; q < 3 && !conn; q++)
            conn = k->vid[i * 3 + p] >= 0 && k->vid[i * 3 + p] == k->vid[k->ord[e] * 3 + q];
      if (best < 0 || conn > bconn || (conn == bconn && k->ncand[i] < k->ncand[best])) best = i, bconn = conn;
    }
    k->ord[d] = best;
    done[best] = 1;
  }
  spc_free(done);
  return 1;
}

static void kj_key_const(spr *c, spc_sb *b, int i, int x, int p, const sp_node *n);

static void kj_const_conds(spr *c, spc_sb *b, const atom *a, int i, int x) {
  for (int p = 0; p < 3; p++) {
    const sp_node *n = a->t[p];
    if (!n || n->type == SP_N_VAR || n->type == SP_N_BNODE) continue;
    long long k;
    if (!const_k(c, n, &k)) return;
    int idx = spc_param(c->k, n->s, n->sn);
    if (!idx) return;
    spc_sb_appendf(b, " AND %s%sk = %lld AND %s%sv = ?%d", KA(c, i), POS[p], k, KA(c, i), POS[p], idx);
    if (x >= 0) kj_key_const(c, b, i, x, p, n);
  }
}

static int kj_occ_before(int j, int q, int i, int p) { return j < i || (j == i && q < p); }

static int tpl_seg(const char **sp, spc_sb *o) {
  const char *s = *sp;
  while (*s && *s != '{') {
    if (*s == '\\' && s[1]) s++;
    spc_sb_appendchar(o, 1, *s++);
  }
  int col = *s == '{';
  if (col) s += s[1] == '}' ? 2 : 1;
  *sp = s;
  return col;
}

static int tpl_hex(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  return -1;
}

static int tpl_reserved(int ch) {
  return ch > 0 && ch < 128 && !((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) && !strchr("-._~%", ch);
}

char *spr_tpl_part(const char *s, int sn, const char *spec, int want, int *outn, char *(*iri_safe)(const char *, int, int *)) {
  spc_sb *lit = spc_sb_new();
  int col = tpl_seg(&spec, lit), pos, idx = 0, ps = -1, pe = -1, ok = 1;
  int ln = spc_sb_len(lit);
  const char *l = spc_sb_value(lit);
  if (ln > sn || (ln && memcmp(s, l, (size_t)ln))) ok = 0;
  pos = ln;
  while (ok && col) {
    spc_sb_reset(lit);
    col = tpl_seg(&spec, lit);
    ln = spc_sb_len(lit);
    l = spc_sb_value(lit);
    int start = pos, end;
    if (!col) {
      end = sn - ln;
      if (end < start || (ln && memcmp(s + end, l, (size_t)ln))) ok = 0;
      pos = sn;
    } else {
      int r = 0;
      while (r < ln && !tpl_reserved((unsigned char)l[r])) r++;
      if (r >= ln) {
        ok = 0;
        break;
      }
      const char *f = memchr(s + start, l[r], (size_t)(sn - start));
      end = f ? (int)(f - s) - r : -1;
      if (end < start || end + ln > sn || memcmp(s + end, l, (size_t)ln)) ok = 0;
      pos = end + ln;
    }
    if (idx++ == want) ps = start, pe = end;
  }
  spc_free(spc_sb_finish(lit));
  if (!ok || pos != sn || ps < 0) return 0;
  int pn = pe - ps;
  char *d = spc_malloc((size_t)pn + 1);
  if (!d) return 0;
  int dn = 0;
  for (int i = ps; i < pe; i++) {
    int h1, h2;
    if (s[i] == '%' && i + 2 < pe && (h1 = tpl_hex(s[i + 1])) >= 0 && (h2 = tpl_hex(s[i + 2])) >= 0) {
      d[dn++] = (char)(h1 * 16 + h2);
      i += 2;
    } else {
      d[dn++] = s[i];
    }
  }
  d[dn] = 0;
  int en = 0;
  char *e = iri_safe(d, dn, &en);
  int canon = e && en == pn && !memcmp(e, s + ps, (size_t)pn);
  spc_free(e);
  if (!canon) {
    spc_free(d);
    return 0;
  }
  *outn = dn;
  return d;
}

int spr_tpl_int(const char *d, int dn, long long *v) {
  if (dn <= 0 || dn > 20 || (int)strlen(d) != dn) return 0;
  char *end = 0;
  long long x = strtoll(d, &end, 10);
  char buf[32];
  snprintf(buf, sizeof buf, "%lld", x);
  if (end != d + dn || strcmp(buf, d)) return 0;
  *v = x;
  return 1;
}

static int kj_abs(const tpat *p) {
  for (int i = 0; i < p->n && p->v[i] >= 0; i++)
    if (p->v[i] == ':') return i > 0;
  return 0;
}

static char *kj_spec(spr *c, const tpat *P) {
  spc_sb *sp = spc_sb_new();
  for (int k = 0; k < P->n; k++) {
    int v = P->v[k];
    if (v >= 0) {
      if (v == '{' || v == '}' || v == '\\') spc_sb_appendchar(sp, 1, '\\');
      spc_sb_appendchar(sp, 1, (char)v);
    } else if ((-v - 1) % 2 == 0) {
      spc_sb_appendall(sp, "{}");
    }
  }
  return spc_fin(c->k, sp);
}

static void kj_key_const(spr *c, spc_sb *b, int i, int x, int p, const sp_node *n) {
  const spr_tm *t = &c->env->a[x].t[p];
  if (t->kind == SPR_TM_COLUMN && t->type == SPR_TT_LITERAL && t->k == 0 && n->type == SP_N_LIT && !n->lang) {
    long long k;
    if (!const_k(c, n, &k)) return;
    int ty = kj_coltype(c, x, t->v);
    long long iv;
    char *z = spc_mprintf("%.*s", n->sn, n->s);
    if (!z) {
      spc_oom(c->k);
      return;
    }
    if (ty == 2 && k == SPD_K_STRING) spc_sb_appendf(b, " AND likelihood(%sx%sc = ?%d, 0.001)", KA(c, i), POS[p], spc_param(c->k, n->s, n->sn));
    else if (ty == 1 && k == SPD_K_INTEGER && spr_tpl_int(z, n->sn, &iv)) spc_sb_appendf(b, " AND likelihood(%sx%sc = %lld, 0.001)", KA(c, i), POS[p], iv);
    spc_free(z);
    return;
  }
  if (n->type != SP_N_IRI) return;
  tpat *P = kj_pat(c, x, p);
  if (!P || !kj_abs(P)) return;
  char *spec = kj_spec(c, P);
  if (!spec) return;
  for (int q = 0; q < P->ns && !c->k->rc; q++) {
    int ty = kj_coltype(c, x, P->expr[q]), dn = 0;
    if (ty < 0) continue;
    char *d = spr_tpl_part(n->s, n->sn, spec, q, &dn, H(c)->iri_safe);
    long long iv;
    if (!d) spc_sb_appendall(b, " AND 0");
    else if (ty == 2) spc_sb_appendf(b, " AND %sx%s%d = ?%d", KA(c, i), POS[p], q, spc_param(c->k, d, dn));
    else if (ty == 1 && spr_tpl_int(d, dn, &iv)) spc_sb_appendf(b, " AND %sx%s%d = %lld", KA(c, i), POS[p], q, iv);
    else spc_sb_appendall(b, " AND 0");
    spc_free(d);
  }
  spc_free(spec);
}

static void kj_mark_lit(spr *c, spc_sb *b, int var, int i, int x, int p) {
  const spr_tm *t = &c->env->a[x].t[p];
  if (t->kind != SPR_TM_COLUMN || t->type != SPR_TT_LITERAL || t->k != 0 || kj_coltype(c, x, t->v) != 2) return;
  signed char *ty = spc_malloc(1);
  char *lhs = spc_mprintf("%sx%sc", KA(c, i), POS[p]);
  kjmark *nk = ty && lhs ? spc_realloc(c->km, sizeof *nk * (size_t)(c->nkm + 1)) : 0;
  if (!nk) {
    spc_free(ty);
    spc_free(lhs);
    spc_oom(c->k);
    return;
  }
  ty[0] = 3;
  c->km = nk;
  c->km[c->nkm] = (kjmark){var, 0, 1, lhs, ty};
  spc_sb_appendf(b, "\x01%d\x02", c->nkm++);
}

static void kj_mark(spr *c, spc_sb *b, int var, int i, int x, int p) {
  tpat *P = kj_pat(c, x, p);
  if (!P || !kj_abs(P)) return;
  signed char *ty = spc_malloc((size_t)P->ns);
  if (!ty) {
    spc_oom(c->k);
    return;
  }
  for (int k = 0; k < P->ns; k++)
    if ((ty[k] = (signed char)kj_coltype(c, x, P->expr[k])) < 0) {
      spc_free(ty);
      return;
    }
  spc_sb *l = spc_sb_new();
  if (P->ns > 1) spc_sb_appendall(l, "(");
  for (int k = 0; k < P->ns; k++) spc_sb_appendf(l, "%s%sx%s%d", k ? ", " : "", KA(c, i), POS[p], k);
  if (P->ns > 1) spc_sb_appendall(l, ")");
  char *spec = kj_spec(c, P), *lhs = spc_fin(c->k, l);
  kjmark *nk = spec && lhs ? spc_realloc(c->km, sizeof *nk * (size_t)(c->nkm + 1)) : 0;
  int idx = nk ? spc_param(c->k, spec, (int)strlen(spec)) : 0;
  spc_free(spec);
  if (!nk || !idx) {
    spc_free(lhs);
    spc_free(ty);
    if (!c->k->rc) spc_oom(c->k);
    return;
  }
  c->km = nk;
  c->km[c->nkm] = (kjmark){var, idx, P->ns, lhs, ty};
  spc_sb_appendf(b, "\x01%d\x02", c->nkm++);
}

static int kj_live(spr *c, int y, int p, const char *tcond, int x, int q) {
  tpat *P = kj_pat(c, x, q);
  if (!P || !kj_abs(P)) return 1;
  if (y >= 0) {
    const spr_tm *t = &c->env->a[y].t[p];
    if (t->kind != SPR_TM_COLUMN || t->type != SPR_TT_IRI) return 1;
  }
  char *spec = kj_spec(c, P);
  if (!spec) return 1;
  spc_sb *b = spc_sb_new();
  if (y < 0) {
    spc_sb_appendf(b, "EXISTS (SELECT 1 FROM %s WHERE %s AND %sk = %d AND vkg_tpl_key(%sk, %sv, ", c->env->triples, tcond, POS[p], SPD_K_IRI,
                        POS[p], POS[p]);
    spc_lit(b, spec);
    spc_sb_appendall(b, ", 0, 2) IS NOT NULL)");
  } else {
    spc_sb_appendall(b, "(SELECT count(*) > 10000 OR coalesce(max(vkg_tpl_key(1, v, ");
    spc_lit(b, spec);
    spc_sb_appendall(b, ", 0, 2) IS NOT NULL), 0) FROM (SELECT ");
    tm_val(b, &c->env->a[y].t[p], c->env->base, "");
    spc_sb_appendf(b, " AS v FROM %s LIMIT 10001))", c->env->a[y].src);
  }
  spc_free(spec);
  char *e = spc_fin(c->k, b);
  int v = e ? kg_eval(c, e) : -1;
  spc_free(e);
  return v != 0;
}

typedef struct {
  int i, y, p, x, q, live;
} kjlive;

static int kj_prune(kjctx *k, char **tconds) {
  spr *c = k->c;
  kjlive *memo = 0;
  int nm = 0, out = 0, n = k->n;
  for (int m = 0; m < k->ncombo && !c->k->rc; m++) {
    int *pk = k->combos + (size_t)m * (size_t)n, dead = 0;
    for (int i = 0; i < n && !dead; i++)
      for (int p = 0; p < 3 && !dead; p++) {
        int v = k->vid[i * 3 + p], y = pk[i];
        if (v < 0 || (y >= 0 && (c->env->a[y].t[p].kind != SPR_TM_COLUMN || c->env->a[y].t[p].type != SPR_TT_IRI))) continue;
        for (int j = 0; j < n && !dead; j++)
          for (int q = 0; q < 3 && !dead; q++) {
            if (j == i || k->vid[j * 3 + q] != v || pk[j] < 0 || !kj_pat(c, pk[j], q)) continue;
            int x = pk[j], hit = -1;
            for (int e = 0; e < nm && hit < 0; e++)
              if (memo[e].i == i && memo[e].y == y && memo[e].p == p && memo[e].x == x && memo[e].q == q) hit = memo[e].live;
            if (hit < 0) {
              hit = kj_live(c, y, p, tconds[i], x, q);
              kjlive *nmemo = spc_realloc(memo, sizeof *nmemo * (size_t)(nm + 1));
              if (!nmemo) {
                spc_free(memo);
                return spc_oom(c->k);
              }
              memo = nmemo;
              memo[nm++] = (kjlive){i, y, p, x, q, hit};
            }
            dead = !hit;
          }
      }
    if (!dead) memmove(k->combos + (size_t)out++ * (size_t)n, pk, sizeof *pk * (size_t)n);
  }
  k->ncombo = out;
  spc_free(memo);
  return !c->k->rc;
}

static int plain_str(const sp_node *n) {
  return n->type == SP_N_LIT && !n->lang && (!n->dt || !strcmp(n->dt, XSD "string"));
}

static int eq_consts(const sp_node *e, const sp_node **var, const sp_node **cs, int *nc, int cap) {
  if (e->type == SP_N_OR) return e->nkids == 2 && eq_consts(e->kids[0], var, cs, nc, cap) && eq_consts(e->kids[1], var, cs, nc, cap);
  const sp_node *v = 0;
  int from = 0;
  if (e->type == SP_N_EQ && e->nkids == 2) {
    if (e->kids[0]->type == SP_N_VAR) v = e->kids[0], from = 1;
    else if (e->kids[1]->type == SP_N_VAR) v = e->kids[1], from = -1;
  } else if (e->type == SP_N_IN && e->nkids >= 2 && e->kids[0]->type == SP_N_VAR) {
    v = e->kids[0], from = 1;
  }
  if (!v || (*var && !same_var(*var, v))) return 0;
  *var = v;
  if (from < 0) {
    if (!plain_str(e->kids[0]) || *nc >= cap) return 0;
    cs[(*nc)++] = e->kids[0];
    return 1;
  }
  for (int i = from; i < e->nkids; i++) {
    if (!plain_str(e->kids[i]) || *nc >= cap) return 0;
    cs[(*nc)++] = e->kids[i];
  }
  return 1;
}

static int has_neg(const sp_node *e) {
  if (!e) return 0;
  if (e->type == SP_N_NOT || e->type == SP_N_NE || e->type == SP_N_NOTIN) return 1;
  for (int i = 0; i < e->nkids; i++)
    if (has_neg(e->kids[i])) return 1;
  return 0;
}

static int kj_eq_raw(spr *c, spc_sb *b, kjctx *k, const int *pk, int v, const sp_node **cs, int nc) {
  for (int i = 0; i < k->n; i++)
    for (int p = 0; p < 3; p++) {
      if (k->vid[i * 3 + p] != v || pk[i] < 0) continue;
      const spr_tm *t = &c->env->a[pk[i]].t[p];
      if (t->kind != SPR_TM_COLUMN || t->type != SPR_TT_LITERAL || t->k != 0 || kj_coltype(c, pk[i], t->v) != 2) continue;
      spc_sb_appendf(b, " AND likelihood(%sx%sc COLLATE BINARY IN (", KA(c, i), POS[p]);
      for (int q = 0; q < nc; q++) spc_sb_appendf(b, "%s?%d", q ? ", " : "", spc_param(c->k, cs[q]->s, cs[q]->sn));
      spc_sb_appendall(b, nc > 1 ? "), 0.05)" : "), 0.001)");
      return 1;
    }
  return 0;
}

static int iri_consts(const sp_node *e, const sp_node **var, const sp_node **cs, int *nc, int cap) {
  if (e->type == SP_N_OR) return e->nkids == 2 && iri_consts(e->kids[0], var, cs, nc, cap) && iri_consts(e->kids[1], var, cs, nc, cap);
  const sp_node *v = 0;
  int from = 1, to = e->nkids;
  if (e->type == SP_N_EQ && e->nkids == 2) {
    if (e->kids[0]->type == SP_N_VAR) v = e->kids[0];
    else if (e->kids[1]->type == SP_N_VAR) v = e->kids[1], from = 0, to = 1;
  } else if (e->type == SP_N_IN && e->nkids >= 2 && e->kids[0]->type == SP_N_VAR) {
    v = e->kids[0];
  }
  if (!v || (*var && !same_var(*var, v))) return 0;
  *var = v;
  for (int i = from; i < to; i++) {
    if (e->kids[i]->type != SP_N_IRI || *nc >= cap) return 0;
    cs[(*nc)++] = e->kids[i];
  }
  return 1;
}

static void kj_iri_raw(spr *c, spc_sb *b, kjctx *k, const int *pk, const sp_node *e) {
  const sp_node *ev = 0, *cs[16];
  int nc = 0;
  if (!iri_consts(e, &ev, cs, &nc, 16)) return;
  int v = spc_var_id(c->k, ev);
  for (int i = 0; i < k->n; i++)
    for (int p = 0; p < 3; p++) {
      if (k->vid[i * 3 + p] != v || pk[i] < 0) continue;
      tpat *P = kj_pat(c, pk[i], p);
      if (!P || !kj_abs(P)) continue;
      char *spec = kj_spec(c, P);
      if (!spec) return;
      spc_sb_appendall(b, " AND likelihood((0");
      for (int m = 0; m < nc && !c->k->rc; m++) {
        spc_sb *w = spc_sb_new();
        int ok = 1;
        for (int q = 0; q < P->ns && ok; q++) {
          int ty = kj_coltype(c, pk[i], P->expr[q]), dn = 0;
          char *d = spr_tpl_part(cs[m]->s, cs[m]->sn, spec, q, &dn, H(c)->iri_safe);
          long long iv;
          if (!d) ok = 0;
          else if (ty == 2) spc_sb_appendf(w, " AND %sx%s%d = ?%d", KA(c, i), POS[p], q, spc_param(c->k, d, dn));
          else if (ty == 1 && spr_tpl_int(d, dn, &iv)) spc_sb_appendf(w, " AND %sx%s%d = %lld", KA(c, i), POS[p], q, iv);
          else if (ty == 1) ok = 0;
          spc_free(d);
        }
        char *ws = spc_fin(c->k, w);
        if (ok && ws) spc_sb_appendf(b, " OR (1%s)", ws);
        spc_free(ws);
      }
      spc_sb_appendall(b, "), 0.001)");
      spc_free(spec);
      return;
    }
}

static const sp_node *lcase_var(const sp_node *e) {
  return e->type == SP_N_CALL && e->op == SP_F_LCASE && e->nkids == 1 && e->kids[0]->type == SP_N_VAR ? e->kids[0] : 0;
}

static int like_ci(spr *c) {
  if (!c->likeci) {
    c->likeci = 2;
    spr_rows r;
    if (db_rows(c, "SELECT 'aB' LIKE 'Ab'", 1, &r) && r.n == 1 && r.cell[0] && atoi(r.cell[0]) == 1) c->likeci = 1;
    spr_rows_free(&r);
  }
  return c->likeci == 1;
}

static void kj_like_raw(spr *c, spc_sb *b, kjctx *k, const int *pk, const sp_node *e) {
  if (e->type == SP_N_AND) {
    for (int i = 0; i < e->nkids; i++) kj_like_raw(c, b, k, pk, e->kids[i]);
    return;
  }
  const sp_node *v = 0, *l = 0;
  int op = 0;
  if (e->type == SP_N_CALL && (e->op == SP_F_CONTAINS || e->op == SP_F_STRSTARTS || e->op == SP_F_STRENDS) && e->nkids == 2)
    v = lcase_var(e->kids[0]), l = e->kids[1], op = e->op;
  else if (e->type == SP_N_EQ && e->nkids == 2) {
    op = SP_N_EQ;
    if ((v = lcase_var(e->kids[0]))) l = e->kids[1];
    else if ((v = lcase_var(e->kids[1]))) l = e->kids[0];
  }
  if (!v || !l || !plain_str(l) || l->sn > 1000) return;
  int guard = 0;
  for (int i = 0; i < l->sn; i++) {
    unsigned char ch = (unsigned char)l->s[i];
    if (ch < 0x20 || ch > 0x7e) return;
    guard |= ch == 'i' || ch == 'I' || ch == 'k' || ch == 'K';
  }
  int id = spc_var_id(c->k, v);
  for (int i = 0; i < k->n; i++)
    for (int p = 0; p < 3; p++) {
      if (k->vid[i * 3 + p] != id || pk[i] < 0) continue;
      const spr_tm *t = &c->env->a[pk[i]].t[p];
      if (t->kind != SPR_TM_COLUMN || t->type != SPR_TT_LITERAL || t->k != 0 || kj_coltype(c, pk[i], t->v) != 2) continue;
      if (op != SP_N_EQ && !like_ci(c)) return;
      if (guard && !kj_probe(c, pk[i], t->v, 1)) guard = 0;
      spc_sb *q = spc_sb_new();
      int esc = 0;
      if (op == SP_F_CONTAINS || op == SP_F_STRENDS) spc_sb_appendchar(q, 1, '%');
      for (int j = 0; j < l->sn; j++) {
        char ch = l->s[j];
        if (op != SP_N_EQ && (ch == '%' || ch == '_' || ch == '\\')) spc_sb_appendchar(q, 1, '\\'), esc = 1;
        if (ch == '\'') spc_sb_appendchar(q, 1, '\'');
        spc_sb_appendchar(q, 1, ch);
      }
      if (op == SP_F_CONTAINS || op == SP_F_STRSTARTS) spc_sb_appendchar(q, 1, '%');
      char *lit = spc_fin(c->k, q);
      if (!lit) return;
      spc_sb_appendall(b, guard ? " AND (" : " AND ");
      if (op == SP_N_EQ) spc_sb_appendf(b, "%sx%sc = '%s' COLLATE NOCASE", KA(c, i), POS[p], lit);
      else spc_sb_appendf(b, "%sx%sc LIKE '%s'%s", KA(c, i), POS[p], lit, esc ? " ESCAPE '\\'" : "");
      if (guard) spc_sb_appendf(b, " OR instr(%sx%sc, char(304)) OR instr(%sx%sc, char(8490)))", KA(c, i), POS[p], KA(c, i), POS[p]);
      spc_free(lit);
      return;
    }
}

static int kj_sj(spr *c, kjctx *k, const int *pk) {
  int n = k->n;
  for (int i = 0; i < n; i++)
    for (int p = 0; p < 3; p++) {
      int v = k->vid[i * 3 + p], first = 1, ok = 0;
      if (v < 0) continue;
      for (int j = 0; j < n && !ok; j++)
        for (int q = 0; q < 3 && !ok; q++) {
          if (j == i && q == p) break;
          if (k->vid[j * 3 + q] != v || !kj_occ_before(j, q, i, p)) continue;
          first = 0;
          if (pk[j] >= 0 && pk[i] >= 0 && (kj_keyeq(c, pk[j], q, pk[i], p) || kj_coleq(c, pk[j], q, pk[i], p))) ok = 1;
          else if (!kj_tpl(c, pk[j], q) && !kj_tpl(c, pk[i], p)) ok = 1;
        }
      if (!first && !ok) return 1;
    }
  return 0;
}

static int *kj_groups(spr *c, kjctx *k, char **tconds) {
  int n = k->n, nm = k->ncombo;
  int *u = spc_malloc(sizeof *u * (size_t)nm);
  kgrows *kr = spc_malloc(sizeof *kr * (size_t)n);
  unsigned char *ld = spc_malloc((size_t)n);
  if (!u || !kr || !ld) {
    spc_free(u);
    spc_free(kr);
    spc_free(ld);
    spc_oom(c->k);
    return 0;
  }
  memset(ld, 0, (size_t)n);
  for (int i = 0; i < nm; i++) u[i] = i;
  for (int a = 0; a < nm && !c->k->rc; a++)
    for (int b = 0; b < a && !c->k->rc; b++) {
      if (uf_find(u, a) == uf_find(u, b)) continue;
      int apart = 0;
      for (int i = 0; i < n && !apart; i++) {
        int x = k->combos[(size_t)a * (size_t)n + (size_t)i], y = k->combos[(size_t)b * (size_t)n + (size_t)i];
        if (x == y) continue;
        if (x >= 0 && y >= 0) {
          apart = pair_apart(c, x, y);
          continue;
        }
        if (!ld[i]) kgrows_load(c, tconds[i], &kr[i]), ld[i] = 1;
        apart = kg_apart(c, &kr[i], x < 0 ? y : x);
      }
      if (!apart) uf_join(u, a, b);
    }
  for (int i = 0; i < n; i++)
    if (ld[i]) kgrows_free(&kr[i]);
  spc_free(kr);
  spc_free(ld);
  if (c->k->rc) {
    spc_free(u);
    return 0;
  }
  for (int i = 0; i < nm; i++) u[i] = uf_find(u, i);
  return u;
}

static void kj_prefetch(spr *c, kjctx *k) {
  const char *src[64], *ex[64][32];
  int ns = 0, nex[64];
  for (int i = 0; i < k->n; i++)
    for (int m = 0; m < k->ncand[i]; m++) {
      int y = k->cand[i][m];
      if (y < 0) continue;
      const spr_assert *as = &c->env->a[y];
      int si = 0;
      while (si < ns && src[si] != as->src && strcmp(src[si], as->src)) si++;
      if (si == ns) {
        if (ns == 64) continue;
        src[ns] = as->src, nex[ns++] = 0;
      }
      for (int p = 0; p < 3; p++) {
        if (k->vid[i * 3 + p] < 0) continue;
        const spr_tm *t = &as->t[p];
        tpat *P = kj_pat(c, y, p);
        int nn = P ? P->ns : t->kind == SPR_TM_COLUMN && t->type == SPR_TT_LITERAL && !t->k ? 1 : 0;
        for (int q = 0; q < nn && nex[si] < 32; q++) {
          const char *e = P ? P->expr[q] : t->v;
          int dup = 0;
          for (int j = 0; j < nex[si] && !dup; j++) dup = !strcmp(ex[si][j], e);
          if (!dup && !kj_known(c, src[si], e)) ex[si][nex[si]++] = e;
        }
      }
    }
  for (int si = 0; si < ns && !c->k->rc; si++) kj_types(c, src[si], ex[si], nex[si]);
}

static int kj_unique(spr *c, int x) {
  tpat *P = kj_pat(c, x, 0);
  if (!P) return 0;
  spc_sb *l = spc_sb_new();
  for (int q = 0; q < P->ns; q++) spc_sb_appendf(l, "%s(%s)", q ? ", " : "", P->expr[q]);
  char *raw = spc_fin(c->k, l);
  int v = raw ? kj_probe(c, x, raw, 2) : -1;
  spc_free(raw);
  return v == 1;
}

static void kj_mcols(spr *c, spc_sb *b, int y, int e) {
  const spr_assert *as = &c->env->a[y];
  for (int p = 0; p < 3; p++) {
    spc_sb_appendall(b, ", ");
    tm_key(b, &as->t[p]);
    spc_sb_appendf(b, " AS i%d%sk, ", e, POS[p]);
    tm_val(b, &as->t[p], c->env->base, gen_sfx(c));
    spc_sb_appendf(b, " AS i%d%sv", e, POS[p]);
  }
  for (int p = 0; p < 3; p++) {
    tpat *P = kj_pat(c, y, p);
    for (int q = 0; P && q < P->ns; q++) spc_sb_appendf(b, ", (%s) AS i%dx%s%d", P->expr[q], e, POS[p], q);
    if (as->t[p].kind == SPR_TM_COLUMN) spc_sb_appendf(b, ", (%s) AS i%dx%sc", as->t[p].v, e, POS[p]);
  }
}

static spc_rel *c_bgp_key(spr *c, alg *x, atom *at, int *declined) {
  *declined = 1;
  int n = x->nx, na = c->env->na;
  if (n < 1 || c->k->nokj > 1 || c->k->ex || c->k->nfrom || c->k->nnamed || c->env->owl2ql || c->k->rc) return 0;
  kjctx k;
  memset(&k, 0, sizeof k);
  k.c = c, k.at = at, k.n = n;
  spc_rel *r = 0;
  char **tconds = 0;
  k.vid = spc_malloc(sizeof *k.vid * (size_t)n * 3);
  k.cand = spc_malloc(sizeof *k.cand * (size_t)n);
  k.ncand = spc_malloc(sizeof *k.ncand * (size_t)n);
  k.ord = spc_malloc(sizeof *k.ord * (size_t)n);
  k.pick = spc_malloc(sizeof *k.pick * (size_t)n);
  tconds = spc_malloc(sizeof *tconds * (size_t)n);
  if (!k.vid || !k.cand || !k.ncand || !k.ord || !k.pick || !tconds) {
    spc_oom(c->k);
    goto done;
  }
  memset(k.cand, 0, sizeof *k.cand * (size_t)n);
  memset(tconds, 0, sizeof *tconds * (size_t)n);
  for (int i = 0; i < n; i++)
    for (int p = 0; p < 3; p++) {
      sp_node *v = at[i].t[p];
      k.vid[i * 3 + p] = is_qvar(v) ? spc_var_id(c->k, v) : -1;
    }
  for (int i = 0; i < n && !c->k->rc; i++) {
    if (!(k.cand[i] = spc_malloc(sizeof **k.cand * (size_t)(na + 1)))) {
      spc_oom(c->k);
      goto done;
    }
    k.ncand[i] = 0;
    spc_sb *w = spc_sb_new();
    if (!atom_conds(c, w, &at[i], 0)) {
      spc_free(spc_fin(c->k, w));
      goto done;
    }
    if (!(tconds[i] = spc_fin(c->k, w))) {
      spc_oom(c->k);
      goto done;
    }
    char *ex = spc_mprintf("EXISTS (SELECT 1 FROM %s WHERE %s)", c->env->triples, tconds[i]);
    if (!ex) {
      spc_oom(c->k);
      goto done;
    }
    int live = kg_eval(c, ex);
    spc_free(ex);
    if (live) k.cand[i][k.ncand[i]++] = -1;
    for (int y = 0; y < na; y++) {
      int s = arm_skip(c, &at[i], &c->env->a[y]);
      if (s < 0) goto done;
      if (s || (at[i].gd && at[i].gd[y] && !strcmp(at[i].gd[y], "0"))) continue;
      if (c->env->a[y].t[3].kind != SPR_TM_NONE) goto done;
      k.cand[i][k.ncand[i]++] = y;
    }
  }
  kj_prefetch(c, &k);
  if (c->k->rc || !kj_order(&k)) goto done;
  kj_dfs(&k, 0);
  if (c->k->rc || k.over || !kj_prune(&k, tconds)) goto done;
  for (int m = 0; m < k.ncombo; m++)
    if (kj_sj(c, &k, k.combos + (size_t)m * (size_t)n)) goto done;
  *declined = 0;
  r = spc_rel_new(c->k);
  if (!r) goto done;
  for (int i = 0; i < n; i++) {
    check_note(c, &at[i], 0, 0);
    for (int p = 0; p < 3; p++)
      if (k.vid[i * 3 + p] >= 0 && spc_rel_find(r, k.vid[i * 3 + p]) < 0) spc_rel_add(c->k, r, k.vid[i * 3 + p], 0);
  }
  spc_sb *ob = spc_sb_new();
  char **cb = k.ncombo ? spc_malloc(sizeof *cb * (size_t)k.ncombo) : 0;
  if (k.ncombo && !cb) spc_oom(c->k);
  for (int m = 0; cb && m < k.ncombo; m++) cb[m] = 0;
  if (!k.ncombo) {
    spc_sb_appendall(ob, "SELECT ");
    int first = 1;
    for (int v = 0; v < r->nv; v++) spc_sep(ob, &first), spc_sb_appendf(ob, "NULL AS v%dk, NULL AS v%dv", r->v[v], r->v[v]);
    spc_no_cols(ob, first);
    spc_sb_appendall(ob, " WHERE 0");
  }
  for (int m = 0; cb && m < k.ncombo && !c->k->rc; m++) {
    int *pk = k.combos + (size_t)m * (size_t)n;
    char **kp = spc_malloc(sizeof *kp * (size_t)n);
    int *ld = spc_malloc(sizeof *ld * (size_t)n);
    if (kp) memset(kp, 0, sizeof *kp * (size_t)n);
    for (int i = 0; kp && ld && i < n && !c->k->rc; i++) {
      int y = pk[i], v = k.vid[i * 3];
      ld[i] = -1;
      for (int j = 0; j < i && ld[i] < 0 && y >= 0 && v >= 0 && kj_pat(c, y, 0); j++)
        if (ld[j] < 0 && pk[j] >= 0 && k.vid[j * 3] == v && !strcmp(c->env->a[pk[j]].src, c->env->a[y].src) &&
            kj_keyeq(c, pk[j], 0, y, 0) && kj_unique(c, pk[j]))
          ld[i] = j;
      if (!(kp[i] = ld[i] < 0 ? spc_mprintf("a%d.", i) : spc_mprintf("a%d.i%d", ld[i], i))) spc_oom(c->k);
    }
    if (!kp || !ld || c->k->rc) {
      for (int i = 0; kp && i < n; i++) spc_free(kp[i]);
      spc_free(kp);
      spc_free(ld);
      spc_oom(c->k);
      break;
    }
    c->kjp = kp;
    spc_sb *b = spc_sb_new();
    int first = 1;
    for (int v = 0; v < r->nv; v++) {
      int id = r->v[v], fi = -1, fp = -1;
      for (int i = 0; i < n && fi < 0; i++)
        for (int p = 0; p < 3 && fi < 0; p++)
          if (k.vid[i * 3 + p] == id) fi = i, fp = p;
      spc_sep(b, &first);
      spc_sb_appendf(b, "%s%sk AS v%dk, %s%sv AS v%dv", KA(c, fi), POS[fp], id, KA(c, fi), POS[fp], id);
    }
    spc_no_cols(b, first);
    spc_sb_appendall(b, " FROM ");
    for (int i = 0, fr = 0; i < n; i++) {
      int y = pk[i];
      if (ld[i] >= 0) continue;
      if (fr++) spc_sb_appendall(b, ", ");
      if (y < 0) {
        spc_sb_appendf(b, "(SELECT sk, sv, pk, pv, ok, ov FROM %s WHERE %s) AS a%d", c->env->triples, tconds[i], i);
        continue;
      }
      const spr_assert *as = &c->env->a[y];
      spc_sb_appendall(b, "(SELECT ");
      for (int p = 0; p < 3; p++) {
        if (p) spc_sb_appendall(b, ", ");
        tm_sql(b, &as->t[p], c->env->base, p, gen_sfx(c));
      }
      for (int p = 0; p < 3; p++) {
        tpat *P = kj_pat(c, y, p);
        for (int q = 0; P && q < P->ns; q++) spc_sb_appendf(b, ", (%s) AS x%s%d", P->expr[q], POS[p], q);
        if (as->t[p].kind == SPR_TM_COLUMN) spc_sb_appendf(b, ", (%s) AS x%sc", as->t[p].v, POS[p]);
      }
      for (int e = i + 1; e < n; e++)
        if (ld[e] == i) kj_mcols(c, b, pk[e], e);
      spc_sb_appendf(b, " FROM %s) AS a%d", as->src, i);
    }
    spc_sb_appendall(b, " WHERE 1");
    for (int i = 0; i < n && !c->k->rc; i++) {
      int y = pk[i];
      if (y < 0) continue;
      kj_const_conds(c, b, &at[i], i, y);
      if (at[i].gd && at[i].gd[y] && strcmp(at[i].gd[y], "1")) spc_sb_appendf(b, " AND %s", at[i].gd[y]);
    }
    for (int i = 0; i < n && !c->k->rc; i++)
      for (int p = 0; p < 3; p++) {
        int v = k.vid[i * 3 + p], fi = -1, fp = -1, ki = -1, kp = -1, ci = -1, cp = -1;
        if (v < 0) continue;
        for (int j = 0; j < n && fi < 0; j++)
          for (int q = 0; q < 3 && fi < 0; q++)
            if (k.vid[j * 3 + q] == v) fi = j, fp = q;
        if (fi == i && fp == p) continue;
        for (int j = 0; j < n && ki < 0; j++)
          for (int q = 0; q < 3 && ki < 0; q++)
            if (k.vid[j * 3 + q] == v && kj_occ_before(j, q, i, p) && pk[j] >= 0 && pk[i] >= 0 && kj_keyeq(c, pk[j], q, pk[i], p)) ki = j, kp = q;
        for (int j = 0; j < n && ki < 0 && ci < 0; j++)
          for (int q = 0; q < 3 && ci < 0; q++)
            if (k.vid[j * 3 + q] == v && kj_occ_before(j, q, i, p) && pk[j] >= 0 && pk[i] >= 0 && kj_coleq(c, pk[j], q, pk[i], p)) ci = j, cp = q;
        if (ki >= 0) {
          tpat *P = kj_pat(c, pk[i], p);
          for (int s = 0; P && s < P->ns; s++) spc_sb_appendf(b, " AND %sx%s%d = %sx%s%d COLLATE BINARY", KA(c, ki), POS[kp], s, KA(c, i), POS[p], s);
        } else if (ci >= 0) {
          spc_sb_appendf(b, " AND %sx%sc = %sx%sc COLLATE BINARY", KA(c, ci), POS[cp], KA(c, i), POS[p]);
        } else {
          spc_sb_appendf(b, " AND %s%sk = %s%sk AND %s%sv = %s%sv", KA(c, fi), POS[fp], KA(c, i), POS[p], KA(c, fi), POS[fp], KA(c, i), POS[p]);
        }
      }
    if (c->k->push.target == x->src && c->k->push.n) {
      spc_scope sc = {0};
      for (int v = 0; v < r->nv; v++) {
        int id = r->v[v], fi = -1, fp = -1;
        for (int i = 0; i < n && fi < 0; i++)
          for (int p = 0; p < 3 && fi < 0; p++)
            if (k.vid[i * 3 + p] == id) fi = i, fp = p;
        scope_put2(c, &sc, id, spc_mprintf("%s%sk", KA(c, fi), POS[fp]), spc_mprintf("%s%sv", KA(c, fi), POS[fp]), 0);
      }
      unsigned char *exact = spc_malloc((size_t)c->k->push.n);
      if (!exact) spc_oom(c->k);
      for (int f = 0; exact && f < c->k->push.n; f++) {
        const sp_node *ev = 0, *cs[16];
        int nc = 0, eq = eq_consts(c->k->push.f[f], &ev, cs, &nc, 16), neg = has_neg(c->k->push.f[f]);
        if (!neg) kj_like_raw(c, b, &k, pk, c->k->push.f[f]);
        if (!neg) kj_iri_raw(c, b, &k, pk, c->k->push.f[f]);
        exact[f] = eq && !neg && kj_eq_raw(c, b, &k, pk, spc_var_id(c->k, ev), cs, nc);
      }
      for (int f = 0; exact && f < c->k->push.n; f++) {
        if (exact[f]) continue;
        const sp_node *ev = 0, *cs[16];
        int nc = 0, eq = eq_consts(c->k->push.f[f], &ev, cs, &nc, 16), neg = has_neg(c->k->push.f[f]);
        if (neg) spc_sb_appendall(b, " AND vkg_ebv(");
        else spc_sb_appendall(b, " AND likelihood(vkg_ebv(");
        c->k->d->expr(c->k, b, c->k->push.f[f], &sc);
        spc_sb_appendf(b, neg ? ") = 1" : ") = 1, %s)", eq ? "0.001" : "0.05");
      }
      spc_free(exact);
      spc_scope_free(&sc);
    }
    for (int i = 0; i < n && !c->k->rc; i++)
      for (int p = 0; p < 3 && pk[i] >= 0; p++) {
        int v = k.vid[i * 3 + p], joined = 0;
        for (int j = 0; v >= 0 && j < n && !joined; j++)
          for (int q = 0; q < 3 && !joined; q++)
            if (k.vid[j * 3 + q] == v && kj_occ_before(j, q, i, p)) joined = 1;
        if (!joined && c->env->a[pk[i]].t[p].kind != SPR_TM_CONST) spc_sb_appendf(b, " AND %s%sv IS NOT NULL", KA(c, i), POS[p]);
      }
    for (int v = 0; v < r->nv && !c->k->rc; v++) {
      int done = 0;
      for (int i = 0; i < n && !done; i++)
        for (int p = 0; p < 3 && !done; p++)
          if (k.vid[i * 3 + p] == r->v[v] && pk[i] >= 0 && kj_pat(c, pk[i], p)) {
            int before = c->nkm;
            kj_mark(c, b, r->v[v], i, pk[i], p);
            done = c->nkm > before;
          }
      for (int i = 0; i < n && !done; i++)
        for (int p = 0; p < 3 && !done; p++)
          if (k.vid[i * 3 + p] == r->v[v] && pk[i] >= 0) {
            int before = c->nkm;
            kj_mark_lit(c, b, r->v[v], i, pk[i], p);
            done = c->nkm > before;
          }
    }
    cb[m] = spc_fin(c->k, b);
    c->kjp = 0;
    for (int i = 0; i < n; i++) spc_free(kp[i]);
    spc_free(kp);
    spc_free(ld);
  }
  int *grp = cb && k.ncombo > 1 && !c->k->rc ? kj_groups(c, &k, tconds) : 0;
  for (int m = 0, out = 0; cb && m < k.ncombo && !c->k->rc; m++) {
    if (!grp) {
      spc_sb_appendf(ob, "%s%s", m ? " UNION SELECT " : k.ncombo == 1 ? "SELECT DISTINCT " : "SELECT ", cb[m]);
      continue;
    }
    if (grp[m] != m) continue;
    int cnt = 0;
    for (int j = m; j < k.ncombo; j++) cnt += grp[j] == m;
    spc_sb_appendall(ob, out++ ? " UNION ALL " : "");
    if (cnt == 1) {
      spc_sb_appendf(ob, "SELECT DISTINCT %s", cb[m]);
      continue;
    }
    spc_sb_appendall(ob, "SELECT * FROM (");
    for (int j = m, w = 0; j < k.ncombo; j++)
      if (grp[j] == m) spc_sb_appendf(ob, "%sSELECT %s", w++ ? " UNION " : "", cb[j]);
    spc_sb_appendall(ob, ")");
  }
  spc_free(grp);
  for (int m = 0; cb && m < k.ncombo; m++) spc_free(cb[m]);
  spc_free(cb);
  if (c->k->push.target == x->src && k.ncombo) c->k->push.used = c->k->push.n;
  r = spc_rel_done(c->k, r, ob);
  if (r) r->kj = 1;
done:
  for (int i = 0; k.cand && i < n; i++) spc_free(k.cand[i]);
  for (int i = 0; tconds && i < n; i++) spc_free(tconds[i]);
  spc_free(tconds);
  spc_free(k.vid);
  spc_free(k.cand);
  spc_free(k.ncand);
  spc_free(k.ord);
  spc_free(k.pick);
  spc_free(k.combos);
  spc_free(k.mk);
  spc_free(k.mv);
  if (c->k->rc) {
    spc_rel_free(r);
    *declined = 0;
    return 0;
  }
  return r;
}

static void atoms_free(spr *c, atom *at, int n) {
  for (int i = 0; at && i < n; i++) {
    for (int k = 0; at[i].gd && k < c->env->na; k++) spc_free(at[i].gd[k]);
    spc_free(at[i].gd);
  }
  spc_free(at);
}

static spc_rel *c_bgp_raw(spr *c, alg *x, const sp_node *g) {
  atom *at = spc_malloc(sizeof *at * (size_t)x->nx + 1);
  if (!at) {
    spc_oom(c->k);
    return 0;
  }
  for (int i = 0; i < x->nx; i++) at[i] = (atom){{x->x[i]->kids[0], x->x[i]->kids[1], x->x[i]->kids[2]}, g, 0, 0, 0};
  arm_guards(c, at, x->nx);
  if (!g && !c->k->rc) {
    int declined;
    spc_rel *kr = c_bgp_key(c, x, at, &declined);
    if (!declined || c->k->rc) {
      atoms_free(c, at, x->nx);
      if (kr) c->kjused = 1;
      return kr;
    }
  }
  spc_rel *r = spc_rel_new(c->k);
  if (!r) {
    atoms_free(c, at, x->nx);
    return 0;
  }
  r->g = g != 0;
  int *occ = spc_malloc(sizeof *occ * (size_t)x->nx * 6 + 1);
  if (!occ) {
    spc_rel_free(r);
    atoms_free(c, at, x->nx);
    spc_oom(c->k);
    return 0;
  }
  int *all = occ + x->nx * 3;
  for (int i = 0; i < x->nx * 6; i++) occ[i] = -1;
  spc_sb *w = spc_sb_new();
  spc_sb_appendall(w, " WHERE 1");
  for (int i = 0; i < x->nx && !c->k->rc; i++)
    for (int p = 0; p < 3; p++) {
      sp_node *n = x->x[i]->kids[p];
      if (n->type != SP_N_VAR && n->type != SP_N_BNODE) continue;
      int id = spc_var_id(c->k, n);
      if (id < 0) break;
      int f = spc_rel_find(r, id);
      all[i * 3 + p] = id;
      if (f < 0) {
        spc_rel_add(c->k, r, id, 0);
        occ[i * 3 + p] = id;
        char kc[32], vc[32];
        snprintf(kc, sizeof kc, "a%d.%sk", i, POS[p]);
        snprintf(vc, sizeof vc, "a%d.%sv", i, POS[p]);
        corr2(c, w, id, kc, vc, 0);
        continue;
      }
      for (int j = 0; j <= i; j++)
        for (int q = 0; q < 3 && (j < i || q < p); q++)
          if (all[j * 3 + q] == id)
            spc_sb_appendf(w, " AND a%d.%sk = a%d.%sk AND a%d.%sv = a%d.%sv", j, POS[q], i, POS[p], j, POS[q], i, POS[p]);
    }
  if (g)
    for (int i = 1; i < x->nx; i++) spc_sb_appendf(w, " AND a0.gv = a%d.gv", i);
  spc_sb *b = spc_sb_new();
  spc_sb_appendall(b, "SELECT ");
  int first = 1;
  if (g) spc_sep(b, &first), spc_sb_appendall(b, "a0.gv AS gv_");
  for (int i = 0; i < x->nx; i++)
    for (int p = 0; p < 3; p++)
      if (occ[i * 3 + p] >= 0) {
        int id = occ[i * 3 + p];
        spc_sep(b, &first);
        spc_sb_appendf(b, "a%d.%sk AS v%dk, a%d.%sv AS v%dv", i, POS[p], id, i, POS[p], id);
      }
  spc_no_cols(b, first);
  spc_sb_appendall(b, " FROM ");
  for (int i = 0; i < x->nx && !c->k->rc; i++) {
    atom *a = &at[i];
    check_note(c, a, 0, 0);
    spc_sb_appendall(b, i ? ", " : "");
    if (c->k->ex) {
      spc_sb *t = spc_sb_new();
      atom_sql(c, t, a);
      spc_src_ref(c->k, b, spc_fin(c->k, t));
    } else {
      spc_sb_appendall(b, "(");
      atom_sql(c, b, a);
      spc_sb_appendall(b, ")");
    }
    spc_sb_appendf(b, " AS a%d", i);
  }
  atoms_free(c, at, x->nx);
  spc_free(occ);
  char *ws = spc_fin(c->k, w);
  if (!ws) spc_oom(c->k);
  else spc_sb_appendall(b, ws);
  spc_free(ws);
  return spc_rel_done(c->k, r, b);
}


static char *kj_subst(spr *c, const char *sql, const spc_rel *a, const char *jn) {
  spc_sb *o = spc_sb_new();
  int hit = 0;
  for (const char *p = sql; *p;) {
    if (*p != '\x01') {
      const char *e = strchr(p, '\x01');
      int len = e ? (int)(e - p) : (int)strlen(p);
      spc_sb_append(o, p, len);
      p += len;
      continue;
    }
    int m = atoi(p + 1);
    const char *e = strchr(p, '\x02');
    p = e ? e + 1 : p + strlen(p);
    if (m < 0 || m >= c->nkm) continue;
    const kjmark *k = &c->km[m];
    int j = spc_rel_find(a, k->var);
    if (j < 0 || a->m[j]) continue;
    spc_sb_appendf(o, " AND %s IN (SELECT ", k->lhs);
    for (int q = 0; q < k->ns; q++) {
      if (k->ty[q] == 3) spc_sb_appendf(o, "CASE WHEN %s.v%dk = %d THEN %s.v%dv END", jn, k->var, SPD_K_STRING, jn, k->var);
      else spc_sb_appendf(o, "%svkg_tpl_key(%s.v%dk, %s.v%dv, ?%d, %d, %d)", q ? ", " : "", jn, k->var, jn, k->var, k->spec, q, k->ty[q]);
    }
    spc_sb_appendf(o, " FROM %s)", jn);
    hit = 1;
  }
  char *r = spc_fin(c->k, o);
  if (!hit) {
    spc_free(r);
    return 0;
  }
  if (!r) spc_oom(c->k);
  return r;
}

static void nps_owl(spr *c, spc_sb *b, sp_node **iris, int n, const sp_node *ss, const sp_node *so, const sp_node *g, int inv) {
  static sp_node top = {.type = SP_N_IRI, .s = (char *)OWL_NS "topObjectProperty", .sn = (int)sizeof(OWL_NS "topObjectProperty") - 1};
  const sp_node *s0 = inv ? so : ss, *o0 = inv ? ss : so;
  spc_sb_appendf(b, inv ? "SELECT DISTINCT ok AS sk, ov AS sv, sk AS ok, sv AS ov, gv FROM (SELECT 0 AS sk, '' AS sv, 0 AS ok, '' AS ov, '' AS gv WHERE 0"
                             : "SELECT DISTINCT sk, sv, ok, ov, gv FROM (SELECT 0 AS sk, '' AS sv, 0 AS ok, '' AS ov, '' AS gv WHERE 0");
  for (int i = -1; i < c->env->ndecl && !c->k->rc; i++) {
    sp_node *pn = &top;
    if (i >= 0) {
      const spr_decl *d = &c->env->decl[i];
      if (!(d->k & SPR_D_OBJP)) continue;
      sp_node dn = {.type = SP_N_IRI, .s = d->iri, .sn = d->n};
      if (iri_is(&dn, OWL_NS "topObjectProperty") || iri_is(&dn, OWL_NS "bottomObjectProperty")) continue;
      if (!(pn = spc_tmp_node(c->k, SP_N_IRI, 0, d->iri))) return;
    }
    int skip = 0;
    for (int j = 0; j < n && !skip; j++) skip = iris[j]->sn == pn->sn && !memcmp(iris[j]->s, pn->s, (size_t)pn->sn);
    if (skip) continue;
    atom a = {{s0 ? (sp_node *)s0 : &V_S, pn, o0 ? (sp_node *)o0 : &V_O}, g, 0, 0, 0};
    atom na = {{&V_S, pn, &V_O}, g, 0, 0, 0};
    check_note(c, c->k->rep ? &na : &a, 0, 0);
    spc_sb_appendall(b, " UNION ALL SELECT sk, sv, ok, ov, gv FROM (");
    atom_sql(c, b, &a);
    spc_sb_appendall(b, ")");
  }
  spc_sb_appendall(b, ")");
}

static void nps_sql(spr *c, spc_sb *b, sp_node **iris, int n, const sp_node *ss, const sp_node *so, const sp_node *g, int inv) {
  if (c->env->owl2ql) {
    nps_owl(c, b, iris, n, ss, so, g, inv);
    return;
  }
  atom a = {{inv ? (sp_node *)(so ? so : &V_S) : (sp_node *)(ss ? ss : &V_S), &V_P, inv ? (sp_node *)(ss ? ss : &V_O) : (sp_node *)(so ? so : &V_O)}, g, 0, 0, 0};
  atom na = {{&V_S, &V_P, &V_O}, g, 0, 0, 0};
  check_note(c, c->k->rep ? &na : &a, iris, n);
  spc_sb_appendf(b, inv ? "SELECT DISTINCT ok AS sk, ov AS sv, sk AS ok, sv AS ov, gv FROM (" : "SELECT DISTINCT sk, sv, ok, ov, gv FROM (");
  atom_sql(c, b, &a);
  spc_sb_appendall(b, ") WHERE pv NOT IN (");
  for (int i = 0; i < n; i++) spc_sb_appendf(b, "%s?%d", i ? ", " : "", spc_param(c->k, iris[i]->s, iris[i]->sn));
  spc_sb_appendall(b, ")");
}

enum { PK_IND = 1, PK_LIT = 2, PK_CLS = 4 };

static const char *pk_name(int k) {
  static const char *const n[] = {"nothing", "an individual", "a literal", "an individual or a literal", "a class", "an individual or a class",
                                  "a literal or a class", "any term"};
  return n[k & 7];
}

static int path_kinds(spr *c, const sp_node *p, int *sk, int *ok) {
  if (c->k->rc) return 0;
  switch (p->type) {
  case SP_N_IRI:
    if (iri_is(p, RDFNS "type")) {
      *sk = PK_IND, *ok = PK_CLS;
      return 1;
    }
    if (!owl_const(c, p, Q_PROP, "a property path link")) return 0;
    *sk = PK_IND, *ok = const_kind(c, p) & Q_OBJP ? PK_IND : PK_LIT;
    return 1;
  case SP_N_PATH_INV:
    return path_kinds(c, p->kids[0], ok, sk);
  case SP_N_PATH_SEQ:
  case SP_N_PATH_ALT: {
    int a, b, pb = 0;
    for (int i = 0; i < p->nkids; i++) {
      if (!path_kinds(c, p->kids[i], &a, &b)) return 0;
      if (!i) *sk = a;
      else if (p->type == SP_N_PATH_ALT) *sk |= a, b |= pb;
      else if (!(a & pb))
        return spc_error(c->k, spc_mprintf("unsupported: owl2ql query: a property path sequence joins %s to %s, so its intermediate node "
                                        "has no legal typing (SPARQL 1.1 Entailment Regimes \xC2\xA7" "7.1.3, \xC2\xA7" "7.2 C3; PLAN "
                                        "\xC2\xA7" "10.5)", pk_name(pb), pk_name(a)));
      pb = b;
    }
    *ok = pb;
    return 1;
  }
  case SP_N_PATH_ZOO:
  case SP_N_PATH_ZOM:
  case SP_N_PATH_OOM: {
    int a, b;
    if (!path_kinds(c, p->kids[0], &a, &b)) return 0;
    if (p->type == SP_N_PATH_OOM) *sk = a, *ok = b;
    else *sk = *ok = a | b;
    return 1;
  }
  case SP_N_PATH_NPS:
    *sk = *ok = PK_IND;
    return 1;
  }
  return spc_error(c->k, spc_mprintf("internal: unexpected path node %d", p->type));
}

static int path_end(spr *c, const sp_node *n, int k, const char *what) {
  if (n->type == SP_N_BNODE)
    return spc_error(c->k, spc_mprintf("not implemented: owl2ql query: a blank node at the %s of a property path could denote an "
                                    "anonymous individual, which needs tree-witness rewriting through the path (SPARQL 1.1 Entailment "
                                    "Regimes \xC2\xA7" "7.2; PLAN \xC2\xA7" "9 phase 6)", what));
  if (n->type == SP_N_VAR) return 1;
  if (n->type == SP_N_LIT ? !(k & PK_LIT) : !(k & (PK_IND | PK_CLS)))
    return spc_error(c->k, spc_mprintf("unsupported: owl2ql query: %s is at the %s of a property path whose %s is %s (SPARQL 1.1 "
                                    "Entailment Regimes \xC2\xA7" "7.2 C3, Appendix B)", n->type == SP_N_LIT ? "a literal" : "an IRI",
                                    what, what, pk_name(k)));
  if (k == PK_CLS) return owl_const(c, n, Q_CLASS, "a class");
  return 1;
}

static int owl_path(spr *c, const sp_node *s, const sp_node *p, const sp_node *o) {
  int sk, ok;
  if (!path_kinds(c, p, &sk, &ok) || !path_end(c, s, sk, "start") || !path_end(c, o, ok, "end")) return 0;
  if (s->type == SP_N_VAR && same_var(s, o) && !(sk & ok))
    return spc_error(c->k, spc_mprintf("unsupported: owl2ql query: ?%.*s used as both %s and %s (SPARQL 1.1 Entailment Regimes \xC2\xA7"
                                    "7.1.3, \xC2\xA7" "7.2 C3; PLAN \xC2\xA7" "10.5)", s->sn, s->s, pk_name(sk), pk_name(ok)));
  return 1;
}

static int path_const(spr *c, const sp_node *n, long long *k, int *idx) {
  if (!const_k(c, n, k)) return 0;
  const char *cv = n->s;
  int cn = n->sn;
  char *own = 0;
  if (c->env->owl2ql && is_literal(*k)) {
    spr_term t = {*k, 0, 0, n->s, n->sn}, ct;
    if (*k & SPR_K_HASHED) t.t = H(c)->type_name(H(c)->conn, *k, &t.tn);
    int rc = H(c)->owl_canon(&t, &ct, &own);
    if (rc < 0) return spc_oom(c->k);
    if (rc == 1) {
      if ((ct.k & SPR_K_HASHED) && ct.t && H(c)->type_note(H(c)->conn, ct.k, ct.t, ct.tn) == SPC_NOMEM) {
        spc_free(own);
        return spc_oom(c->k);
      }
      *k = ct.k, cv = ct.v, cn = ct.vn;
    }
  }
  *idx = spc_param(c->k, cv, cn);
  spc_free(own);
  return *idx != 0;
}


static void describe_sql(spr *c, spc_sb *b, const char *sol, const spc_rel *r, const int *ids, int nids, const sp_node *d) {
  atom a = {{&V_S, &V_P, &V_O}, 0, 0, 1, 0};
  check_note(c, &a, 0, 0);
  spc_sb_appendf(b, "WITH RECURSIVE sol AS (%s), dg AS MATERIALIZED (", sol);
  atom_sql(c, b, &a);
  spc_sb_appendall(b, "), res(k, v) AS (SELECT NULL, NULL WHERE 0");
  for (int i = 0; d && i < d->nkids; i++)
    if (d->kids[i]->type == SP_N_IRI) spc_sb_appendf(b, " UNION SELECT %d, ?%d", SPD_K_IRI, spc_param(c->k, d->kids[i]->s, d->kids[i]->sn));
  for (int i = 0; i < nids; i++)
    if (spc_rel_find(r, ids[i]) >= 0) spc_sb_appendf(b, " UNION SELECT v%dk, v%dv FROM sol", ids[i], ids[i]);
  spc_sb_appendf(b,
                      "), cbd(k, v) AS (SELECT k, v FROM res WHERE k IN (%d, %d) UNION SELECT t.ok, t.ov FROM cbd JOIN dg AS t ON t.sk = cbd.k "
                      "AND t.sv = cbd.v WHERE t.ok = %d UNION SELECT rs.sk, rs.sv FROM cbd JOIN dg AS t ON t.sk = cbd.k AND t.sv = cbd.v "
                      "JOIN dg AS rs ON rs.pk = 1 AND rs.pv = '" RDFNS "subject' AND rs.ok = t.sk AND rs.ov = t.sv "
                      "JOIN dg AS rp ON rp.sk = rs.sk AND rp.sv = rs.sv AND rp.pk = 1 AND rp.pv = '" RDFNS "predicate' AND rp.ok = t.pk AND rp.ov = t.pv "
                      "JOIN dg AS ro ON ro.sk = rs.sk AND ro.sv = rs.sv AND ro.pk = 1 AND ro.pv = '" RDFNS "object' AND ro.ok = t.ok AND ro.ov = t.ov "
                      "JOIN dg AS rt ON rt.sk = rs.sk AND rt.sv = rs.sv AND rt.pk = 1 AND rt.pv = '" RDFNS "type' AND rt.ok = 1 AND rt.ov = '" RDFNS "Statement' "
                      ") SELECT DISTINCT t.sk, t.sv, t.pk, t.pv, t.ok, t.ov FROM dg AS t JOIN cbd ON t.sk = cbd.k AND t.sv = cbd.v",
                      SPD_K_IRI, SPD_K_BNODE, SPD_K_BNODE);
}

static char *inline_params(spr *c, const char *s, int from) {
  spc_sb *b = spc_sb_new();
  for (const char *p = s; *p;) {
    if (*p == '\'' || *p == '"') {
      char q = *p;
      const char *e = p + 1;
      while (*e && !(*e == q && e[1] != q)) e += *e == q ? 2 : 1;
      if (*e) e++;
      spc_sb_append(b, p, (int)(e - p));
      p = e;
    } else if (*p == '?' && p[1] >= '0' && p[1] <= '9') {
      int n = 0;
      for (p++; *p >= '0' && *p <= '9'; p++) n = n * 10 + (*p - '0');
      if (n > from && n <= c->k->np) hex_lit(b, c->k->params[n - 1], c->k->paramn[n - 1]);
      else spc_sb_appendf(b, "?%d", n);
    } else {
      spc_sb_appendchar(b, 1, *p++);
    }
  }
  char *r = spc_fin(c->k, b);
  if (!r) spc_oom(c->k);
  return r;
}

static void member_sql(spr *c, spc_sb *b, const spr_cons *m, const sp_node *g) {
  static sp_node ty = {.type = SP_N_IRI, .s = (char *)RDFNS "type", .sn = (int)sizeof(RDFNS "type") - 1};
  sp_node t = {.type = SP_N_IRI, .s = m->b, .sn = (int)strlen(m->b)};
  int form = m->inv & 7;
  atom a = {{&V_S, form == SPR_CM_CLASS ? &ty : &t, form == SPR_CM_CLASS ? &t : &V_O}, g, 0, 1, 0};
  spc_sb_appendf(b, "SELECT %s FROM (", form == SPR_CM_OBJ ? "ok AS sk, ov AS sv, gk, gv" : "sk, sv, gk, gv");
  atom_sql(c, b, &a);
  spc_sb_appendall(b, ")");
  if (form == SPR_CM_DATAQ) spc_sb_appendf(b, " WHERE ok > %d AND vkg_owl_in(vkg_term(ok, ov), %d)", SPD_K_BNODE, m->inv >> 4);
}

static void cons_arm(spc_sb *b, int *n, const char *what, const char *src, const char *col) {
  if ((*n)++) spc_sb_appendall(b, " UNION ALL ");
  spc_sb_appendall(b, "SELECT * FROM (SELECT vkg_inconsistent(");
  spc_lit(b, what);
  spc_sb_appendf(b, ", %s), NULL, NULL, NULL, NULL FROM %s LIMIT 1)", col, src);
}

static char *consistency_sql(spr *c) {
  static sp_node vg = {.type = SP_N_VAR, .s = "~g", .sn = 2};
  static sp_node ty = {.type = SP_N_IRI, .s = (char *)RDFNS "type", .sn = (int)sizeof(RDFNS "type") - 1};
  static sp_node no = {.type = SP_N_IRI, .s = (char *)OWL_NS "Nothing", .sn = (int)sizeof(OWL_NS "Nothing") - 1};
  int named = c->k->nnamed > 0 || c->env->all_graphs;
  for (int i = 0; i < c->nchk && !named; i++) named = c->chk[i].g != 0;
  int from = c->k->np, narms = 0;
  spc_sb *b = spc_sb_new();
  const spr_cons *k = c->env->cons;
  for (int gi = 0; gi < 1 + named && !c->k->rc; gi++) {
    const sp_node *g = gi ? &vg : 0;
    for (int i = 0; i < c->env->ncons && !c->k->rc;) {
      spc_sb *s = spc_sb_new();
      const char *col = "x.sv";
      char *what = 0;
      int j = i + 1;
      if (k[i].kind == SPR_CONS_NOTHING) {
        atom a = {{&V_S, &ty, &no}, g, 0, 1, 0};
        spc_sb_appendall(s, "(");
        atom_sql(c, s, &a);
        spc_sb_appendall(s, ") AS x");
        what = spc_mprintf("is an instance of owl:Nothing or of an unsatisfiable class or property");
      } else if (k[i].kind == SPR_CONS_MEMBER) {
        while (j < c->env->ncons && k[j].kind == SPR_CONS_MEMBER && !strcmp(k[j].a, k[i].a)) j++;
        const char *desc = "two disjoint classes";
        for (int d = 0; d < c->env->ncons; d++)
          if (k[d].kind == SPR_CONS_DISJOINT && !strcmp(k[d].a, k[i].a)) desc = k[d].b;
        int has[2] = {0, 0};
        for (int side = 0; side < 2; side++) {
          spc_sb_appendall(s, side ? ", (" : "(");
          for (int m = i; m < j; m++) {
            if ((k[m].inv >> 3 & 1) != side) continue;
            if (has[side]++) spc_sb_appendall(s, " UNION ");
            member_sql(c, s, &k[m], g);
          }
          if (!has[side]) spc_sb_appendall(s, "SELECT NULL AS sk, NULL AS sv, NULL AS gk, NULL AS gv WHERE 0");
          spc_sb_appendf(s, ") AS %s", side ? "y" : "x");
        }
        spc_sb_appendall(s, " WHERE x.sk = y.sk AND x.sv = y.sv AND x.gk = y.gk AND x.gv = y.gv");
        what = spc_mprintf("is an instance of the disjoint %s", desc);
      } else if (k[i].kind == SPR_CONS_ROLES || k[i].kind == SPR_CONS_DATA) {
        sp_node p = {.type = SP_N_IRI, .s = k[i].a, .sn = (int)strlen(k[i].a)}, q = {.type = SP_N_IRI, .s = k[i].b, .sn = (int)strlen(k[i].b)};
        atom a = {{&V_S, &p, &V_O}, g, 0, 1, 0}, d = {{&V_S, &q, &V_O}, g, 0, 1, 0};
        spc_sb_appendall(s, "(");
        atom_sql(c, s, &a);
        spc_sb_appendall(s, ") AS x, (");
        atom_sql(c, s, &d);
        int xi = k[i].kind == SPR_CONS_ROLES && (k[i].inv & 1), yi = k[i].kind == SPR_CONS_ROLES && (k[i].inv & 2);
        const char *xs = xi ? "o" : "s", *xo = xi ? "s" : "o", *ys = yi ? "o" : "s", *yo = yi ? "s" : "o";
        spc_sb_appendf(s, ") AS y WHERE x.%sk = y.%sk AND x.%sv = y.%sv AND x.%sk = y.%sk AND x.%sv = y.%sv AND x.gk = y.gk AND x.gv = y.gv",
                            xs, ys, xs, ys, xo, yo, xo, yo);
        col = xi ? "x.ov" : "x.sv";
        what = spc_mprintf("is related by the disjoint %s %s%s and %s%s", k[i].kind == SPR_CONS_ROLES ? "object properties" : "data properties",
                               xi ? "inverse of " : "", k[i].a, yi ? "inverse of " : "", k[i].b);
      } else if (k[i].kind == SPR_CONS_RANGE) {
        sp_node p = {.type = SP_N_IRI, .s = k[i].a, .sn = (int)strlen(k[i].a)};
        atom a = {{&V_S, &p, &V_O}, g, 0, 1, 0};
        spc_sb_appendall(s, "(");
        atom_sql(c, s, &a);
        spc_sb_appendf(s, ") AS x WHERE x.ok > %d AND NOT vkg_owl_in(vkg_term(x.ok, x.ov), %d)", SPD_K_BNODE, k[i].inv);
        what = spc_mprintf("has a value of %s outside its range %s", k[i].a, k[i].b);
      } else {
        spc_free(spc_fin(c->k, s));
        i = j;
        continue;
      }
      char *src = spc_fin(c->k, s);
      if (!src || !what) spc_oom(c->k);
      else cons_arm(b, &narms, what, src, col);
      spc_free(src);
      spc_free(what);
      i = j;
    }
  }
  char *r = spc_fin(c->k, b);
  if (!r || c->k->rc || !narms) {
    spc_free(r);
    return 0;
  }
  char *out = inline_params(c, r, from);
  spc_free(r);
  for (int i = from; i < c->k->np; i++) spc_free(c->k->params[i]);
  c->k->np = from;
  return out;
}
static spc_rel *m_bgp(spc *k, const sp_node *bgp, const sp_node *g) {
  spr *c = M(k);
  alg x = {0, 0, bgp};
  if (!(x.x = spc_malloc(sizeof *x.x * (size_t)(bgp->nkids + 1)))) return spc_oom(k), (spc_rel *)0;
  for (int i = 0; i < bgp->nkids; i++) {
    const sp_node *t = bgp->kids[i];
    sp_node *n = spc_tmp_node(k, SP_N_TRIPLE, 3, 0);
    if (!n) break;
    for (int p = 0; p < 3; p++) n->kids[p] = spr_term_node(c, t->kids[p]);
    x.x[x.nx++] = n;
  }
  spc_rel *r = k->rc ? 0 : c_bgp(c, &x, g);
  spc_free(x.x);
  return r;
}

static void m_names(spc *k, spc_sb *b, const sp_node *g) { names_sql(M(k), b, g); }

static void m_pairs(spc *k, spc_sb *b, const sp_node *p, const sp_node *ss, const sp_node *so, const sp_node *g) {
  spr *c = M(k);
  atom a = {{ss ? (sp_node *)ss : &V_S, (sp_node *)p, so ? (sp_node *)so : &V_O}, g, 0, 0, 0};
  atom na = {{&V_S, (sp_node *)p, &V_O}, g, 0, 0, 0};
  check_note(c, k->rep ? &na : &a, 0, 0);
  spc_sb_appendall(b, "SELECT sk, sv, ok, ov, gv FROM (");
  atom_sql(c, b, &a);
  spc_sb_appendf(b, ") AS pr%d", ++k->al);
}

static void m_nodes(spc *k, spc_sb *b, const sp_node *g) {
  spr *c = M(k);
  if (c->env->owl2ql) {
    static sp_node ty = {.type = SP_N_IRI, .s = (char *)RDFNS "type", .sn = (int)sizeof(RDFNS "type") - 1};
    static sp_node th = {.type = SP_N_IRI, .s = (char *)OWL_NS "Thing", .sn = (int)sizeof(OWL_NS "Thing") - 1};
    atom t = {{&V_S, &ty, &th}, g, 0, 0, 0};
    check_note(c, &t, 0, 0);
    spc_sb_appendall(b, "SELECT DISTINCT sk, sv, sk AS ok, sv AS ov, gv FROM (");
    atom_sql(c, b, &t);
    spc_sb_appendf(b, ") AS nd%d", ++k->al);
    return;
  }
  atom a = {{&V_S, &V_P, &V_O}, g, 0, 0, 0};
  check_note(c, &a, 0, 0);
  spc_sb_appendall(b, "SELECT sk, sv, sk AS ok, sv AS ov, gv FROM (");
  atom_sql(c, b, &a);
  spc_sb_appendf(b, ") AS nd%d UNION SELECT ok, ov, ok, ov, gv FROM (", ++k->al);
  atom_sql(c, b, &a);
  spc_sb_appendf(b, ") AS nd%d", ++k->al);
}

static void m_nps(spc *k, spc_sb *b, sp_node **iris, int n, const sp_node *ss, const sp_node *so, const sp_node *g, int inv) {
  nps_sql(M(k), b, iris, n, ss, so, g, inv);
}

static int m_path_check(spc *k, const sp_node *s, const sp_node *p, const sp_node *o) {
  spr *c = M(k);
  if (!c->env->owl2ql) return 1;
  return owl_path(c, spr_term_node(c, s), p, spr_term_node(c, o));
}

static int m_path_const(spc *k, spc_sb *w, const sp_node *n, const char *col) {
  long long kk = 0;
  int idx = 0;
  if (!path_const(M(k), n, &kk, &idx)) return 0;
  spc_sb_appendf(w, " AND %sk = %lld AND %sv = ?%d", col, kk, col, idx);
  return 1;
}

static char *m_join_subst(spc *k, const char *sql, const spc_rel *a, const char *jn) { return kj_subst(M(k), sql, a, jn); }

static int m_bgp_vars(spc *k, const sp_node *bgp) {
  (void)k, (void)bgp;
  return 1;
}

static void m_describe(spc *k, spc_sb *b, const char *sol, const spc_rel *r, const int *ids, int nids, const sp_node *list) {
  describe_sql(M(k), b, sol, r, ids, nids, list);
}

const spc_mapping spr_mapping = {"r2rml", "''", 1, m_bgp, m_names, m_pairs, m_nodes, m_nps, 0, m_path_check, m_path_const,
                                 m_join_subst, m_bgp_vars, m_describe};

spr *spr_new(spc *k, const spr_env *env) {
  spr *c = spc_malloc(sizeof *c);
  if (!c) return 0;
  memset(c, 0, sizeof *c);
  c->k = k;
  c->env = env;
  k->mctx = c;
  k->owl = env->owl2ql;
  return c;
}

void spr_free(spr *c) {
  if (!c) return;
  for (int i = 0; c->tp && i < c->env->na * 3; i++) {
    for (int j = 0; j < c->tp[i].ns; j++) spc_free(c->tp[i].expr[j]);
    spc_free(c->tp[i].expr);
    spc_free(c->tp[i].v);
    spc_free(c->tp[i].ish);
  }
  spc_free(c->tp);
  for (int i = 0; i < c->nish; i++) spc_free(c->ishe[i]);
  spc_free(c->ishs);
  spc_free(c->ishe);
  spc_free(c->ishv);
  spc_free(c->uq);
  for (int i = 0; c->ar && i < c->env->na; i++) kgrows_free(&c->ar[i]);
  spc_free(c->ar);
  spc_free(c->arl);
  for (int i = 0; i < c->nkm; i++) {
    spc_free(c->km[i].lhs);
    spc_free(c->km[i].ty);
  }
  spc_free(c->km);
  for (int i = 0; i < c->nkt; i++) spc_free(c->kte[i]);
  spc_free(c->kts);
  spc_free(c->kte);
  spc_free(c->ktv);
  for (int i = 0; i < c->nchk; i++) spc_free(c->chk[i].excl);
  spc_free(c->chk);
  spc_free(c->ndv);
  spc_free(c->ndk);
  spc_free(c);
}

int spr_datadep(const spr *c) { return c->datadep; }
int spr_kjused(const spr *c) { return c->kjused; }
char *spr_consistency_sql(spr *c) { return consistency_sql(c); }
