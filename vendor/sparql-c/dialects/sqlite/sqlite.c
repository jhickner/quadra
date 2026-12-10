#include "spd_sqlite.h"

#include <stdio.h>
#include <string.h>

#define XSD "http://www.w3.org/2001/XMLSchema#"

static const char *const FNAME[] = {
    0,           "str",       "lang",      "langmatches", "datatype", "bound",    "iri",       "uri",       "bnode",
    "rand",      "abs",       "ceil",      "floor",       "round",    "concat",   "strlen",    "ucase",     "lcase",
    "encode_for_uri", "contains", "strstarts", "strends", "strbefore", "strafter", "year",     "month",     "day",
    "hours",     "minutes",   "seconds",   "timezone",    "tz",       "now",      "uuid",      "struuid",   "md5",
    "sha1",      "sha256",    "sha384",    "sha512",      "coalesce", "if",       "strlang",   "strdt",     "sameterm",
    "isiri",     "isuri",     "isblank",   "isliteral",   "isnumeric", "regex",   "substr",    "replace"};

static char *unsupported_fn_msg(const char *iri) {
  return spc_mprintf("unsupported: function <%s> (SPARQL 1.1 \xC2\xA7" "17.5 defines casts of one argument to seven "
                     "datatypes; \xC2\xA7" "17.6 extension functions are not provided, PLAN \xC2\xA7" "1)",
                     iri);
}

int spd_sqlite_const_k(spc *c, const sp_node *n, long long *k) {
  if (n->type == SP_N_IRI) {
    *k = SPD_K_IRI;
    return 1;
  }
  const char *t;
  int lang = 0;
  char low[256];
  if (n->lang) {
    int tn = (int)strlen(n->lang);
    if (tn >= (int)sizeof low) return spc_error(c, spc_mprintf("limit: language tag longer than 255 bytes"));
    for (int i = 0; i <= tn; i++) low[i] = (n->lang[i] >= 'A' && n->lang[i] <= 'Z') ? (char)(n->lang[i] + 32) : n->lang[i];
    t = low;
    lang = 1;
  } else if (n->dt) {
    t = n->dt;
  } else {
    *k = SPD_K_STRING;
    return 1;
  }
  const spd_sqlite_host *h = c->dctx;
  int rc = h->kcode(h->ctx, t, (int)strlen(t), lang, k);
  if (rc == SPC_NOMEM) return spc_oom(c);
  if (rc) return spc_error(c, spc_mprintf("limit: type id hash collision between two datatype IRIs or language tags (PLAN \xC2\xA7" "1)"));
  return 1;
}

static void expr(spc *c, spc_sb *b, const sp_node *n, const spc_scope *s);

static void args(spc *c, spc_sb *b, const char *fn, const sp_node *n, const spc_scope *s) {
  spc_sb_appendf(b, "%s(", fn);
  for (int i = 0; i < n->nkids; i++) {
    if (i) spc_sb_appendall(b, ", ");
    expr(c, b, n->kids[i], s);
  }
  spc_sb_appendchar(b, 1, ')');
}

static const char *bin_fn(int t) {
  switch (t) {
  case SP_N_OR: return "vkg_or";
  case SP_N_AND: return "vkg_and";
  case SP_N_EQ: return "vkg_eq";
  case SP_N_NE: return "vkg_ne";
  case SP_N_LT: return "vkg_lt";
  case SP_N_GT: return "vkg_gt";
  case SP_N_LE: return "vkg_le";
  case SP_N_GE: return "vkg_ge";
  case SP_N_ADD: return "vkg_add";
  case SP_N_SUB: return "vkg_sub";
  case SP_N_MUL: return "vkg_mul";
  case SP_N_DIV: return "vkg_div";
  case SP_N_NOT: return "vkg_not";
  case SP_N_NEG: return "vkg_neg";
  case SP_N_POS: return "vkg_pos";
  }
  return 0;
}

static const char *const CASTS[] = {"string", "boolean", "double", "float", "decimal", "integer", "dateTime"};

static void in_expr(spc *c, spc_sb *b, const sp_node *n, const spc_scope *s, int from) {
  int notin = n->type == SP_N_NOTIN;
  if (from == n->nkids) {
    spc_sb_appendf(b, "vkg_term(%d, '%s')", SPD_K_BOOLEAN, notin ? "true" : "false");
    return;
  }
  if (from < n->nkids - 1) spc_sb_appendf(b, "%s(", notin ? "vkg_and" : "vkg_or");
  spc_sb_appendf(b, "%s(", notin ? "vkg_ne" : "vkg_eq");
  expr(c, b, n->kids[0], s);
  spc_sb_appendall(b, ", ");
  expr(c, b, n->kids[from], s);
  spc_sb_appendchar(b, 1, ')');
  if (from < n->nkids - 1) {
    spc_sb_appendall(b, ", ");
    in_expr(c, b, n, s, from + 1);
    spc_sb_appendchar(b, 1, ')');
  }
}

static void call_expr(spc *c, spc_sb *b, const sp_node *n, const spc_scope *s) {
  const char *rn = s->rn ? s->rn : "NULL";
  switch (n->op) {
  case SP_F_BOUND: {
    char *sl[2];
    int has = spc_var_slots(c, s, spc_var_id(c, n->kids[0]), sl);
    spc_sb_appendf(b, "vkg_term(%d, CASE WHEN %s IS NULL THEN 'false' ELSE 'true' END)", SPD_K_BOOLEAN, has ? sl[0] : "NULL");
    if (has) spc_var_slots_free(c, sl);
    return;
  }
  case SP_F_IF:
    spc_sb_appendall(b, "CASE vkg_ebv(");
    expr(c, b, n->kids[0], s);
    spc_sb_appendall(b, ") WHEN 1 THEN ");
    expr(c, b, n->kids[1], s);
    spc_sb_appendall(b, " WHEN 0 THEN ");
    expr(c, b, n->kids[2], s);
    spc_sb_appendall(b, " END");
    return;
  case SP_F_COALESCE:
    if (!n->nkids) spc_sb_appendall(b, "NULL");
    else if (n->nkids == 1) expr(c, b, n->kids[0], s);
    else args(c, b, "coalesce", n, s);
    return;
  case SP_F_IRI:
  case SP_F_URI: {
    spc_sb_appendall(b, "vkg_iri_of(");
    expr(c, b, n->kids[0], s);
    const char *base = c->q ? c->q->base : 0;
    if (base) spc_sb_appendf(b, ", ?%d)", spc_param(c, base, (int)strlen(base)));
    else spc_sb_appendall(b, ", NULL)");
    return;
  }
  case SP_F_BNODE:
    if (!n->nkids) {
      spc_sb_appendf(b, "vkg_term(%d, 'q' || %s || '#%d')", SPD_K_BNODE, rn, ++c->sites);
    } else {
      spc_sb_appendall(b, "vkg_bnode_of(");
      expr(c, b, n->kids[0], s);
      spc_sb_appendf(b, ", %s)", rn);
    }
    return;
  case SP_F_RAND: spc_sb_appendf(b, "vkg_rand(%lld, %d, %s)", c->seed, ++c->sites, rn); return;
  case SP_F_UUID:
  case SP_F_STRUUID: spc_sb_appendf(b, "vkg_uuid(%lld, %d, %s, %d)", c->seed, ++c->sites, rn, n->op == SP_F_UUID); return;
  case SP_F_NOW: spc_sb_appendf(b, "vkg_term(%d, ?%d)", SPD_K_DATETIME, c->now); return;
  case SP_F_ISURI: args(c, b, "vkg_isiri", n, s); return;
  }
  char fn[32];
  snprintf(fn, sizeof fn, "vkg_%s", FNAME[n->op]);
  args(c, b, fn, n, s);
}

static void expr(spc *c, spc_sb *b, const sp_node *n, const spc_scope *s) {
  if (c->rc) return;
  const char *f = bin_fn(n->type);
  if (f) {
    args(c, b, f, n, s);
    return;
  }
  switch (n->type) {
  case SP_N_VAR: {
    char *sl[2];
    if (spc_var_slots(c, s, spc_var_id(c, n), sl)) {
      spc_sb_appendf(b, "vkg_term(%s, %s)", sl[0], sl[1]);
      spc_var_slots_free(c, sl);
    } else {
      spc_sb_appendall(b, "NULL");
    }
    return;
  }
  case SP_N_IRI:
  case SP_N_LIT: {
    long long k;
    if (!spd_sqlite_const_k(c, n, &k)) return;
    spc_sb_appendf(b, "vkg_term(%lld, ?%d)", k, spc_param(c, n->s, n->sn));
    return;
  }
  case SP_N_IN:
  case SP_N_NOTIN: in_expr(c, b, n, s, 1); return;
  case SP_N_CALL: call_expr(c, b, n, s); return;
  case SP_N_FUNC: {
    int cast = -1;
    if (!strncmp(n->s, XSD, strlen(XSD)))
      for (int i = 0; i < (int)(sizeof CASTS / sizeof *CASTS); i++)
        if (!strcmp(n->s + strlen(XSD), CASTS[i])) cast = i;
    if (cast < 0 || n->nkids != 1 || (n->flags & SP_NF_DISTINCT)) {
      spc_sb_appendf(b, "vkg_unsupported_fn(?%d)", spc_param(c, n->s, n->sn));
      if (!c->deferr && !(c->deferr = unsupported_fn_msg(n->s))) spc_oom(c);
      return;
    }
    spc_sb_appendall(b, "vkg_cast(");
    expr(c, b, n->kids[0], s);
    spc_sb_appendf(b, ", ?%d)", spc_param(c, n->s, n->sn));
    return;
  }
  case SP_N_EXISTS:
  case SP_N_NOTEXISTS: spc_exists(c, b, n, s); return;
  case SP_N_AGG: spc_error(c, spc_mprintf("internal: aggregate outside its grouping")); return;
  }
  spc_error(c, spc_mprintf("internal: unexpected expression node %d", n->type));
}

static void cond(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s) {
  spc_sb_appendall(b, "vkg_ebv(");
  expr(c, b, e, s);
  spc_sb_appendall(b, ") = 1");
}

static void term(spc *c, spc_sb *b, const char *const *slots) {
  (void)c;
  spc_sb_appendf(b, "vkg_term(%s, %s)", slots[0], slots[1]);
}

static void slot_of(spc *c, spc_sb *b, const char *t, int slot) {
  (void)c;
  spc_sb_appendf(b, slot ? "vkg_v(%s)" : "vkg_k(%s)", t);
}

static int const_slots(spc *c, spc_sb *b, const sp_node *t) {
  long long k;
  if (!spd_sqlite_const_k(c, t, &k)) return 0;
  spc_sb_appendf(b, "%lld, ?%d", k, spc_param(c, t->s, t->sn));
  return 1;
}

static void graph_slots(spc *c, spc_sb *b, const char *gv, int id) {
  (void)c;
  if (id >= 0) spc_sb_appendf(b, "%d AS v%dk, %s AS v%dv", SPD_K_IRI, id, gv, id);
  else spc_sb_appendf(b, "%d, %s", SPD_K_IRI, gv);
}

static void graph_match(spc *c, spc_sb *b, const char *const *slots, const char *gv) {
  (void)c;
  spc_sb_appendf(b, "(%s IS NULL OR (%s = %d AND %s = %s))", slots[0], slots[0], SPD_K_IRI, slots[1], gv);
}

static void bnode_slots(spc *c, spc_sb *b, const char *rn, const char *label) {
  (void)c;
  spc_sb_appendf(b, "%d, 'c' || %s || '_' || ", SPD_K_BNODE, rn);
  spc_lit(b, label);
}

static void bool_term(spc *c, spc_sb *b, const char *cnd) {
  (void)c;
  spc_sb_appendf(b, "vkg_term(%d, CASE WHEN %s THEN 'true' ELSE 'false' END)", SPD_K_BOOLEAN, cnd);
}

static void agg(spc *c, spc_sb *b, const sp_node *n, const spc_scope *s, const spc_rel *r, const char *G, const char *filt, int graphwise) {
  int dist = n->flags & SP_NF_DISTINCT;
  if (n->op == SP_AGG_COUNT) {
    spc_sb_appendf(b, "vkg_term(%d, count(", SPD_K_INTEGER);
    if (!(n->flags & SP_NF_STAR)) {
      spc_sb_appendall(b, dist ? "DISTINCT " : "");
      expr(c, b, n->kids[0], s);
    } else if (dist) {
      spc_sb_appendall(b, "DISTINCT vkg_tuple(");
      for (int j = 0; j < r->nv; j++) spc_sb_appendf(b, "%s%s.v%dk, %s.v%dv", j ? ", " : "", G, r->v[j], G, r->v[j]);
      spc_sb_appendall(b, ")");
    } else {
      spc_sb_appendall(b, graphwise ? "m_" : "*");
    }
    spc_sb_appendf(b, ")%s)", filt);
  } else if (n->op == SP_AGG_GROUP_CONCAT) {
    spc_sb_appendf(b, "vkg_agg_gc(%svkg_gc_arg(", dist ? "DISTINCT " : "");
    expr(c, b, n->kids[0], s);
    if (n->s) spc_sb_appendf(b, ", ?%d))%s", spc_param(c, n->s, n->sn), filt);
    else spc_sb_appendf(b, ", ' '))%s", filt);
  } else {
    static const char *const fn[] = {0, 0, "sum", "min", "max", "avg", "sample"};
    spc_sb_appendf(b, "vkg_agg_%s(%s", fn[n->op], dist ? "DISTINCT " : "");
    expr(c, b, n->kids[0], s);
    spc_sb_appendf(b, ")%s", filt);
  }
}

static void sample(spc *c, spc_sb *b, const char *const *slots, const char *filt) {
  (void)c;
  spc_sb_appendf(b, "vkg_agg_sample(vkg_term(%s, %s))%s", slots[0], slots[1], filt);
}

static void order_key(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s, int desc) {
  if (e->type == SP_N_VAR) {
    int id = spc_var_id(c, e);
    const char *k = spc_scope_slot(s, id, 0), *v = spc_scope_slot(s, id, 1);
    if (k) spc_sb_appendf(b, "vkg_order_key(%s, %s)", k, v);
    else spc_sb_appendall(b, "NULL");
  } else {
    spc_sb_appendall(b, "vkg_order_key(");
    expr(c, b, e, s);
    spc_sb_appendchar(b, 1, ')');
  }
  spc_sb_appendall(b, desc ? " DESC" : " ASC");
}

static void order_key_slots(spc *c, spc_sb *b, const char *const *slots) {
  (void)c;
  spc_sb_appendf(b, "vkg_order_key(%s, %s)", slots[0], slots[1]);
}

static void corr(spc *c, spc_sb *w, int id, const char *const *in, const char *const *o, int maybe, int site) {
  const char *nm = spc_var_name(c, id);
  int pn = spc_param(c, nm + 1, (int)strlen(nm + 1));
  if (maybe)
    spc_sb_appendf(w, " AND (%s IS NULL OR (%s = vkg_exists_guard(%s, %d, ?%d) AND %s = %s))", o[0], in[0], o[0], site, pn, in[1], o[1]);
  else
    spc_sb_appendf(w, " AND %s = vkg_exists_guard(%s, %d, ?%d) AND %s = %s", in[0], o[0], site, pn, in[1], o[1]);
}

static void construct_valid(spc *c, spc_sb *b) {
  (void)c;
  spc_sb_appendf(b, "sk IN (%d, %d) AND pk = %d AND ok IS NOT NULL AND sv IS NOT NULL AND pv IS NOT NULL AND ov IS NOT NULL", SPD_K_IRI,
                 SPD_K_BNODE, SPD_K_IRI);
}

static void limit(spc *c, spc_sb *b, long long lim, long long off) {
  (void)c;
  if (lim >= 0 || off >= 0) spc_sb_appendf(b, " LIMIT %lld OFFSET %lld", lim >= 0 ? lim : -1, off >= 0 ? off : 0);
}

const spc_dialect spd_sqlite = {
    "sqlite", SPC_SQLITE, 2, {"k", "v"}, "1", "0", {"NULL", "NULL"}, expr, cond, term, slot_of, const_slots, graph_slots, graph_match,
    bnode_slots, bool_term, agg, sample, order_key, order_key_slots, corr, construct_valid, limit, 0, 0, 0, 0};
