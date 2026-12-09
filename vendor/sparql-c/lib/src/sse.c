#include "internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const char *const nnames[] = {
    "", "iri", "lit", "var", "bnode", "undef", "list", "path/", "path|", "path^", "path*", "path+", "path?", "path!",
    "group", "triple", "optional", "minus", "union", "graph", "service", "filter", "bind", "values", "subselect", "||",
    "&&", "=", "!=", "<", ">", "<=", ">=", "in", "notin", "+", "-", "*", "/", "!", "neg", "pos", "call", "func", "agg",
    "exists", "notexists", "as", "asc", "desc", "quads"};

static const char *const anames[] = {"bgp",   "path",  "join",  "leftjoin", "filter",  "union",   "graph", "extend", "minus",
                                     "table", "service", "group", "order",   "project", "distinct", "reduced", "slice"};

static const char *const fnames[] = {
    "", "str", "lang", "langMatches", "datatype", "bound", "iri", "uri", "bnode", "rand", "abs", "ceil", "floor",
    "round", "concat", "strlen", "ucase", "lcase", "encode_for_uri", "contains", "strstarts", "strends", "strbefore",
    "strafter", "year", "month", "day", "hours", "minutes", "seconds", "timezone", "tz", "now", "uuid", "struuid", "md5",
    "sha1", "sha256", "sha384", "sha512", "coalesce", "if", "strlang", "strdt", "sameTerm", "isIRI", "isURI", "isBlank",
    "isLiteral", "isNumeric", "regex", "substr", "replace"};

static const char *const gnames[] = {"", "count", "sum", "min", "max", "avg", "sample", "group_concat"};

static const char *const unames[] = {"",       "load", "clear",       "drop",        "create",       "add",
                                     "move",   "copy", "insertData",  "deleteData",  "deleteWhere",  "modify"};

SP_PUBLIC const char *sp_node_name(int type) {
  if (type > 0 && type < (int)(sizeof nnames / sizeof *nnames)) return nnames[type];
  if (type >= SP_A_BGP && type <= SP_A_SLICE) return anames[type - SP_A_BGP];
  return "?";
}

SP_PUBLIC const char *sp_func_name(int op) { return op > 0 && op < (int)(sizeof fnames / sizeof *fnames) ? fnames[op] : "?"; }

SP_PUBLIC const char *sp_agg_name(int op) { return op > 0 && op < (int)(sizeof gnames / sizeof *gnames) ? gnames[op] : "?"; }

SP_PUBLIC const char *sp_op_name(int kind) { return kind > 0 && kind < (int)(sizeof unames / sizeof *unames) ? unames[kind] : "?"; }

static int walk(const sp_node *n, const sp_node *parent, int depth, sp_visit_fn pre, sp_visit_fn post, void *ctx) {
  if (!n) return 0;
  int r = pre ? pre(n, parent, depth, ctx) : 0;
  if (r < 0) return r;
  if (r == 0) {
    for (int i = 0; i < n->nkids; i++) {
      int k = walk(n->kids[i], n, depth + 1, pre, post, ctx);
      if (k < 0) return k;
    }
  }
  return post ? post(n, parent, depth, ctx) : 0;
}

SP_PUBLIC int sp_walk(const sp_node *n, sp_visit_fn pre, sp_visit_fn post, void *ctx) {
  int r = walk(n, 0, 0, pre, post, ctx);
  return r < 0 ? r : 0;
}

typedef struct {
  const sp_alloc *al;
  char *b;
  size_t n, cap;
  int oom;
} sb;

static void put(sb *s, const char *x, size_t n) {
  if (s->oom) return;
  if (s->n + n + 1 > s->cap) {
    size_t cap = s->cap ? s->cap : 256;
    while (cap < s->n + n + 1) cap *= 2;
    char *b = s->al->realloc(s->b, cap);
    if (!b) {
      s->oom = 1;
      return;
    }
    s->b = b;
    s->cap = cap;
  }
  memcpy(s->b + s->n, x, n);
  s->n += n;
  s->b[s->n] = 0;
}

static void puts_(sb *s, const char *x) { put(s, x, strlen(x)); }

static void putf(sb *s, const char *fmt, ...) {
  char b[64];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  if (n > 0) put(s, b, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1);
}

static void quoted(sb *s, const char *x, int n) {
  put(s, "\"", 1);
  for (int i = 0; i < n; i++) {
    char c = x[i];
    if (c == '"' || c == '\\') put(s, "\\", 1), put(s, &c, 1);
    else if (c == '\n') put(s, "\\n", 2);
    else if (c == '\r') put(s, "\\r", 2);
    else if (c == '\t') put(s, "\\t", 2);
    else put(s, &c, 1);
  }
  put(s, "\"", 1);
}

static void sse(sb *s, const sp_node *n);

static void sse_query(sb *s, const sp_query *q) {
  static const char *forms[] = {"", "select", "construct", "describe", "ask"};
  putf(s, "(query %s", forms[q->form > 0 && q->form < 5 ? q->form : 0]);
  if (q->distinct) puts_(s, q->distinct == 1 ? " distinct" : " reduced");
  if (q->star) puts_(s, " *");
  const sp_node *parts[] = {q->proj, q->construct, q->describe, q->from, q->from_named, q->where, q->group_by, q->having, q->order_by, q->values};
  const char *names[] = {"project", "template", "describe", "from", "from-named", "where", "group-by", "having", "order-by", "values"};
  for (int i = 0; i < 10; i++)
    if (parts[i]) {
      putf(s, " (%s ", names[i]);
      sse(s, parts[i]);
      puts_(s, ")");
    }
  if (q->limit >= 0) putf(s, " (limit %lld)", q->limit);
  if (q->offset >= 0) putf(s, " (offset %lld)", q->offset);
  puts_(s, ")");
}

static void sse(sb *s, const sp_node *n) {
  if (!n) {
    puts_(s, "nil");
    return;
  }
  switch (n->type) {
  case SP_N_IRI:
    put(s, "<", 1);
    put(s, n->s, (size_t)n->sn);
    put(s, ">", 1);
    return;
  case SP_N_LIT:
    quoted(s, n->s, n->sn);
    if (n->lang) puts_(s, "@"), puts_(s, n->lang);
    else if (n->dt) puts_(s, "^^<"), puts_(s, n->dt), puts_(s, ">");
    return;
  case SP_N_VAR: puts_(s, "?"), put(s, n->s, (size_t)n->sn); return;
  case SP_N_BNODE: puts_(s, "_:"), put(s, n->s, (size_t)n->sn); return;
  case SP_N_UNDEF: puts_(s, "UNDEF"); return;
  case SP_N_SUBSELECT: sse_query(s, n->sub); return;
  default: break;
  }
  put(s, "(", 1);
  if (n->type == SP_N_CALL) puts_(s, sp_func_name(n->op));
  else if (n->type == SP_N_AGG) puts_(s, sp_agg_name(n->op));
  else if (n->type == SP_N_FUNC) puts_(s, "<"), put(s, n->s, (size_t)n->sn), puts_(s, ">");
  else puts_(s, sp_node_name(n->type));
  if (n->flags & SP_NF_DISTINCT) puts_(s, " distinct");
  if (n->flags & SP_NF_SILENT) puts_(s, " silent");
  if (n->type == SP_N_AGG && (n->flags & SP_NF_STAR)) puts_(s, " *");
  if (n->type == SP_N_AGG && n->s) puts_(s, " (separator "), quoted(s, n->s, n->sn), puts_(s, ")");
  if (n->type == SP_A_SLICE) putf(s, " %lld %lld", n->offset, n->limit);
  for (int i = 0; i < n->nkids; i++) {
    put(s, " ", 1);
    sse(s, n->kids[i]);
  }
  put(s, ")", 1);
}

SP_PUBLIC char *sp_sse(const sp_node *n, const sp_alloc *a) {
  sb s = {a ? a : &sp_default_alloc, 0, 0, 0, 0};
  sse(&s, n);
  if (s.oom) {
    s.al->free(s.b);
    return 0;
  }
  return s.b;
}

static void gref(sb *s, const sp_graphref *g) {
  switch (g->kind) {
  case SP_G_DEFAULT: puts_(s, " default"); break;
  case SP_G_NAMED: puts_(s, " named"); break;
  case SP_G_ALL: puts_(s, " all"); break;
  case SP_G_IRI: puts_(s, " <"), puts_(s, g->iri), puts_(s, ">"); break;
  default: puts_(s, " -"); break;
  }
}

SP_PUBLIC char *sp_request_sse(const sp_request *r, int algebra, const sp_alloc *a) {
  sb s = {a ? a : &sp_default_alloc, 0, 0, 0, 0};
  if (r->kind == SP_REQ_QUERY) {
    if (algebra) sse(&s, r->query->algebra);
    else sse_query(&s, r->query);
  } else {
    puts_(&s, "(update");
    for (int i = 0; i < r->nops; i++) {
      const sp_op *o = &r->ops[i];
      putf(&s, "\n  (%s", sp_op_name(o->kind));
      if (o->silent) puts_(&s, " silent");
      if (o->iri) puts_(&s, " <"), puts_(&s, o->iri), puts_(&s, ">");
      if (o->source.kind) gref(&s, &o->source);
      if (o->target.kind) gref(&s, &o->target);
      if (o->with) puts_(&s, " (with <"), puts_(&s, o->with), puts_(&s, ">)");
      const sp_node *parts[] = {o->del, o->ins, o->using_default, o->using_named, algebra ? o->algebra : o->where};
      const char *names[] = {"delete", "insert", "using", "using-named", "where"};
      for (int k = 0; k < 5; k++)
        if (parts[k]) {
          putf(&s, " (%s ", names[k]);
          sse(&s, parts[k]);
          puts_(&s, ")");
        }
      puts_(&s, ")");
    }
    puts_(&s, ")");
  }
  if (s.oom) {
    s.al->free(s.b);
    return 0;
  }
  return s.b;
}

typedef struct {
  const sp_alloc *al;
  const char **names;
  int *maybe;
  int n, cap, oom;
} vl;

static int vl_find(const vl *v, const char *s) {
  for (int i = 0; i < v->n; i++)
    if (!strcmp(v->names[i], s)) return i;
  return -1;
}

static void vl_put(vl *v, const char *s, int maybe) {
  int i = vl_find(v, s);
  if (i >= 0) {
    if (!maybe) v->maybe[i] = 0;
    return;
  }
  if (v->oom) return;
  if (v->n == v->cap) {
    int cap = v->cap ? v->cap * 2 : 8;
    const char **nn = v->al->realloc((void *)v->names, sizeof *nn * (size_t)cap);
    if (!nn) {
      v->oom = 1;
      return;
    }
    v->names = nn;
    int *mm = v->al->realloc(v->maybe, sizeof *mm * (size_t)cap);
    if (!mm) {
      v->oom = 1;
      return;
    }
    v->maybe = mm;
    v->cap = cap;
  }
  v->names[v->n] = s;
  v->maybe[v->n++] = maybe;
}

static void vl_free(vl *v) {
  v->al->free((void *)v->names);
  v->al->free(v->maybe);
  v->names = 0;
  v->maybe = 0;
  v->n = v->cap = 0;
}

static void vars(vl *v, const sp_node *n);

static void sub(vl *v, const sp_node *n, vl *out) {
  *out = (vl){v->al, 0, 0, 0, 0, 0};
  vars(out, n);
  if (out->oom) v->oom = 1;
}

static void term_vars(vl *v, const sp_node *n) {
  if (n->type == SP_N_VAR) vl_put(v, n->s, 0);
}

static void vars(vl *v, const sp_node *n) {
  vl a, b;
  switch (n->type) {
  case SP_A_BGP:
    for (int i = 0; i < n->nkids; i++)
      for (int k = 0; k < 3; k++) term_vars(v, n->kids[i]->kids[k]);
    return;
  case SP_A_PATH:
    term_vars(v, n->kids[0]);
    term_vars(v, n->kids[2]);
    return;
  case SP_A_JOIN:
    vars(v, n->kids[0]);
    vars(v, n->kids[1]);
    return;
  case SP_A_LEFTJOIN:
    vars(v, n->kids[0]);
    sub(v, n->kids[1], &b);
    for (int i = 0; i < b.n; i++) vl_put(v, b.names[i], vl_find(v, b.names[i]) >= 0 ? v->maybe[vl_find(v, b.names[i])] : 1);
    vl_free(&b);
    return;
  case SP_A_UNION:
    sub(v, n->kids[0], &a);
    sub(v, n->kids[1], &b);
    for (int i = 0; i < a.n; i++) {
      int j = vl_find(&b, a.names[i]);
      vl_put(v, a.names[i], a.maybe[i] || j < 0 || b.maybe[j]);
    }
    for (int i = 0; i < b.n; i++)
      if (vl_find(&a, b.names[i]) < 0) vl_put(v, b.names[i], 1);
    vl_free(&a);
    vl_free(&b);
    return;
  case SP_A_GRAPH:
  case SP_A_SERVICE:
    if (n->type == SP_A_GRAPH) term_vars(v, n->kids[0]);
    vars(v, n->kids[1]);
    return;
  case SP_A_EXTEND: {
    vars(v, n->kids[0]);
    const sp_node *e = n->kids[2];
    int certain = e->type == SP_N_IRI || e->type == SP_N_LIT || (e->type == SP_N_VAR && vl_find(v, e->s) >= 0 && !v->maybe[vl_find(v, e->s)]);
    vl_put(v, n->kids[1]->s, !certain);
    return;
  }
  case SP_A_FILTER:
  case SP_A_MINUS:
  case SP_A_ORDER:
  case SP_A_DISTINCT:
  case SP_A_REDUCED:
  case SP_A_SLICE: vars(v, n->kids[0]); return;
  case SP_A_TABLE: {
    const sp_node *vs = n->kids[0];
    for (int i = 0; i < vs->nkids; i++) {
      int maybe = n->nkids == 1;
      for (int r = 1; r < n->nkids; r++)
        if (n->kids[r]->kids[i]->type == SP_N_UNDEF) maybe = 1;
      vl_put(v, vs->kids[i]->s, maybe);
    }
    return;
  }
  case SP_A_GROUP: {
    sub(v, n->kids[0], &a);
    const sp_node *keys = n->kids[1], *aggs = n->kids[2];
    for (int i = 0; i < keys->nkids; i++)
      if (keys->kids[i]->type == SP_N_VAR) {
        int j = vl_find(&a, keys->kids[i]->s);
        vl_put(v, keys->kids[i]->s, j < 0 || a.maybe[j]);
      }
    for (int i = 0; i < aggs->nkids; i++) {
      const sp_node *ag = aggs->kids[i]->kids[0];
      vl_put(v, aggs->kids[i]->kids[1]->s, ag->op != SP_AGG_COUNT);
    }
    vl_free(&a);
    return;
  }
  case SP_A_PROJECT: {
    sub(v, n->kids[0], &a);
    const sp_node *pv = n->kids[1];
    for (int i = 0; i < pv->nkids; i++) {
      int j = vl_find(&a, pv->kids[i]->s);
      vl_put(v, pv->kids[i]->s, j < 0 || a.maybe[j]);
    }
    vl_free(&a);
    return;
  }
  default: return;
  }
}

SP_PUBLIC int sp_vars(const sp_node *alg, const char ***names, int **maybe, int *n, const sp_alloc *a) {
  vl v = {a ? a : &sp_default_alloc, 0, 0, 0, 0, 0};
  *names = 0;
  *maybe = 0;
  *n = 0;
  if (alg) vars(&v, alg);
  if (v.oom) {
    vl_free(&v);
    return SP_NOMEM;
  }
  *names = v.names;
  *maybe = v.maybe;
  *n = v.n;
  return SP_OK;
}
