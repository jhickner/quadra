#define S_THIS "urn:x-quadra-shacl:this"
#define S_VALUE "urn:x-quadra-shacl:value"
#define ID_THIS "-7291000000000000001"
#define ID_VALUE "-7291000000000000002"

typedef struct {
  const char *name;
  int kind;
  const char *s, *dt, *lang;
} bind;

typedef struct {
  qcx *x;
  bind *b;
  int nb;
  const char *err;
  const sp_node *root;
} walkc;

static void ensure_sentinel(pgc *c, const char *iri, long long id) {
  for (int i = 0; i < c->nconst; i++)
    if (c->consts[i].k == 1 && !strcmp(c->consts[i].v, iri)) return;
  if (c->nconst == c->cconst) {
    c->cconst = c->cconst ? c->cconst * 2 : 32;
    c->consts = xrealloc(c->consts, sizeof *c->consts * (size_t)c->cconst);
  }
  c->consts[c->nconst++] = (cterm){1, pdup(c, iri), pdup(c, ""), pdup(c, ""), id};
}

static int sparql_prepare(qcx *x) {
  if (!x->sp) return cx_fail(x, 500, "SHACL-SPARQL needs a sparql-c handle");
  pgc *c = (pgc *)x->sp;
  ensure_sentinel(c, S_THIS, -7291000000000000001LL);
  ensure_sentinel(c, S_VALUE, -7291000000000000002LL);
  return 1;
}

static void prefixes(qcx *x, int node, sp_prefix **out, int *n) {
  const rdfg *g = x->g;
  ivec ps = {0}, ds = {0}, im = {0};
  rg_objs(g, node, SH(g, "prefixes"), &ps);
  int imports = rg_iri(g, "http://www.w3.org/2002/07/owl#imports");
  for (int i = 0; i < ps.n && ps.n < 1024; i++) {
    rg_objs(g, ps.v[i], imports, &im);
    for (int j = 0; j < im.n; j++) {
      int dup = 0;
      for (int k = 0; k < ps.n && !dup; k++) dup = ps.v[k] == im.v[j];
      if (!dup) iv_push(&ps, im.v[j]);
    }
    rg_objs(g, ps.v[i], SH(g, "declare"), &ds);
    for (int j = 0; j < ds.n; j++) {
      int pf = rg_obj(g, ds.v[j], SH(g, "prefix")), ns = rg_obj(g, ds.v[j], SH(g, "namespace"));
      if (pf < 0 || ns < 0) continue;
      *out = xrealloc(*out, sizeof **out * (size_t)(*n + 1));
      (*out)[(*n)++] = (sp_prefix){g->t[pf].lex, g->t[ns].lex, 0};
    }
  }
  iv_free(&ps);
  iv_free(&ds);
  iv_free(&im);
}

static const bind *find_bind(walkc *w, const sp_node *n) {
  if (n->type != SP_N_VAR) return 0;
  for (int i = 0; i < w->nb; i++)
    if ((int)strlen(w->b[i].name) == n->sn && !strncmp(w->b[i].name, n->s, (size_t)n->sn)) return &w->b[i];
  return 0;
}

static int has_var(const sp_node *list, const char *name) {
  for (int i = 0; list && i < list->nkids; i++) {
    const sp_node *k = list->kids[i];
    if (k->type == SP_N_VAR && (int)strlen(name) == k->sn && !strncmp(name, k->s, (size_t)k->sn)) return 1;
  }
  return 0;
}

static void check(walkc *w, const sp_node *n) {
  if (!n || w->err) return;
  switch (n->type) {
  case SP_A_MINUS: w->err = "MINUS is not allowed in SHACL-SPARQL"; return;
  case SP_A_SERVICE: w->err = "SERVICE is not allowed in SHACL-SPARQL"; return;
  case SP_A_TABLE: w->err = "VALUES is not allowed in SHACL-SPARQL"; return;
  case SP_A_EXTEND:
    if (n->nkids > 1 && find_bind(w, n->kids[1])) {
      w->err = "AS cannot assign a pre-bound variable";
      return;
    }
    break;
  case SP_A_PROJECT:
    if (n != w->root && n->nkids > 1 && !has_var(n->kids[1], "this")) {
      w->err = "subquery must project $this";
      return;
    }
    break;
  default: break;
  }
  for (int i = 0; i < n->nkids; i++) check(w, n->kids[i]);
}

static void unproject(walkc *w, sp_node *n) {
  if (!n) return;
  if (n->type == SP_A_PROJECT && n->nkids > 1 && n->kids[1] && n->kids[1]->type == SP_N_LIST) {
    sp_node *l = n->kids[1];
    int k = 0;
    for (int i = 0; i < l->nkids; i++)
      if (!find_bind(w, l->kids[i])) l->kids[k++] = l->kids[i];
    l->nkids = k;
  }
  for (int i = 0; i < n->nkids; i++) unproject(w, n->kids[i]);
}

static void subst(walkc *w, sp_node *n) {
  if (!n) return;
  if (n->type == SP_N_CALL && n->op == SP_F_BOUND && n->nkids == 1 && find_bind(w, n->kids[0])) {
    n->type = SP_N_LIT;
    n->s = "true";
    n->sn = 4;
    n->dt = NS_XSD "boolean";
    n->lang = 0;
    n->nkids = 0;
    return;
  }
  const bind *b = find_bind(w, n);
  if (b) {
    n->type = b->kind == TK_IRI ? SP_N_IRI : SP_N_LIT;
    n->s = (char *)b->s;
    n->sn = (int)strlen(b->s);
    n->dt = b->kind == TK_LIT && b->dt && strcmp(b->dt, NS_XSD "string") && !(b->lang && b->lang[0]) ? (char *)b->dt : 0;
    n->lang = b->kind == TK_LIT && b->lang && b->lang[0] ? (char *)b->lang : 0;
    return;
  }
  for (int i = 0; i < n->nkids; i++) subst(w, n->kids[i]);
}

static const sp_node *root_project(const sp_node *n) {
  while (n && (n->type == SP_A_SLICE || n->type == SP_A_DISTINCT || n->type == SP_A_REDUCED)) n = n->kids[0];
  return n && n->type == SP_A_PROJECT ? n : 0;
}

static char *replace_all(qarena *a, const char *s, const char *from, const char *to) {
  sbuf b = {0};
  size_t fl = strlen(from);
  const char *p;
  while ((p = strstr(s, from))) {
    sb_putn(&b, s, (size_t)(p - s));
    sb_put(&b, to);
    s = p + fl;
  }
  sb_put(&b, s);
  return sb_arena(a, &b);
}

static char *rt_expr(qarena *a, const char *col) {
  sbuf b = {0};
  sb_printf(&b, "(select row(t9.kind, t9.lex, coalesce(d9.lex, ''), t9.lang)::rt from %c t9 left join %c d9 on d9.id = t9.dt where t9.id = %s)", MK_T, MK_T, col);
  return sb_arena(a, &b);
}

static void add_bind(walkc *w, const char *name, int kind, const char *s, const char *dt, const char *lang) {
  w->b = xrealloc(w->b, sizeof *w->b * (size_t)(w->nb + 1));
  w->b[w->nb++] = (bind){name, kind, s, dt, lang};
}

QI const char *sparql_cons_sql(qcx *x, qshape *s, qcons *c, const char *F, const char *V) {
  const rdfg *g = x->g;
  if (!x->sp_ready) {
    if (!sparql_prepare(x)) return 0;
    x->sp_ready = 1;
  }
  int ask = c->comp == C_CUSTOM && c->ask;
  int value_is_this = c->comp == C_CUSTOM && !s->prop && !ask;
  const char *text = c->query;
  if (s->prop) {
    sbuf p = {0};
    path_sparql(&p, g, s->path);
    text = replace_all(&x->a, text, "$PATH", p.p);
    sb_free(&p);
  }
  sp_prefix *pf = 0;
  int npf = 0;
  prefixes(x, c->node, &pf, &npf);
  sp_options so = {0};
  so.prefixes = pf;
  so.nprefixes = npf;
  so.accept = SP_ACCEPT_QUERY;
  sp_query *q = 0;
  sp_error e;
  memset(&e, 0, sizeof e);
  int rc = sp_parse_query(text, (int)strlen(text), &so, &q, &e);
  free(pf);
  if (rc != SP_OK) {
    sbuf n = {0};
    rg_nt_buf(&n, g, c->node >= 0 ? c->node : s->node);
    cx_fail(x, 400, "SPARQL syntax error in %s at %d:%d: %s", n.p, e.line, e.col, e.msg);
    sb_free(&n);
    return 0;
  }
  if ((ask && q->form != SP_Q_ASK) || (!ask && q->form != SP_Q_SELECT)) {
    sp_query_free(q);
    cx_fail(x, 400, "SHACL-SPARQL validator has the wrong query form");
    return 0;
  }
  walkc w = {x, 0, 0, 0, root_project(q->algebra)};
  add_bind(&w, "this", TK_IRI, S_THIS, 0, 0);
  if (ask || value_is_this) add_bind(&w, "value", TK_IRI, value_is_this ? S_THIS : S_VALUE, 0, 0);
  if (g->t[s->node].kind == TK_IRI) add_bind(&w, "currentShape", TK_IRI, g->t[s->node].lex, 0, 0);
  if (x->o->shapes_graph) add_bind(&w, "shapesGraph", TK_IRI, x->o->shapes_graph, 0, 0);
  char names[16][128];
  for (int i = 0; i < c->nparams && i < 16; i++) {
    const char *iri = g->t[c->pnames[i]].lex;
    const char *p = iri + strlen(iri);
    while (p > iri && p[-1] != '#' && p[-1] != '/' && p[-1] != ':') p--;
    snprintf(names[i], sizeof names[i], "%s", p);
    int v = c->pvals[i];
    if (v < 0) continue;
    const rterm *t = &g->t[v];
    if (t->kind == TK_BNODE) {
      free(w.b);
      sp_query_free(q);
      cx_fail(x, 400, "blank node parameter values are not supported in SHACL-SPARQL");
      return 0;
    }
    add_bind(&w, names[i], t->kind, t->lex, t->dt, t->lang);
  }
  check(&w, q->algebra);
  if (w.err) {
    cx_fail(x, 400, "%s", w.err);
    free(w.b);
    sp_query_free(q);
    return 0;
  }
  unproject(&w, q->algebra);
  subst(&w, q->algebra);
  free(w.b);
  sparql_prepare(x);
  spg_opts o;
  spg_opts_init(&o);
  o.as_of = x->o->as_of;
  o.union_default = 1;
  o.allow = x->o->graphs;
  o.nallow = x->o->graphs ? x->o->ngraphs : 0;
  spg_plan plan;
  if (!spg_compile(x->sp, q, &o, &plan)) {
    const char *m = spg_errmsg(x->sp);
    cx_fail(x, 400, "SHACL-SPARQL compile: %s", m ? m : "failed");
    sp_query_free(q);
    return 0;
  }
  sp_query_free(q);
  qarena *a = &x->a;
  const char *sql = replace_all(a, plan.sql, ID_THIS, "(pb.f)");
  sql = replace_all(a, sql, ID_VALUE, ask ? "(pb.v)" : "(pb.f)");
  sql = replace_all(a, sql, "row(1, '" S_THIS "', '', '')::rt", rt_expr(a, "pb.f"));
  sql = replace_all(a, sql, "row(1, '" S_VALUE "', '', '')::rt", rt_expr(a, ask ? "pb.v" : "pb.f"));
  sbuf b = {0};
  if (ask) {
    sb_printf(&b, "select pb.f as f, pb.v as v, null::bigint as p, null::bigint as m from %s pb where not coalesce((%s), false)", V, sql);
  } else {
    int vi = -1, pi = -1, mi = -1;
    for (int i = 0; i < plan.nvars; i++) {
      if (!strcmp(plan.vars[i], "value")) vi = i;
      else if (!strcmp(plan.vars[i], "path")) pi = i;
      else if (!strcmp(plan.vars[i], "message")) mi = i;
    }
    char vx[64], px[32], mx[32];
    if (vi >= 0 && !s->prop) snprintf(vx, sizeof vx, "coalesce(z.c%d, pb.f)", vi);
    else if (vi >= 0) snprintf(vx, sizeof vx, "z.c%d", vi);
    else snprintf(vx, sizeof vx, "%s", s->prop ? "null::bigint" : "pb.f");
    if (pi >= 0) snprintf(px, sizeof px, "z.c%d", pi);
    else snprintf(px, sizeof px, "null::bigint");
    if (mi >= 0) snprintf(mx, sizeof mx, "z.c%d", mi);
    else snprintf(mx, sizeof mx, "null::bigint");
    sb_printf(&b, "select distinct pb.f as f, %s as v, %s as p, %s as m from %s pb cross join lateral (%s) z", vx, px, mx, F, sql);
  }
  spg_plan_free(&plan);
  return sb_arena(a, &b);
}
