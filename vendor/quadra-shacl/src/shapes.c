static int SH(const rdfg *g, const char *local) {
  char buf[128];
  snprintf(buf, sizeof buf, NS_SH "%s", local);
  return rg_iri(g, buf);
}

static const int *store_ivec(qshacl_shapes *S, ivec *v, int *n) {
  *n = v->n;
  return qa_ints(&S->a, v->v, v->n);
}

static const int *each(qshacl_shapes *S, int s, const char *local, int *n) {
  ivec m = {0};
  rg_objs(&S->g, s, SH(&S->g, local), &m);
  const int *r = store_ivec(S, &m, n);
  iv_free(&m);
  return r;
}

static qpath *path_new(qshacl_shapes *S, int kind, int term, int nk) {
  qpath *p = qa_alloc(&S->a, sizeof *p);
  p->kind = kind;
  p->term = term;
  p->nk = nk;
  p->k = qa_alloc(&S->a, sizeof *p->k * (size_t)(nk + 1));
  return p;
}

static qpath *parse_path(qshacl_shapes *S, int node, int depth, qshacl_err *err) {
  const rdfg *g = &S->g;
  if (node < 0 || depth > 64 || g->t[node].kind == TK_LIT) {
    qerr(err, 400, "malformed sh:path");
    return 0;
  }
  if (g->t[node].kind == TK_IRI) return path_new(S, P_PRED, node, 0);
  int first = rg_iri(g, NS_RDF "first");
  ivec m = {0};
  qpath *p = 0;
  if (first >= 0 && rg_obj(g, node, first) >= 0) {
    rg_list(g, node, &m);
    if (m.n == 1) {
      p = parse_path(S, m.v[0], depth + 1, err);
      iv_free(&m);
      return p;
    }
    p = path_new(S, P_SEQ, node, m.n);
  } else {
    static const struct {
      const char *name;
      int kind;
    } ops[] = {{"inversePath", P_INV}, {"zeroOrMorePath", P_ZOM}, {"oneOrMorePath", P_OOM}, {"zeroOrOnePath", P_ZOO}};
    for (size_t i = 0; i < sizeof ops / sizeof ops[0]; i++) {
      int x = rg_obj(g, node, SH(g, ops[i].name));
      if (x < 0) continue;
      qpath *k = parse_path(S, x, depth + 1, err);
      if (!k) return 0;
      p = path_new(S, ops[i].kind, node, 1);
      p->k[0] = k;
      return p;
    }
    int alt = rg_obj(g, node, SH(g, "alternativePath"));
    if (alt < 0) {
      qerr(err, 400, "malformed sh:path");
      return 0;
    }
    rg_list(g, alt, &m);
    p = path_new(S, P_ALT, node, m.n);
  }
  for (int i = 0; i < m.n; i++)
    if (!(p->k[i] = parse_path(S, m.v[i], depth + 1, err))) {
      iv_free(&m);
      return 0;
    }
  iv_free(&m);
  return p;
}

typedef struct {
  qcons *v;
  int n, cap;
} cvec;

static qcons *add_cons(cvec *cv, int comp) {
  if (cv->n == cv->cap) {
    cv->cap = cv->cap ? cv->cap * 2 : 8;
    cv->v = xrealloc(cv->v, sizeof *cv->v * (size_t)cv->cap);
  }
  qcons *c = &cv->v[cv->n++];
  memset(c, 0, sizeof *c);
  c->comp = comp;
  c->node = -1;
  c->term = -1;
  c->compiri = -1;
  return c;
}

static int set_shapes(qshacl_shapes *S, qcons *c, const int *nodes, int n, qshacl_err *err) {
  c->sh = qa_alloc(&S->a, sizeof *c->sh * (size_t)(n + 1));
  for (int i = 0; i < n; i++)
    if (!(c->sh[c->nsh++] = shape_get(S, nodes[i], err))) return 0;
  return 1;
}

static int is_instance(const rdfg *g, int node, const char *cls_iri) { return rg_instance(g, node, rg_iri(g, cls_iri)); }

static void find_components(qshacl_shapes *S) {
  const rdfg *g = &S->g;
  S->comps_done = 1;
  ivec pm = {0};
  rg_subjs(g, SH(g, "parameter"), -1, &pm);
  for (int i = 0; i < pm.n; i++) {
    int node = pm.v[i];
    if (g->t[node].kind == TK_IRI && !strncmp(g->t[node].lex, NS_SH, strlen(NS_SH))) continue;
    int dup = 0;
    for (int j = 0; j < S->comps.n && !dup; j++) dup = S->comps.v[j] == node;
    if (dup || !is_instance(g, node, NS_SH "ConstraintComponent")) continue;
    iv_push(&S->comps, node);
  }
  iv_free(&pm);
}

static int custom_components(qshacl_shapes *S, qshape *s, cvec *cv, qshacl_err *err) {
  const rdfg *g = &S->g;
  if (!S->comps_done) find_components(S);
  for (int ci = 0; ci < S->comps.n; ci++) {
    int node = S->comps.v[ci];
    int generic = 0;
    int vnode = rg_obj(g, node, SH(g, s->prop ? "propertyValidator" : "nodeValidator"));
    if (vnode < 0) vnode = rg_obj(g, node, SH(g, "validator")), generic = 1;
    if (vnode < 0) continue;
    ivec params = {0}, names = {0}, vals = {0};
    rg_objs(g, node, SH(g, "parameter"), &params);
    int ok = params.n > 0;
    for (int i = 0; ok && i < params.n; i++) {
      int pp = rg_obj(g, params.v[i], SH(g, "path"));
      if (pp < 0) {
        ok = 0;
        break;
      }
      int v = rg_obj(g, s->node, pp);
      if (v < 0 && !rg_bool(g, params.v[i], SH(g, "optional"), 0)) ok = 0;
      iv_push(&names, pp);
      iv_push(&vals, v);
    }
    int sel = rg_obj(g, vnode, SH(g, "select")), ask = rg_obj(g, vnode, SH(g, "ask"));
    if (ok && (sel >= 0 || ask >= 0)) {
      if (sel >= 0 && generic) {
        iv_free(&params);
        iv_free(&names);
        iv_free(&vals);
        return qerr(err, 400, "sh:validator must be an ASK validator");
      }
      qcons *c = add_cons(cv, C_CUSTOM);
      c->compiri = node;
      c->node = vnode;
      c->pnames = store_ivec(S, &names, &c->nparams);
      c->pvals = store_ivec(S, &vals, &c->nparams);
      c->ask = sel < 0;
      c->query = g->t[sel >= 0 ? sel : ask].lex;
      c->msgs = each(S, vnode, "message", &c->nmsgs);
      if (!c->nmsgs) c->msgs = each(S, node, "message", &c->nmsgs);
    }
    iv_free(&params);
    iv_free(&names);
    iv_free(&vals);
  }
  return 0;
}

static int find_shape(const qshacl_shapes *S, int node) {
  for (int i = 0; i < S->nall; i++)
    if (S->all[i]->node == node) return i;
  return -1;
}

static void siblings(qshacl_shapes *S, qshape *s, int q, ivec *out) {
  const rdfg *g = &S->g;
  ivec parents = {0}, props = {0}, qs = {0};
  rg_subjs(g, SH(g, "property"), s->node, &parents);
  for (int i = 0; i < parents.n; i++) {
    rg_objs(g, parents.v[i], SH(g, "property"), &props);
    for (int j = 0; j < props.n; j++) {
      rg_objs(g, props.v[j], SH(g, "qualifiedValueShape"), &qs);
      for (int k = 0; k < qs.n; k++) {
        int dup = qs.v[k] == q;
        for (int z = 0; z < out->n && !dup; z++) dup = out->v[z] == qs.v[k];
        if (!dup) iv_push(out, qs.v[k]);
      }
    }
  }
  iv_free(&parents);
  iv_free(&props);
  iv_free(&qs);
}

static int read_constraints(qshacl_shapes *S, qshape *s, cvec *cv, qshacl_err *err) {
  const rdfg *g = &S->g;
  int node = s->node, n;
  const int *m;
  static const struct {
    const char *name;
    int comp;
  } single[] = {{"class", C_CLASS},           {"datatype", C_DATATYPE},         {"nodeKind", C_NODEKIND},
                {"minExclusive", C_MINEXC},   {"minInclusive", C_MININC},       {"maxExclusive", C_MAXEXC},
                {"maxInclusive", C_MAXINC},   {"equals", C_EQUALS},             {"disjoint", C_DISJOINT},
                {"lessThan", C_LT},           {"lessThanOrEquals", C_LTE},      {"hasValue", C_HASVALUE}};
  for (size_t i = 0; i < sizeof single / sizeof single[0]; i++) {
    m = each(S, node, single[i].name, &n);
    for (int j = 0; j < n; j++) add_cons(cv, single[i].comp)->term = m[j];
  }
  long long v;
  if (s->prop && rg_intval(g, node, SH(g, "minCount"), &v)) add_cons(cv, C_MINCOUNT)->n = v;
  if (s->prop && rg_intval(g, node, SH(g, "maxCount"), &v)) add_cons(cv, C_MAXCOUNT)->n = v;
  if (rg_intval(g, node, SH(g, "minLength"), &v)) add_cons(cv, C_MINLEN)->n = v;
  if (rg_intval(g, node, SH(g, "maxLength"), &v)) add_cons(cv, C_MAXLEN)->n = v;
  m = each(S, node, "pattern", &n);
  int fl = rg_obj(g, node, SH(g, "flags"));
  for (int j = 0; j < n; j++) {
    qcons *c = add_cons(cv, C_PATTERN);
    c->term = m[j];
    c->pat = g->t[m[j]].lex;
    c->flags = fl >= 0 ? g->t[fl].lex : "";
  }
  ivec l = {0};
  static const struct {
    const char *name;
    int comp;
  } lists[] = {{"languageIn", C_LANGIN}, {"in", C_IN}};
  for (size_t i = 0; i < sizeof lists / sizeof lists[0]; i++) {
    m = each(S, node, lists[i].name, &n);
    for (int j = 0; j < n; j++) {
      qcons *c = add_cons(cv, lists[i].comp);
      c->term = m[j];
      rg_list(g, m[j], &l);
      c->list = store_ivec(S, &l, &c->nlist);
    }
  }
  if (s->prop && rg_bool(g, node, SH(g, "uniqueLang"), 0)) add_cons(cv, C_UNIQUELANG);
  static const struct {
    const char *name;
    int comp;
  } refs[] = {{"not", C_NOT}, {"node", C_NODE}};
  for (size_t i = 0; i < sizeof refs / sizeof refs[0]; i++) {
    m = each(S, node, refs[i].name, &n);
    for (int j = 0; j < n; j++) {
      qcons *c = add_cons(cv, refs[i].comp);
      c->term = m[j];
      if (!set_shapes(S, c, &m[j], 1, err)) return iv_free(&l), -1;
    }
  }
  static const struct {
    const char *name;
    int comp;
  } logic[] = {{"and", C_AND}, {"or", C_OR}, {"xone", C_XONE}};
  for (size_t i = 0; i < sizeof logic / sizeof logic[0]; i++) {
    m = each(S, node, logic[i].name, &n);
    for (int j = 0; j < n; j++) {
      qcons *c = add_cons(cv, logic[i].comp);
      c->term = m[j];
      rg_list(g, m[j], &l);
      if (!set_shapes(S, c, l.v, l.n, err)) return iv_free(&l), -1;
    }
  }
  if (s->prop) {
    m = each(S, node, "qualifiedValueShape", &n);
    int disj = rg_bool(g, node, SH(g, "qualifiedValueShapesDisjoint"), 0);
    for (int j = 0; j < n; j++)
      for (int which = 0; which < 2; which++) {
        if (!rg_intval(g, node, SH(g, which ? "qualifiedMaxCount" : "qualifiedMinCount"), &v)) continue;
        qcons *c = add_cons(cv, which ? C_QMAX : C_QMIN);
        c->n = v;
        c->term = m[j];
        c->flag = disj;
        l.n = 0;
        iv_push(&l, m[j]);
        if (disj) siblings(S, s, m[j], &l);
        if (!set_shapes(S, c, l.v, l.n, err)) return iv_free(&l), -1;
      }
  }
  if (rg_bool(g, node, SH(g, "closed"), 0)) {
    qcons *c = add_cons(cv, C_CLOSED);
    c->flag = 1;
    l.n = 0;
    int ig = rg_obj(g, node, SH(g, "ignoredProperties"));
    if (ig >= 0) rg_list(g, ig, &l);
    m = each(S, node, "property", &n);
    for (int i = 0; i < n; i++) {
      int pth = rg_obj(g, m[i], SH(g, "path"));
      if (pth >= 0 && g->t[pth].kind == TK_IRI) iv_push(&l, pth);
    }
    c->list = store_ivec(S, &l, &c->nlist);
  }
  iv_free(&l);
  m = each(S, node, "sparql", &n);
  for (int j = 0; j < n; j++) {
    if (rg_bool(g, m[j], SH(g, "deactivated"), 0)) continue;
    int sel = rg_obj(g, m[j], SH(g, "select"));
    if (sel < 0) return qerr(err, 400, "sh:sparql constraint without sh:select");
    qcons *c = add_cons(cv, C_SPARQL);
    c->node = m[j];
    c->query = g->t[sel].lex;
    c->msgs = each(S, m[j], "message", &c->nmsgs);
  }
  return custom_components(S, s, cv, err);
}

QI qshape *shape_get(qshacl_shapes *S, int node, qshacl_err *err) {
  int f = find_shape(S, node);
  if (f >= 0) return S->all[f];
  const rdfg *g = &S->g;
  qshape *s = qa_alloc(&S->a, sizeof *s);
  s->node = node;
  if (S->nall == S->call) {
    S->call = S->call ? S->call * 2 : 32;
    S->all = xrealloc(S->all, sizeof *S->all * (size_t)S->call);
  }
  s->idx = S->nall;
  S->all[S->nall++] = s;
  int pathn = rg_obj(g, node, SH(g, "path"));
  if (pathn >= 0) {
    s->prop = 1;
    if (!(s->path = parse_path(S, pathn, 0, err))) return 0;
  }
  s->deactivated = rg_bool(g, node, SH(g, "deactivated"), 0);
  s->severity = rg_obj(g, node, SH(g, "severity"));
  if (s->severity < 0) s->severity = S->sh_violation;
  s->msgs = each(S, node, "message", &s->nmsgs);
  s->tnode = each(S, node, "targetNode", &s->ntnode);
  s->tsubj = each(S, node, "targetSubjectsOf", &s->ntsubj);
  s->tobj = each(S, node, "targetObjectsOf", &s->ntobj);
  ivec tc = {0};
  rg_objs(g, node, SH(g, "targetClass"), &tc);
  if (is_instance(g, node, NS_RDFS "Class") && (is_instance(g, node, NS_SH "NodeShape") || is_instance(g, node, NS_SH "PropertyShape")))
    iv_push(&tc, node);
  s->tclass = store_ivec(S, &tc, &s->ntclass);
  iv_free(&tc);
  cvec cv = {0};
  if (read_constraints(S, s, &cv, err)) {
    free(cv.v);
    return 0;
  }
  s->c = qa_alloc(&S->a, sizeof *s->c * (size_t)(cv.n + 1));
  if (cv.n) memcpy(s->c, cv.v, sizeof *s->c * (size_t)cv.n);
  s->nc = cv.n;
  free(cv.v);
  int n;
  const int *m = each(S, node, "property", &n);
  s->props = qa_alloc(&S->a, sizeof *s->props * (size_t)(n + 1));
  for (int j = 0; j < n; j++) {
    qshape *x = shape_get(S, m[j], err);
    if (!x) return 0;
    if (!x->prop) {
      qerr(err, 400, "sh:property value %s has no sh:path", g->t[m[j]].lex);
      return 0;
    }
    s->props[s->nprops++] = x;
  }
  return s;
}

QI int shapes_build(qshacl_shapes *S, qshacl_err *err) {
  rdfg *g = &S->g;
  rg_index(g);
  S->sh_violation = rg_term(g, TK_IRI, NS_SH "Violation", "", "");
  S->rdf_type = rg_term(g, TK_IRI, NS_RDF "type", "", "");
  S->rdfs_sub = rg_term(g, TK_IRI, NS_RDFS "subClassOf", "", "");
  int nt = g->nt;
  for (int i = 0; i < nt; i++)
    if (g->t[i].kind == TK_LIT) rg_term(g, TK_IRI, g->t[i].dt, "", "");
  nt = g->nt;
  char *cand = calloc((size_t)nt + 1, 1);
  if (!cand) abort();
  static const char *tp[] = {"targetNode", "targetClass", "targetSubjectsOf", "targetObjectsOf"};
  ivec m = {0};
  for (size_t i = 0; i < sizeof tp / sizeof tp[0]; i++) {
    rg_subjs(g, SH(g, tp[i]), -1, &m);
    for (int j = 0; j < m.n; j++) cand[m.v[j]] = 1;
  }
  if (rg_iri(g, NS_RDFS "Class") >= 0) {
    rg_match(g, -1, S->rdf_type, -1, &m);
    for (int j = 0; j < m.n; j++) {
      int s = g->tr[m.v[j]].s;
      if (!cand[s] && is_instance(g, s, NS_RDFS "Class") && (is_instance(g, s, NS_SH "NodeShape") || is_instance(g, s, NS_SH "PropertyShape")))
        cand[s] = 1;
    }
  }
  iv_free(&m);
  for (int i = 0; i < nt; i++) {
    if (!cand[i] || g->t[i].kind == TK_LIT) continue;
    qshape *s = shape_get(S, i, err);
    if (!s) {
      free(cand);
      return -1;
    }
    s->top = 1;
  }
  free(cand);
  return 0;
}

QI const char *comp_iri(int comp) {
  switch (comp) {
  case C_CLASS: return NS_SH "ClassConstraintComponent";
  case C_DATATYPE: return NS_SH "DatatypeConstraintComponent";
  case C_NODEKIND: return NS_SH "NodeKindConstraintComponent";
  case C_MINCOUNT: return NS_SH "MinCountConstraintComponent";
  case C_MAXCOUNT: return NS_SH "MaxCountConstraintComponent";
  case C_MINEXC: return NS_SH "MinExclusiveConstraintComponent";
  case C_MININC: return NS_SH "MinInclusiveConstraintComponent";
  case C_MAXEXC: return NS_SH "MaxExclusiveConstraintComponent";
  case C_MAXINC: return NS_SH "MaxInclusiveConstraintComponent";
  case C_MINLEN: return NS_SH "MinLengthConstraintComponent";
  case C_MAXLEN: return NS_SH "MaxLengthConstraintComponent";
  case C_PATTERN: return NS_SH "PatternConstraintComponent";
  case C_LANGIN: return NS_SH "LanguageInConstraintComponent";
  case C_UNIQUELANG: return NS_SH "UniqueLangConstraintComponent";
  case C_EQUALS: return NS_SH "EqualsConstraintComponent";
  case C_DISJOINT: return NS_SH "DisjointConstraintComponent";
  case C_LT: return NS_SH "LessThanConstraintComponent";
  case C_LTE: return NS_SH "LessThanOrEqualsConstraintComponent";
  case C_NOT: return NS_SH "NotConstraintComponent";
  case C_AND: return NS_SH "AndConstraintComponent";
  case C_OR: return NS_SH "OrConstraintComponent";
  case C_XONE: return NS_SH "XoneConstraintComponent";
  case C_NODE: return NS_SH "NodeConstraintComponent";
  case C_QMIN: return NS_SH "QualifiedMinCountConstraintComponent";
  case C_QMAX: return NS_SH "QualifiedMaxCountConstraintComponent";
  case C_CLOSED: return NS_SH "ClosedConstraintComponent";
  case C_HASVALUE: return NS_SH "HasValueConstraintComponent";
  case C_IN: return NS_SH "InConstraintComponent";
  case C_SPARQL: return NS_SH "SPARQLConstraintComponent";
  default: return NS_SH "ConstraintComponent";
  }
}

QI void path_sparql(sbuf *b, const rdfg *g, const qpath *p) {
  switch (p->kind) {
  case P_PRED: sb_printf(b, "<%s>", g->t[p->term].lex); break;
  case P_INV:
    sb_put(b, "^");
    if (p->k[0]->kind != P_PRED) sb_putc(b, '(');
    path_sparql(b, g, p->k[0]);
    if (p->k[0]->kind != P_PRED) sb_putc(b, ')');
    break;
  case P_SEQ:
  case P_ALT:
    sb_putc(b, '(');
    for (int i = 0; i < p->nk; i++) {
      if (i) sb_put(b, p->kind == P_SEQ ? "/" : "|");
      path_sparql(b, g, p->k[i]);
    }
    sb_putc(b, ')');
    break;
  default:
    if (p->k[0]->kind != P_PRED) sb_putc(b, '(');
    path_sparql(b, g, p->k[0]);
    if (p->k[0]->kind != P_PRED) sb_putc(b, ')');
    sb_put(b, p->kind == P_ZOM ? "*" : p->kind == P_OOM ? "+" : "?");
  }
}

QI void path_turtle(sbuf *b, const rdfg *g, const qpath *p) {
  switch (p->kind) {
  case P_PRED: sb_printf(b, "<%s>", g->t[p->term].lex); break;
  case P_SEQ:
    sb_put(b, "( ");
    for (int i = 0; i < p->nk; i++) {
      path_turtle(b, g, p->k[i]);
      sb_putc(b, ' ');
    }
    sb_putc(b, ')');
    break;
  case P_ALT:
    sb_put(b, "[ sh:alternativePath ( ");
    for (int i = 0; i < p->nk; i++) {
      path_turtle(b, g, p->k[i]);
      sb_putc(b, ' ');
    }
    sb_put(b, ") ]");
    break;
  default:
    sb_printf(b, "[ sh:%s ", p->kind == P_INV ? "inversePath" : p->kind == P_ZOM ? "zeroOrMorePath" : p->kind == P_OOM ? "oneOrMorePath" : "zeroOrOnePath");
    path_turtle(b, g, p->k[0]);
    sb_put(b, " ]");
  }
}
