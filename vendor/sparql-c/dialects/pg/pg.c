#include "spd_pg.h"

#include <stdio.h>
#include <string.h>

#define XSD "http://www.w3.org/2001/XMLSchema#"
#define RDFNS "http://www.w3.org/1999/02/22-rdf-syntax-ns#"

int spd_pg_lit(const sp_node *n, int *k, const char **dt, const char **lang) {
  if (n->type == SP_N_IRI) {
    *k = 1, *dt = "", *lang = "";
    return 1;
  }
  if (n->type != SP_N_LIT) return 0;
  *k = 3;
  if (n->lang && n->lang[0]) *dt = RDFNS "langString", *lang = n->lang;
  else *dt = n->dt ? n->dt : XSD "string", *lang = "";
  return 1;
}

long long spd_pg_const_id(spc *c, const sp_node *n) {
  int k;
  const char *dt, *lang;
  if (!spd_pg_lit(n, &k, &dt, &lang)) return -1;
  const spd_pg_host *h = c->dctx;
  long long id = h->intern(h->ctx, k, n->s, dt, lang);
  if (id < 0) spc_error(c, spc_mprintf("internal: cannot intern a constant term"));
  return id;
}

static void sqlstr(spc_sb *b, const char *s) { spc_lit(b, s ? s : ""); }

static void const_val(spc_sb *b, const sp_node *n) {
  int k;
  const char *dt, *lang;
  if (!spd_pg_lit(n, &k, &dt, &lang)) {
    spc_sb_appendall(b, "null::rt");
    return;
  }
  spc_sb_appendf(b, "row(%d, ", k);
  sqlstr(b, n->s);
  spc_sb_appendall(b, ", ");
  sqlstr(b, dt);
  spc_sb_appendall(b, ", ");
  sqlstr(b, lang);
  spc_sb_appendall(b, ")::rt");
}

static void ev(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s);
static void eb(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s);

static int is_boolish(const sp_node *e) {
  switch (e->type) {
  case SP_N_OR:
  case SP_N_AND:
  case SP_N_NOT:
  case SP_N_EQ:
  case SP_N_NE:
  case SP_N_LT:
  case SP_N_GT:
  case SP_N_LE:
  case SP_N_GE:
  case SP_N_IN:
  case SP_N_NOTIN: return 1;
  case SP_N_CALL:
    switch (e->op) {
    case SP_F_BOUND:
    case SP_F_SAMETERM:
    case SP_F_ISIRI:
    case SP_F_ISURI:
    case SP_F_ISBLANK:
    case SP_F_ISLITERAL:
    case SP_F_ISNUMERIC: return 1;
    default: return 0;
    }
  default: return 0;
  }
}

static int local_id(spc *c, const sp_node *e, const spc_scope *s) {
  if (e->type != SP_N_VAR) return -1;
  int id = spc_var_id(c, e);
  if (id < 0 || !spc_scope_slot(s, id, 0)) return -1;
  for (spc_ex *x = c->ex; x; x = x->up)
    if (spc_scope_slot(x->s, id, 0)) return -1;
  return id;
}

static int nat_of(spc *c, const sp_node *e, const spc_scope *s, const char **nat) {
  int id = local_id(c, e, s);
  return id < 0 ? 0 : spc_scope_form(s, id, nat);
}

static int alias(spc *c, const sp_node *e, const spc_scope *s, int dt) {
  int id = local_id(c, e, s);
  spc_xj *x = s->xj;
  if (id < 0 || !x || spc_scope_form(s, id, 0)) return -1;
  int k = 0;
  while (k < x->n && x->ids[k] != id) k++;
  if (k == x->n) {
    int *ni = spc_realloc(x->ids, sizeof *ni * (size_t)(x->n + 1));
    if (ni) x->ids = ni;
    unsigned char *nd = ni ? spc_realloc(x->dt, (size_t)(x->n + 1)) : 0;
    if (!nd) return spc_oom(c), -1;
    x->dt = nd;
    x->ids[k] = id;
    x->dt[k] = 0;
    x->n++;
    spc_sb_appendf(x->b, " LEFT JOIN term tj%d_%d ON tj%d_%d.id = %s", x->u, k, x->u, k, spc_scope_slot(s, id, 0));
  }
  if (dt && !x->dt[k]) {
    x->dt[k] = 1;
    spc_sb_appendf(x->b, " LEFT JOIN term td%d_%d ON td%d_%d.id = tj%d_%d.dt", x->u, k, x->u, k, x->u, k);
  }
  return k;
}

static int var_slot(spc *c, const sp_node *e, const spc_scope *s, char **out) {
  char *sl[2] = {0, 0};
  if (e->type != SP_N_VAR || !spc_var_slots(c, s, spc_var_id(c, e), sl)) return 0;
  *out = sl[0];
  return 1;
}

static int assigns(const sp_node *n, const char *name, int depth) {
  if (!n || depth > 400) return 0;
  if ((n->type == SP_A_EXTEND || n->type == SP_N_AS) && n->nkids > 1 && n->kids[1] && n->kids[1]->type == SP_N_VAR && n->kids[1]->s &&
      !strcmp(n->kids[1]->s, name))
    return 1;
  if (n->type == SP_A_TABLE && n->nkids && n->kids[0])
    for (int i = 0; i < n->kids[0]->nkids; i++)
      if (n->kids[0]->kids[i] && n->kids[0]->kids[i]->s && !strcmp(n->kids[0]->kids[i]->s, name)) return 1;
  if (n->sub && assigns(n->sub->algebra, name, depth + 1)) return 1;
  for (int i = 0; i < n->nkids; i++)
    if (assigns(n->kids[i], name, depth + 1)) return 1;
  return 0;
}

static int stored_var(spc *c, const sp_node *e) {
  if (e->type != SP_N_VAR || !c->q || !c->q->algebra) return 0;
  const char *vn = spc_var_name(c, spc_var_id(c, e));
  if (!vn) return 0;
  if (vn[0] == '_') return 1;
  return vn[0] == '?' && !assigns(c->q->algebra, vn + 1, 0);
}

static int simple_lit(const sp_node *n) { return n->type == SP_N_LIT && !(n->lang && n->lang[0]) && (!n->dt || !strcmp(n->dt, XSD "string")); }

static long long iri_id(spc *c, const char *iri) {
  const spd_pg_host *h = c->dctx;
  long long id = h->lookup ? h->lookup(h->ctx, 1, iri, "", "") : h->intern(h->ctx, 1, iri, "", "");
  if (id < -1) spc_error(c, spc_mprintf("internal: term lookup failed"));
  return id;
}

#define TZRE "'(Z|[+-][0-9]{2}:[0-9]{2})$'"
#define DTRE "'^-?[0-9]{4,}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\\.[0-9]+)?(Z|[+-][0-9]{2}:[0-9]{2})?$'"
#define DARE "'^-?[0-9]{4,}-[0-9]{2}-[0-9]{2}(Z|[+-][0-9]{2}:[0-9]{2})?$'"

typedef struct {
  const sp_node *v;
  int str, fold;
} srcf;

typedef struct {
  char t[32], tx[64];
  char *x;
  int k;
  long long ds, dl;
} tref;

static int src_of(spc *c, const sp_node *e, srcf *o) {
  o->str = o->fold = 0;
  if (e->type == SP_N_CALL && e->nkids == 1 && (e->op == SP_F_LCASE || e->op == SP_F_UCASE)) {
    o->fold = e->op == SP_F_LCASE ? 'l' : 'u';
    e = e->kids[0];
  }
  if (e->type == SP_N_CALL && e->nkids == 1 && e->op == SP_F_STR) {
    o->str = 1;
    e = e->kids[0];
  }
  o->v = e;
  return stored_var(c, e);
}

static int tref_of(spc *c, const srcf *f, const spc_scope *s, tref *r) {
  r->x = 0;
  if (!var_slot(c, f->v, s, &r->x)) return 0;
  r->ds = iri_id(c, XSD "string");
  r->dl = iri_id(c, RDFNS "langString");
  if (c->rc) {
    spc_free(r->x);
    return 0;
  }
  r->k = alias(c, f->v, s, 0);
  if (r->k >= 0) snprintf(r->t, sizeof r->t, "tj%d_%d", s->xj->u, r->k);
  else snprintf(r->t, sizeof r->t, "sp_t");
  if (f->fold) snprintf(r->tx, sizeof r->tx, "%s(%s.lex)", f->fold == 'l' ? "lower" : "upper", r->t);
  else snprintf(r->tx, sizeof r->tx, "%s.lex", r->t);
  return 1;
}

static void t_open(spc_sb *b, const tref *r) { spc_sb_appendall(b, r->k >= 0 ? "(case" : "(select case"); }

static void t_close(spc_sb *b, tref *r) {
  if (r->k >= 0) spc_sb_appendall(b, " end)");
  else spc_sb_appendf(b, " end from term sp_t where sp_t.id = %s)", r->x);
  spc_free(r->x);
  r->x = 0;
}

static void str_guard(spc_sb *b, const srcf *f, const tref *r) {
  if (f->str) spc_sb_appendf(b, "%s.kind in (1, 3)", r->t);
  else spc_sb_appendf(b, "%s.kind = 3 and %s.dt in (%lld, %lld)", r->t, r->t, r->ds, r->dl);
}

static void like_pat(spc_sb *b, const char *v, int pre, int post) {
  spc_sb *t = spc_sb_new();
  if (pre) spc_sb_appendchar(t, 1, '%');
  for (; *v; v++) {
    if (*v == '\\' || *v == '%' || *v == '_') spc_sb_appendchar(t, 1, '\\');
    spc_sb_appendchar(t, 1, *v);
  }
  if (post) spc_sb_appendchar(t, 1, '%');
  char *p = spc_sb_finish(t);
  sqlstr(b, p);
  spc_free(p);
}

static int ascii_lower(const char *v) {
  for (const unsigned char *p = (const unsigned char *)v; *p; p++)
    if (*p >= 0x80 || (*p >= 'A' && *p <= 'Z')) return 0;
  return 1;
}

static void re_arg(spc_sb *b, const sp_node *e) {
  spc_sb_appendall(b, "sp_re_ok(");
  sqlstr(b, e->kids[1]->s);
  spc_sb_appendall(b, ", ");
  if (e->nkids == 3) sqlstr(b, e->kids[2]->s);
  else spc_sb_appendall(b, "null");
  spc_sb_appendall(b, ")");
}

static int str_fast(spc *c, spc_sb *b, spc_sb *h, const sp_node *e, const spc_scope *s) {
  if (e->type != SP_N_CALL) return 0;
  int re = e->op == SP_F_REGEX;
  if (re ? e->nkids < 2 || e->nkids > 3 : e->nkids != 2 || (e->op != SP_F_STRSTARTS && e->op != SP_F_STRENDS && e->op != SP_F_CONTAINS)) return 0;
  srcf f;
  if (!simple_lit(e->kids[1]) || (re && e->nkids == 3 && !simple_lit(e->kids[2])) || !src_of(c, e->kids[0], &f)) return 0;
  tref r;
  if (!tref_of(c, &f, s, &r)) return 0;
  const char *v = e->kids[1]->s ? e->kids[1]->s : "";
  t_open(b, &r);
  spc_sb_appendall(b, " when ");
  str_guard(b, &f, &r);
  spc_sb_appendall(b, " then ");
  if (re) {
    spc_sb_appendf(b, "%s ~ ", r.tx);
    re_arg(b, e);
  } else if (e->op == SP_F_STRSTARTS) {
    spc_sb_appendf(b, "starts_with(%s, ", r.tx);
    sqlstr(b, v);
    spc_sb_appendall(b, ")");
  } else if (e->op == SP_F_CONTAINS) {
    spc_sb_appendf(b, "strpos(%s, ", r.tx);
    sqlstr(b, v);
    spc_sb_appendall(b, ") > 0");
  } else {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)v; *p; p++) n += (*p & 0xc0) != 0x80;
    spc_sb_appendf(b, "right(%s, %d) = ", r.tx, n);
    sqlstr(b, v);
  }
  if (h && r.k >= 0 && !f.str && (!f.fold || (f.fold == 'l' && !re && ascii_lower(v)))) {
    spc_sb_appendf(h, "%s.kind = 3 and %s.lex ", r.t, r.t);
    if (re) {
      spc_sb_appendall(h, "~ ");
      re_arg(h, e);
    } else {
      spc_sb_appendall(h, f.fold ? "ilike " : "like ");
      like_pat(h, v, e->op != SP_F_STRSTARTS, e->op != SP_F_STRENDS);
    }
  }
  t_close(b, &r);
  return 1;
}

static const char *digits(const char *p) {
  while (*p >= '0' && *p <= '9') p++;
  return p;
}

static int nd(const char *p, int n) {
  for (int i = 0; i < n; i++)
    if (p[i] < '0' || p[i] > '9') return 0;
  return 1;
}

static int dec_body(const char **pp) {
  const char *p = *pp, *e = digits(p);
  if (e > p) {
    p = e;
    if (*p == '.') p = digits(p + 1);
  } else if (*p == '.' && (e = digits(p + 1)) > p + 1) p = e;
  else return 0;
  *pp = p;
  return 1;
}

static int lex_num(const char *dt, const char *s) {
  static const char *ints[] = {"integer", "long", "int", "short", "byte", "nonPositiveInteger", "negativeInteger", "nonNegativeInteger",
                               "positiveInteger", "unsignedLong", "unsignedInt", "unsignedShort", "unsignedByte"};
  if (strncmp(dt, XSD, sizeof XSD - 1)) return 0;
  dt += sizeof XSD - 1;
  for (size_t i = 0; i < sizeof ints / sizeof *ints; i++)
    if (!strcmp(dt, ints[i])) {
      if (*s == '+' || *s == '-') s++;
      const char *e = digits(s);
      return e > s && !*e ? 1 : 0;
    }
  if (!strcmp(dt, "decimal")) {
    if (*s == '+' || *s == '-') s++;
    return dec_body(&s) && !*s ? 2 : 0;
  }
  int t = !strcmp(dt, "float") ? 3 : !strcmp(dt, "double") ? 4 : 0;
  if (!t) return 0;
  if (!strcmp(s, "NaN")) return t;
  if (*s == '+' || *s == '-') s++;
  if (!strcmp(s, "INF")) return t;
  if (!dec_body(&s)) return 0;
  if (*s == 'e' || *s == 'E') {
    s++;
    if (*s == '+' || *s == '-') s++;
    const char *e = digits(s);
    if (e == s) return 0;
    s = e;
  }
  return *s ? 0 : t;
}

static int lex_date(const char *s, int dtm, int *tz) {
  if (*s == '-') s++;
  const char *e = digits(s);
  if (e - s < 4 || *e != '-') return 0;
  s = e + 1;
  if (!nd(s, 2) || s[2] != '-' || !nd(s + 3, 2)) return 0;
  s += 5;
  if (dtm) {
    if (*s != 'T' || !nd(s + 1, 2) || s[3] != ':' || !nd(s + 4, 2) || s[6] != ':' || !nd(s + 7, 2)) return 0;
    s += 9;
    if (*s == '.') {
      e = digits(s + 1);
      if (e == s + 1) return 0;
      s = e;
    }
  }
  *tz = 0;
  if (*s == 'Z') s++, *tz = 1;
  else if ((*s == '+' || *s == '-') && nd(s + 1, 2) && s[3] == ':' && nd(s + 4, 2)) s += 6, *tz = 1;
  return !*s;
}

static const char *op_sql(int op) {
  switch (op) {
  case SP_N_LT: return "<";
  case SP_N_GT: return ">";
  case SP_N_LE: return "<=";
  case SP_N_GE: return ">=";
  default: return "=";
  }
}

static void known(spc *c, spc_sb *b, const tref *r) {
  long long db = iri_id(c, XSD "boolean"), dtm = iri_id(c, XSD "dateTime"), dd = iri_id(c, XSD "date");
  const char *t = r->t;
  spc_sb_appendf(b, " when %s.kind <> 3 then false when %s.dbl is not null or %s.dt in (%lld, %lld) or (%s.dt = %lld and %s.lex in ('true', 'false', '1', '0')) ",
                 t, t, t, r->ds, r->dl, t, db, t);
  spc_sb_appendf(b, "or (%s.dt = %lld and %s.lex ~ " DTRE ") or (%s.dt = %lld and %s.lex ~ " DARE ") then false", t, dtm, t, t, dd, t);
}

static int cmp_fast(spc *c, spc_sb *b, spc_sb *h, int op, const sp_node *l, const sp_node *r0, const spc_scope *s) {
  if (l->type == SP_N_LIT && r0->type != SP_N_LIT) {
    const sp_node *t = l;
    l = r0;
    r0 = t;
    op = op == SP_N_LT ? SP_N_GT : op == SP_N_GT ? SP_N_LT : op == SP_N_LE ? SP_N_GE : op == SP_N_GE ? SP_N_LE : op;
  }
  if (r0->type != SP_N_LIT || (r0->lang && r0->lang[0])) return 0;
  const char *v = r0->s ? r0->s : "";
  int simple = simple_lit(r0), tb = 0, dk = 0, tz = 0;
  if (!simple) {
    tb = lex_num(r0->dt, v);
    if (!tb) {
      if (!strcmp(r0->dt, XSD "dateTime")) dk = lex_date(v, 1, &tz) ? 1 : 0;
      else if (!strcmp(r0->dt, XSD "date")) dk = lex_date(v, 0, &tz) ? 2 : 0;
      if (!dk) return 0;
    } else if (!strcmp(v, "NaN")) return 0;
  }
  srcf f;
  if (!src_of(c, l, &f) || ((f.str || f.fold) && !simple)) return 0;
  long long dtid = dk ? iri_id(c, dk == 1 ? XSD "dateTime" : XSD "date") : 0;
  if (c->rc) return 0;
  tref r;
  if (!tref_of(c, &f, s, &r)) return 0;
  int ne = op == SP_N_NE, eq = ne || op == SP_N_EQ;
  if (ne) op = SP_N_EQ;
  const char *o = op_sql(op), *t = r.t;
  if (ne) spc_sb_appendall(b, "not ");
  t_open(b, &r);
  if (simple) {
    if (f.str) {
      spc_sb_appendall(b, " when ");
      str_guard(b, &f, &r);
      spc_sb_appendf(b, " then %s%s %s ", r.tx, eq ? "" : " collate \"C\"", o);
      sqlstr(b, v);
    } else {
      spc_sb_appendf(b, " when %s.dt = %lld then %s%s %s ", t, r.ds, r.tx, eq ? "" : " collate \"C\"", o);
      sqlstr(b, v);
      if (eq && f.fold) spc_sb_appendf(b, " when %s.dt = %lld then false", t, r.dl);
      else if (eq) known(c, b, &r);
    }
    if (h && eq && !ne && f.fold == 'l' && !f.str && r.k >= 0 && ascii_lower(v)) {
      spc_sb_appendf(h, "%s.kind = 3 and %s.lex ilike ", t, t);
      like_pat(h, v, 0, 0);
    } else if (h && eq && !ne && !f.fold && !f.str) {
      const spd_pg_host *hh = c->dctx;
      long long id = hh->lookup ? hh->lookup(hh->ctx, 3, v, XSD "string", "") : -2;
      char *x = 0;
      if (id >= -1 && var_slot(c, f.v, s, &x)) spc_sb_appendf(h, "%s = %lld", x, id);
      spc_free(x);
    }
  } else if (tb) {
    spc_sb *n = spc_sb_new(), *d = spc_sb_new();
    if (tb <= 2) {
      sqlstr(n, v);
      spc_sb_appendall(n, "::numeric");
      sqlstr(d, v);
      spc_sb_appendall(d, "::numeric::float8");
    } else {
      const char *u = *v == '+' ? v + 1 : v;
      sqlstr(d, !strcmp(u, "INF") ? "Infinity" : !strcmp(u, "-INF") ? "-Infinity" : v);
      spc_sb_appendall(d, "::float8");
    }
    char *ns = spc_fin(c, n), *ds = spc_fin(c, d);
    if (ns && ds) {
      if (tb <= 2) spc_sb_appendf(b, " when %s.num is not null then %s.num %s %s", t, t, o, ns);
      if (eq) spc_sb_appendf(b, " when %s.dbl is not null then %s.dbl = %s", t, t, ds);
      else spc_sb_appendf(b, " when %s.dbl is not null and %s.dbl <> 'NaN'::float8 then %s.dbl %s %s", t, t, t, o, ds);
      if (eq) known(c, b, &r);
    }
    spc_free(ns);
    spc_free(ds);
  } else {
    const char *dn = dk == 1 ? XSD "dateTime" : XSD "date";
    spc_sb *k = spc_sb_new(), *q = spc_sb_new();
    spc_sb_appendall(k, "row(3, ");
    sqlstr(k, v);
    spc_sb_appendf(k, ", '%s', '')::rt", dn);
    spc_sb_appendall(q, "sp_ts_lex(");
    sqlstr(q, v);
    spc_sb_appendf(q, ", '%s')", dn);
    char *bk = spc_fin(c, k), *bt = spc_fin(c, q);
    if (bk && bt) {
      const char *fn = eq ? "sp_eq" : "sp_cmp", *tail = eq ? "" : op == SP_N_LT ? " < 0" : op == SP_N_GT ? " > 0" : op == SP_N_LE ? " <= 0" : " >= 0";
      int lo = op == SP_N_LT || op == SP_N_LE, hi = op == SP_N_GT || op == SP_N_GE;
      spc_sb_appendf(b, " when %s is null then %s(sp_vs(%s), %s)%s", bt, fn, r.x, bk, tail);
      spc_sb_appendf(b, " when %s.dt = %lld and %s.ts is null then %s(row(%s.kind, %s.lex, '%s', %s.lang)::rt, %s)%s", t, dtid, t, fn, t, t, dn, t, bk,
                     tail);
      spc_sb_appendf(b, " when %s.dt = %lld and %s.lex %s~ " TZRE " then %s.ts %s %s", t, dtid, t, tz ? "" : "!", t, o, bt);
      spc_sb_appendf(b, " when %s.dt = %lld and %s.ts < %s - interval '14 hours' then %s", t, dtid, t, bt, lo ? "true" : "false");
      spc_sb_appendf(b, " when %s.dt = %lld and %s.ts > %s + interval '14 hours' then %s", t, dtid, t, bt, hi ? "true" : "false");
      if (eq) {
        spc_sb_appendf(b, " when %s.dt = %lld then null", t, dtid);
        known(c, b, &r);
      }
    }
    spc_free(bt);
    spc_free(bk);
  }
  t_close(b, &r);
  return 1;
}

static void cmp(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s, const char *op) {
  spc_sb_appendall(b, "sp_cmp(");
  ev(c, b, e->kids[0], s);
  spc_sb_appendall(b, ", ");
  ev(c, b, e->kids[1], s);
  spc_sb_appendf(b, ") %s 0", op);
}

static int eq_fast(spc *c, spc_sb *b, const sp_node *l, const sp_node *r, const spc_scope *s) {
  if (r->type == SP_N_VAR && l->type == SP_N_IRI) {
    const sp_node *t = l;
    l = r;
    r = t;
  }
  char *x = 0;
  if (r->type != SP_N_IRI || nat_of(c, l, s, 0) || !var_slot(c, l, s, &x)) return 0;
  long long id = spd_pg_const_id(c, r);
  spc_sb_appendf(b, "%s = %lld", x, id);
  spc_free(x);
  return 1;
}

static void ebh(spc *c, spc_sb *b, spc_sb *h, const sp_node *e, const spc_scope *s) {
  if (c->rc) return;
  if (str_fast(c, b, h, e, s)) return;
  if (!is_boolish(e)) {
    spc_sb_appendall(b, "sp_ebv(");
    ev(c, b, e, s);
    spc_sb_appendall(b, ")");
    return;
  }
  switch (e->type) {
  case SP_N_OR:
  case SP_N_AND:
    spc_sb_appendall(b, "((");
    eb(c, b, e->kids[0], s);
    spc_sb_appendf(b, ") %s (", e->type == SP_N_OR ? "or" : "and");
    eb(c, b, e->kids[1], s);
    spc_sb_appendall(b, "))");
    return;
  case SP_N_NOT:
    spc_sb_appendall(b, "not (");
    eb(c, b, e->kids[0], s);
    spc_sb_appendall(b, ")");
    return;
  case SP_N_EQ:
  case SP_N_NE: {
    spc_sb *t = spc_sb_new();
    int fast = eq_fast(c, t, e->kids[0], e->kids[1], s);
    char *f = spc_fin(c, t);
    if (fast && f) {
      if (e->type == SP_N_EQ) spc_sb_appendall(b, f);
      else spc_sb_appendf(b, "not (%s)", f);
      spc_free(f);
      return;
    }
    spc_free(f);
    if (cmp_fast(c, b, h, e->type, e->kids[0], e->kids[1], s)) return;
    spc_sb_appendf(b, "%ssp_eq(", e->type == SP_N_NE ? "not " : "");
    ev(c, b, e->kids[0], s);
    spc_sb_appendall(b, ", ");
    ev(c, b, e->kids[1], s);
    spc_sb_appendall(b, ")");
    return;
  }
  case SP_N_LT:
  case SP_N_GT:
  case SP_N_LE:
  case SP_N_GE:
    if (!cmp_fast(c, b, h, e->type, e->kids[0], e->kids[1], s)) cmp(c, b, e, s, op_sql(e->type));
    return;
  case SP_N_IN:
  case SP_N_NOTIN: {
    int in = e->type == SP_N_IN;
    if (e->nkids == 1) {
      spc_sb_appendall(b, in ? "false" : "true");
      return;
    }
    spc_sb_appendall(b, "(");
    for (int i = 1; i < e->nkids; i++) {
      spc_sb_appendall(b, i > 1 ? (in ? " or " : " and ") : "");
      if (cmp_fast(c, b, 0, in ? SP_N_EQ : SP_N_NE, e->kids[0], e->kids[i], s)) continue;
      spc_sb_appendf(b, "%ssp_eq(", in ? "" : "not ");
      ev(c, b, e->kids[0], s);
      spc_sb_appendall(b, ", ");
      ev(c, b, e->kids[i], s);
      spc_sb_appendall(b, ")");
    }
    spc_sb_appendall(b, ")");
    return;
  }
  case SP_N_CALL: {
    if (e->op == SP_F_BOUND) {
      char *x = 0;
      const char *nat = 0;
      int f = nat_of(c, e->kids[0], s, &nat);
      if (f) spc_sb_appendf(b, f == 1 ? "(%s).k is not null" : "%s is not null", nat);
      else if (!var_slot(c, e->kids[0], s, &x)) spc_sb_appendall(b, "false");
      else spc_sb_appendf(b, "%s is not null", x);
      spc_free(x);
      return;
    }
    if (e->op == SP_F_SAMETERM) {
      char *x = 0, *y = 0;
      if (!nat_of(c, e->kids[0], s, 0) && !nat_of(c, e->kids[1], s, 0) && var_slot(c, e->kids[0], s, &x) && var_slot(c, e->kids[1], s, &y)) {
        spc_sb_appendf(b, "%s = %s", x, y);
        spc_free(x);
        spc_free(y);
        return;
      }
      spc_free(x);
      spc_free(y);
      spc_sb_appendall(b, "sp_same(");
      ev(c, b, e->kids[0], s);
      spc_sb_appendall(b, ", ");
      ev(c, b, e->kids[1], s);
      spc_sb_appendall(b, ")");
      return;
    }
    if (stored_var(c, e->kids[0]) && !nat_of(c, e->kids[0], s, 0)) {
      int k = alias(c, e->kids[0], s, 0);
      char *x = 0;
      if (k >= 0 || var_slot(c, e->kids[0], s, &x)) {
        char col[48];
        if (k >= 0) snprintf(col, sizeof col, "tj%d_%d.", s->xj->u, k);
        else col[0] = 0;
        const char *pre = k >= 0 ? "" : "(select t.";
        const char *post = k >= 0 ? "" : " from term t where t.id = ";
        const char *cl = k >= 0 ? "" : ")";
        const char *xs = x ? x : "";
        switch (e->op) {
        case SP_F_ISIRI:
        case SP_F_ISURI: spc_sb_appendf(b, "%s%skind%s%s%s = 1", pre, col, post, xs, cl); break;
        case SP_F_ISBLANK: spc_sb_appendf(b, "%s%skind%s%s%s = 2", pre, col, post, xs, cl); break;
        case SP_F_ISLITERAL: spc_sb_appendf(b, "%s%skind%s%s%s = 3", pre, col, post, xs, cl); break;
        case SP_F_ISNUMERIC:
          if (k >= 0) spc_sb_appendf(b, "case when %sid is null then null else %sdbl is not null end", col, col);
          else spc_sb_appendf(b, "(select t.dbl is not null from term t where t.id = %s)", xs);
          break;
        }
        spc_free(x);
        return;
      }
    }
    spc_sb *t = spc_sb_new();
    ev(c, t, e->kids[0], s);
    char *a = spc_fin(c, t);
    if (!a) return;
    switch (e->op) {
    case SP_F_ISIRI:
    case SP_F_ISURI: spc_sb_appendf(b, "(%s).k = 1", a); break;
    case SP_F_ISBLANK: spc_sb_appendf(b, "(%s).k = 2", a); break;
    case SP_F_ISLITERAL: spc_sb_appendf(b, "(%s).k = 3", a); break;
    case SP_F_ISNUMERIC: spc_sb_appendf(b, "case when (%s).k is null then null else sp_ntype(%s) > 0 end", a, a); break;
    }
    spc_free(a);
    return;
  }
  }
  spc_error(c, spc_mprintf("unsupported: expression %s", sp_node_name(e->type)));
}

static void eb(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s) { ebh(c, b, 0, e, s); }

static void cond(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s) {
  if (c->rc) return;
  if (e->type == SP_N_AND || e->type == SP_N_OR) {
    spc_sb_appendall(b, "((");
    cond(c, b, e->kids[0], s);
    spc_sb_appendf(b, ") %s (", e->type == SP_N_OR ? "or" : "and");
    cond(c, b, e->kids[1], s);
    spc_sb_appendall(b, "))");
    return;
  }
  spc_sb *t = spc_sb_new(), *h = spc_sb_new();
  ebh(c, t, h, e, s);
  char *ts = spc_fin(c, t), *hs = spc_fin(c, h);
  if (ts && hs) {
    if (*hs) spc_sb_appendf(b, "(%s) and ", hs);
    spc_sb_appendall(b, ts);
  }
  spc_free(ts);
  spc_free(hs);
}

static void args(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s, int from) {
  for (int i = from; i < e->nkids; i++) {
    if (i > from) spc_sb_appendall(b, ", ");
    ev(c, b, e->kids[i], s);
  }
}

static void call_sql(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s) {
  const char *f1 = 0;
  switch (e->op) {
  case SP_F_STR: f1 = "sp_f_str"; break;
  case SP_F_LANG: f1 = "sp_f_lang"; break;
  case SP_F_DATATYPE: f1 = "sp_f_datatype"; break;
  case SP_F_ABS: f1 = "sp_f_abs"; break;
  case SP_F_CEIL: f1 = "sp_f_ceil"; break;
  case SP_F_FLOOR: f1 = "sp_f_floor"; break;
  case SP_F_ROUND: f1 = "sp_f_round"; break;
  case SP_F_STRLEN: f1 = "sp_f_strlen"; break;
  case SP_F_UCASE: f1 = "sp_f_ucase"; break;
  case SP_F_LCASE: f1 = "sp_f_lcase"; break;
  case SP_F_ENCODE_FOR_URI: f1 = "sp_f_encode_for_uri"; break;
  case SP_F_YEAR: f1 = "sp_f_year"; break;
  case SP_F_MONTH: f1 = "sp_f_month"; break;
  case SP_F_DAY: f1 = "sp_f_day"; break;
  case SP_F_HOURS: f1 = "sp_f_hours"; break;
  case SP_F_MINUTES: f1 = "sp_f_minutes"; break;
  case SP_F_SECONDS: f1 = "sp_f_seconds"; break;
  case SP_F_TIMEZONE: f1 = "sp_f_timezone"; break;
  case SP_F_TZ: f1 = "sp_f_tz"; break;
  case SP_F_LANGMATCHES: f1 = "sp_f_langmatches"; break;
  case SP_F_CONTAINS: f1 = "sp_f_contains"; break;
  case SP_F_STRSTARTS: f1 = "sp_f_strstarts"; break;
  case SP_F_STRENDS: f1 = "sp_f_strends"; break;
  case SP_F_STRBEFORE: f1 = "sp_f_strbefore"; break;
  case SP_F_STRAFTER: f1 = "sp_f_strafter"; break;
  case SP_F_STRLANG: f1 = "sp_f_strlang"; break;
  case SP_F_STRDT: f1 = "sp_f_strdt"; break;
  }
  if (f1) {
    spc_sb_appendf(b, "%s(", f1);
    args(c, b, e, s, 0);
    spc_sb_appendall(b, ")");
    return;
  }
  const spd_pg_host *h = c->dctx;
  switch (e->op) {
  case SP_F_IRI:
  case SP_F_URI:
    spc_sb_appendall(b, "sp_f_iri(");
    ev(c, b, e->kids[0], s);
    spc_sb_appendall(b, ", ");
    sqlstr(b, c->q && c->q->base ? c->q->base : (const char *)c->host);
    spc_sb_appendall(b, ")");
    return;
  case SP_F_BNODE:
    if (!e->nkids) {
      spc_sb_appendf(b, "sp_f_bnode(null::rt, '%s#%d' || coalesce(%s, ''))", h->salt, ++c->sites, s->rn ? s->rn : "null");
      return;
    }
    spc_sb_appendall(b, "sp_f_bnode(coalesce(");
    ev(c, b, e->kids[0], s);
    spc_sb_appendf(b, ", row(0, '', '', '')::rt), '%s' || coalesce(%s, ''))", h->salt, s->rn ? s->rn : "null");
    return;
  case SP_F_RAND: spc_sb_appendall(b, "sp_mknum(4, null, random())"); return;
  case SP_F_CONCAT:
    if (!e->nkids) {
      spc_sb_appendall(b, "sp_f_concat0()");
      return;
    }
    spc_sb_appendall(b, "sp_f_concat(");
    args(c, b, e, s, 0);
    spc_sb_appendall(b, ")");
    return;
  case SP_F_NOW: spc_sb_appendall(b, "sp_f_now()"); return;
  case SP_F_UUID: spc_sb_appendall(b, "sp_f_uuid()"); return;
  case SP_F_STRUUID: spc_sb_appendall(b, "sp_f_struuid()"); return;
  case SP_F_MD5:
  case SP_F_SHA1:
  case SP_F_SHA256:
  case SP_F_SHA384:
  case SP_F_SHA512: {
    static const char *alg[] = {"md5", "sha1", "sha256", "sha384", "sha512"};
    spc_sb_appendall(b, "sp_f_hash(");
    ev(c, b, e->kids[0], s);
    spc_sb_appendf(b, ", '%s')", alg[e->op - SP_F_MD5]);
    return;
  }
  case SP_F_COALESCE:
    if (!e->nkids) {
      spc_sb_appendall(b, "null::rt");
      return;
    }
    spc_sb_appendall(b, "coalesce(");
    args(c, b, e, s, 0);
    spc_sb_appendall(b, ")");
    return;
  case SP_F_IF: {
    spc_sb *t = spc_sb_new();
    eb(c, t, e->kids[0], s);
    char *x = spc_fin(c, t);
    if (!x) return;
    spc_sb_appendf(b, "case when (%s) is true then ", x);
    ev(c, b, e->kids[1], s);
    spc_sb_appendf(b, " when (%s) is false then ", x);
    ev(c, b, e->kids[2], s);
    spc_sb_appendall(b, " end");
    spc_free(x);
    return;
  }
  case SP_F_REGEX:
  case SP_F_SUBSTR:
  case SP_F_REPLACE: {
    int full = e->op == SP_F_REPLACE ? 4 : 3;
    spc_sb_appendf(b, "%s(", e->op == SP_F_REGEX ? "sp_f_regex" : e->op == SP_F_SUBSTR ? "sp_f_substr" : "sp_f_replace");
    args(c, b, e, s, 0);
    spc_sb_appendf(b, "%s)", e->nkids < full ? ", null::rt" : "");
    return;
  }
  }
  spc_error(c, spc_mprintf("unsupported: function %s", sp_func_name(e->op)));
}

static void ev(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s) {
  if (c->rc) return;
  if (is_boolish(e)) {
    spc_sb_appendall(b, "sp_bool(");
    eb(c, b, e, s);
    spc_sb_appendall(b, ")");
    return;
  }
  switch (e->type) {
  case SP_N_VAR: {
    const char *nat = 0;
    int f = nat_of(c, e, s, &nat);
    if (f) {
      spc_sb_appendf(b, f == 2 ? "sp_int(%s)" : "%s", nat);
      return;
    }
    char *x = 0;
    if (!var_slot(c, e, s, &x)) {
      spc_sb_appendall(b, "null::rt");
      return;
    }
    int k = alias(c, e, s, 1);
    if (k >= 0) {
      int u = s->xj->u;
      if (stored_var(c, e)) spc_sb_appendf(b, "(case when tj%d_%d.id is not null then ", u, k);
      else spc_sb_appendf(b, "(case when %s >= 4611686018427387904 then sp_qv(%s) when tj%d_%d.id is not null then ", x, x, u, k);
      spc_sb_appendf(b, "row(tj%d_%d.kind, tj%d_%d.lex, coalesce(td%d_%d.lex, ''), tj%d_%d.lang)::rt end)", u, k, u, k, u, k, u, k);
    } else spc_sb_appendf(b, "%s(%s)", stored_var(c, e) ? "sp_vs" : "sp_v", x);
    spc_free(x);
    return;
  }
  case SP_N_IRI:
  case SP_N_LIT: const_val(b, e); return;
  case SP_N_ADD:
  case SP_N_SUB:
  case SP_N_MUL:
  case SP_N_DIV: {
    char op = e->type == SP_N_ADD ? '+' : e->type == SP_N_SUB ? '-' : e->type == SP_N_MUL ? '*' : '/';
    spc_sb_appendf(b, "sp_arith('%c', ", op);
    ev(c, b, e->kids[0], s);
    spc_sb_appendall(b, ", ");
    ev(c, b, e->kids[1], s);
    spc_sb_appendall(b, ")");
    return;
  }
  case SP_N_NEG:
  case SP_N_POS:
    spc_sb_appendf(b, "%s(", e->type == SP_N_NEG ? "sp_neg" : "sp_pos");
    ev(c, b, e->kids[0], s);
    spc_sb_appendall(b, ")");
    return;
  case SP_N_CALL: call_sql(c, b, e, s); return;
  case SP_N_EXISTS:
  case SP_N_NOTEXISTS: spc_exists(c, b, e, s); return;
  case SP_N_FUNC: {
    static const char *casts[] = {XSD "string", XSD "integer", XSD "decimal", XSD "float", XSD "double", XSD "boolean", XSD "dateTime"};
    for (size_t i = 0; i < sizeof casts / sizeof *casts; i++)
      if (!strcmp(e->s, casts[i])) {
        if (e->nkids != 1) {
          spc_error(c, spc_mprintf("unsupported: cast <%s> takes one argument", e->s));
          return;
        }
        spc_sb_appendall(b, "sp_cast(");
        ev(c, b, e->kids[0], s);
        spc_sb_appendf(b, ", '%s')", casts[i]);
        return;
      }
    const spd_pg_host *h = c->dctx;
    const char *fn = h->ext ? h->ext(h->ectx, e->s, e->nkids) : 0;
    if (!fn) {
      spc_error(c, spc_mprintf("unsupported: extension function <%s>", e->s));
      return;
    }
    int maybe = 0, av = spc_alias_find(c, e, s, &maybe);
    const char *nat = 0;
    if (av >= 0) spc_scope_form(s, av, &nat);
    if (nat && !maybe) {
      spc_sb_appendall(b, nat);
      return;
    }
    if (nat) spc_sb_appendf(b, "coalesce(%s, ", nat);
    spc_sb_appendf(b, "%s(", fn);
    for (int i = 0; i < e->nkids; i++) {
      if (i) spc_sb_appendall(b, ", ");
      ev(c, b, e->kids[i], s);
    }
    spc_sb_appendall(b, nat ? "))" : ")");
    return;
  }
  }
  spc_error(c, spc_mprintf("unsupported: expression %s", sp_node_name(e->type)));
}

static void term(spc *c, spc_sb *b, const char *const *slots) {
  (void)c;
  spc_sb_appendf(b, "sp_v(%s)", slots[0]);
}

static void slot_of(spc *c, spc_sb *b, const char *t, int slot) {
  (void)c, (void)slot;
  spc_sb_appendf(b, "sp_intern(%s)", t);
}

static int const_slots(spc *c, spc_sb *b, const sp_node *t) {
  long long id = spd_pg_const_id(c, t);
  if (id < 0) return 0;
  spc_sb_appendf(b, "%lld::bigint", id);
  return 1;
}

static void graph_slots(spc *c, spc_sb *b, const char *gv, int id) {
  (void)c;
  if (id >= 0) spc_sb_appendf(b, "%s AS v%d", gv, id);
  else spc_sb_appendall(b, gv);
}

static void graph_match(spc *c, spc_sb *b, const char *const *slots, const char *gv) {
  (void)c;
  spc_sb_appendf(b, "(%s IS NULL OR %s = %s)", slots[0], slots[0], gv);
}

static void bnode_slots(spc *c, spc_sb *b, const char *rn, const char *label) {
  const spd_pg_host *h = c->dctx;
  spc_sb_appendf(b, "sp_intern(row(2, '%sc' || %s || 'x", h->salt, rn);
  for (const char *p = label; *p; p++) {
    unsigned char ch = (unsigned char)*p;
    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) spc_sb_appendchar(b, 1, (char)ch);
    else spc_sb_appendf(b, "_%02x", ch);
  }
  spc_sb_appendall(b, "', '', '')::rt)");
}

static void bool_term(spc *c, spc_sb *b, const char *cnd) {
  (void)c;
  spc_sb_appendf(b, "sp_bool(%s)", cnd);
}

static int agg_form(spc *c, const sp_node *ag) {
  if (c->ex) return 0;
  return ag->op == SP_AGG_COUNT ? 2 : 1;
}

static void agg(spc *c, spc_sb *b, const sp_node *ag, const spc_scope *s, const spc_rel *r, const char *G, const char *filt, int graphwise) {
  int dist = ag->flags & SP_NF_DISTINCT;
  const char *d = dist ? "distinct " : "";
  if (ag->op == SP_AGG_COUNT) {
    const char *w = agg_form(c, ag) == 2 ? "" : "sp_int(", *we = *w ? ")" : "";
    if (ag->flags & SP_NF_STAR) {
      if (!dist) {
        spc_sb_appendf(b, "%scount(%s)%s%s", w, graphwise ? "m_" : "*", filt, we);
        return;
      }
      spc_sb_appendf(b, "%scount(distinct row(", w);
      int any = 0;
      for (int i = 0; i < r->nv; i++) spc_sb_appendf(b, "%s%s.v%d", any++ ? ", " : "", G, r->v[i]);
      if (!any) spc_sb_appendall(b, "1");
      spc_sb_appendf(b, "))%s%s", filt, we);
      return;
    }
    const char *nat = 0;
    if (nat_of(c, ag->kids[0], s, &nat)) {
      spc_sb_appendf(b, "%scount(%s%s)%s%s", w, d, nat, filt, we);
      return;
    }
    char *x = 0;
    if (var_slot(c, ag->kids[0], s, &x)) {
      spc_sb_appendf(b, "%scount(%s%s)%s%s", w, d, x, filt, we);
      spc_free(x);
      return;
    }
    spc_sb_appendf(b, "%scount(%s", w, d);
    ev(c, b, ag->kids[0], s);
    spc_sb_appendf(b, ")%s%s", filt, we);
    return;
  }
  static const char *const fn[] = {0, 0, "sp_sum", "sp_min", "sp_max", "sp_avg", "sp_sample", "sp_group_concat"};
  int dd = dist && (ag->op == SP_AGG_SUM || ag->op == SP_AGG_AVG || ag->op == SP_AGG_GROUP_CONCAT);
  spc_sb_appendf(b, "%s(%s", fn[ag->op], dd ? "distinct " : "");
  ev(c, b, ag->kids[0], s);
  if (ag->op == SP_AGG_GROUP_CONCAT) {
    spc_sb_appendall(b, ", ");
    sqlstr(b, ag->s ? ag->s : " ");
  }
  spc_sb_appendf(b, ")%s", filt);
}

static void sample(spc *c, spc_sb *b, const char *const *slots, const char *filt) {
  (void)c;
  spc_sb_appendf(b, "sp_v(min(%s)%s)", slots[0], filt);
}

static int sample_val(spc *c, spc_sb *b, const char *col, int form, const char *filt) {
  if (c->ex) return -1;
  spc_sb_appendf(b, "%s(%s)%s", form == 1 ? "sp_sample" : "min", col, filt);
  return form;
}

static void to_id(spc *c, spc_sb *b, const char *col, int form) {
  (void)c;
  if (form == 2) spc_sb_appendf(b, "sp_intern(sp_int(%s))", col);
  else spc_sb_appendf(b, "sp_intern(%s)", col);
}

static int val(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s) {
  if (c->ex || c->rc) return -1;
  if (e->type == SP_N_VAR) {
    int id = local_id(c, e, s);
    if (id < 0) return -1;
    const char *nat = 0;
    int f = spc_scope_form(s, id, &nat);
    spc_sb_appendall(b, f ? nat : spc_scope_slot(s, id, 0));
    return f;
  }
  ev(c, b, e, s);
  return 1;
}

static void order_key(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s, int desc) {
  const char *nat = 0;
  if (nat_of(c, e, s, &nat) == 2) {
    spc_sb_appendf(b, "%s%s", nat, desc ? " desc nulls last" : " nulls first");
    return;
  }
  int k = stored_var(c, e) ? alias(c, e, s, 0) : -1;
  if (k >= 0) {
    long long dtm = iri_id(c, XSD "dateTime"), str = iri_id(c, XSD "string");
    const char *d = desc ? " desc" : "";
    char t[32];
    snprintf(t, sizeof t, "tj%d_%d", s->xj->u, k);
    spc_sb_appendf(b, "(case %s.kind when 2 then 1 when 1 then 2 when 3 then 3 else 0 end)%s, ", t, d);
    spc_sb_appendf(b, "(case when %s.kind = 3 then case when %s.dbl is not null then 1 when %s.dt = %lld and %s.ts is not null then 2 when %s.dt = %lld then 3 else 4 end else 0 end)%s, ",
                   t, t, t, dtm, t, t, str, d);
    spc_sb_appendf(b, "coalesce(%s.num, case when %s.dbl <> 'NaN'::float8 then %s.dbl::numeric end)%s, ", t, t, t, d);
    spc_sb_appendf(b, "(case when %s.dt = %lld then %s.ts end)%s, %s.lex collate \"C\"%s, %s.dt%s, %s.lang%s", t, dtm, t, d, t, d, t, d, t, d);
    return;
  }
  spc_sb *t = spc_sb_new();
  ev(c, t, e, s);
  char *x = spc_fin(c, t);
  if (!x) return;
  const char *d = desc ? " desc" : "";
  spc_sb_appendf(b, "sp_okind(%s)%s, sp_ocls(%s)%s, sp_onum(%s)%s, sp_ots(%s)%s, (%s).v collate \"C\"%s, (%s).dt%s, (%s).lang%s", x, d, x, d,
                 x, d, x, d, x, d, x, d, x, d);
  spc_free(x);
}

static void order_key_slots(spc *c, spc_sb *b, const char *const *slots) {
  (void)c;
  spc_sb_appendall(b, slots[0]);
}

static void corr(spc *c, spc_sb *w, int id, const char *const *in, const char *const *o, int maybe, int site) {
  (void)c, (void)id, (void)site;
  if (maybe) spc_sb_appendf(w, " AND (%s IS NULL OR %s = %s)", o[0], in[0], o[0]);
  else spc_sb_appendf(w, " AND %s = %s", in[0], o[0]);
}

static void construct_valid(spc *c, spc_sb *b) {
  (void)c;
  spc_sb_appendall(b, "s IS NOT NULL AND p IS NOT NULL AND o IS NOT NULL AND (sp_v(s)).k IN (1, 2) AND (sp_v(p)).k = 1");
}

static void limit(spc *c, spc_sb *b, long long lim, long long off) {
  (void)c;
  if (lim >= 0) spc_sb_appendf(b, " LIMIT %lld", lim);
  if (off > 0) spc_sb_appendf(b, " OFFSET %lld", off);
}

const spc_dialect spd_pg = {"pg", SPC_PG, 1, {"", ""}, "true", "false", {"NULL::bigint", "NULL::bigint"}, ev, cond, term, slot_of,
                            const_slots, graph_slots, graph_match, bnode_slots, bool_term, agg, sample, order_key, order_key_slots, corr,
                            construct_valid, limit, val, agg_form, sample_val, to_id};
