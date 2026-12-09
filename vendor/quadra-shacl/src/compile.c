#define NB "null::bigint"
#define FVPM "%s.f as f, %s.v as v, " NB " as p, " NB " as m"

QI const char *cx_name(qcx *x) {
  char b[32];
  snprintf(b, sizeof b, "c%d", ++x->nname);
  return qa_dup(&x->a, b);
}

QI const char *cx_cte(qcx *x, const char *sql, int mat) {
  const char *n = cx_name(x);
  if (x->ndefs++) sb_put(&x->defs, ",\n");
  sb_printf(&x->defs, "%s as %s(%s)", n, mat ? "materialized " : "", sql);
  return n;
}

QI void cx_rcte(qcx *x, const char *name, const char *cols, const char *sql) {
  if (x->ndefs++) sb_put(&x->defs, ",\n");
  sb_printf(&x->defs, "%s(%s) as (%s)", name, cols, sql);
}

QI void cx_const(qcx *x, sbuf *b, int term) {
  (void)x;
  sb_printf(b, "%c%d%c", MK_TERM, term, MK_END);
}

static void cx_class(qcx *x, sbuf *b, int term) {
  (void)x;
  sb_printf(b, "%c%d%c", MK_CLASS, term, MK_END);
}

static void T(sbuf *b) { sb_putc(b, MK_T); }

QI int cx_fail(qcx *x, int status, const char *fmt, ...) {
  if (x->err.status) return 0;
  x->err.status = status;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(x->err.msg, sizeof x->err.msg, fmt, ap);
  va_end(ap);
  return 0;
}

QI void cx_log(qcx *x, int level, const char *msg) {
  if (x->o->log) x->o->log(x->o->log_ctx, level, msg);
}

static qpath *pnew(qcx *x, int kind, int term, int nk) {
  qpath *p = qa_alloc(&x->a, sizeof *p);
  p->kind = kind;
  p->term = term;
  p->nk = nk;
  p->k = qa_alloc(&x->a, sizeof *p->k * (size_t)(nk + 1));
  return p;
}

static qpath *norm(qcx *x, const qpath *p, int inv) {
  switch (p->kind) {
  case P_PRED: return pnew(x, inv ? P_IPRED : P_PRED, p->term, 0);
  case P_IPRED: return pnew(x, inv ? P_PRED : P_IPRED, p->term, 0);
  case P_INV: return norm(x, p->k[0], !inv);
  default: {
    qpath *r = pnew(x, p->kind, -1, p->nk);
    for (int i = 0; i < p->nk; i++) r->k[i] = norm(x, p->k[p->kind == P_SEQ && inv ? p->nk - 1 - i : i], inv);
    return r;
  }
  }
}

static int simple_step(const qpath *p) {
  if (p->kind == P_PRED || p->kind == P_IPRED) return 1;
  if (p->kind != P_ALT) return 0;
  for (int i = 0; i < p->nk; i++)
    if (p->k[i]->kind != P_PRED && p->k[i]->kind != P_IPRED) return 0;
  return 1;
}

static const char *EMPTY2 = "select " NB " as f, " NB " as v where false";

static const char *rel(qcx *x, const qpath *p, int *id);

static void pred_array(qcx *x, sbuf *b, const qpath *p, int kind) {
  int any = 0;
  sb_put(b, "array[");
  for (int i = 0; i < p->nk; i++)
    if (p->k[i]->kind == kind) {
      if (any++) sb_put(b, ", ");
      cx_const(x, b, p->k[i]->term);
    }
  sb_put(b, "]::bigint[]");
}

static int count_kind(const qpath *p, int kind) {
  int n = 0;
  for (int i = 0; i < p->nk; i++) n += p->k[i]->kind == kind;
  return n;
}

static void step_sql(qcx *x, sbuf *b, const qpath *c, const char *r) {
  if (c->kind == P_PRED) {
    sb_printf(b, "select %s.f, q.o as v from %s join %s q on q.s = %s.v and q.p = ", r, r, x->D, r);
    cx_const(x, b, c->term);
  } else if (c->kind == P_IPRED) {
    sb_printf(b, "select %s.f, q.s as v from %s join %s q on q.o = %s.v and q.p = ", r, r, x->D, r);
    cx_const(x, b, c->term);
  } else if (c->kind == P_ALT && simple_step(c)) {
    int nf = count_kind(c, P_PRED), ni = count_kind(c, P_IPRED);
    sbuf fw = {0}, iv = {0};
    pred_array(x, &fw, c, P_PRED);
    pred_array(x, &iv, c, P_IPRED);
    if (!ni) sb_printf(b, "select %s.f, q.o as v from %s join %s q on q.s = %s.v and q.p = any(%s)", r, r, x->D, r, fw.p);
    else if (!nf) sb_printf(b, "select %s.f, q.s as v from %s join %s q on q.o = %s.v and q.p = any(%s)", r, r, x->D, r, iv.p);
    else
      sb_printf(b,
                "select %s.f, case when q.s = %s.v and q.p = any(%s) then q.o else q.s end as v from %s join %s q on "
                "((q.s = %s.v and q.p = any(%s)) or (q.o = %s.v and q.p = any(%s)))",
                r, r, fw.p, r, x->D, r, fw.p, r, iv.p);
    sb_free(&fw);
    sb_free(&iv);
  } else {
    const char *R = cx_cte(x, rel(x, c, &(int){0}), 1);
    sb_printf(b, "select %s.f, %s.v from %s join %s on %s.f = %s.v", r, R, r, R, R, r);
  }
}

static const char *rel(qcx *x, const qpath *p, int *id) {
  sbuf b = {0};
  *id = 0;
  switch (p->kind) {
  case P_PRED:
  case P_IPRED:
    sb_printf(&b, p->kind == P_PRED ? "select q.s as f, q.o as v from %s q where q.p = " : "select q.o as f, q.s as v from %s q where q.p = ", x->D);
    cx_const(x, &b, p->term);
    break;
  case P_ALT:
    for (int i = 0; i < p->nk; i++) {
      int ci;
      const char *s = rel(x, p->k[i], &ci);
      *id |= ci;
      sb_printf(&b, "%s(%s)", i ? " union " : "", s);
    }
    if (!p->nk) sb_put(&b, EMPTY2);
    break;
  case P_SEQ: {
    int ci;
    const char *cur = rel(x, p->k[0], &ci);
    for (int i = 1; i < p->nk; i++) {
      int ni;
      const char *nx = rel(x, p->k[i], &ni);
      const char *A = cx_cte(x, cur, 1), *B = cx_cte(x, nx, 1);
      sbuf u = {0};
      sb_printf(&u, "select a.f, b.v from %s a join %s b on b.f = a.v", A, B);
      if (ci) sb_printf(&u, " union select f, v from %s", B);
      if (ni) sb_printf(&u, " union select f, v from %s", A);
      cur = sb_arena(&x->a, &u);
      ci = ci && ni;
    }
    *id = ci;
    sb_put(&b, cur);
    break;
  }
  case P_ZOO: {
    sb_put(&b, rel(x, p->k[0], id));
    *id = 1;
    break;
  }
  default: {
    int ci;
    const char *R = cx_cte(x, rel(x, p->k[0], &ci), 1);
    const char *c = cx_name(x);
    sbuf r = {0};
    sb_printf(&r, "select f, v from %s union select %s.f, %s.v from %s join %s on %s.f = %s.v", R, c, R, c, R, R, c);
    cx_rcte(x, c, "f, v", r.p);
    sb_free(&r);
    *id = p->kind == P_ZOM ? 1 : ci;
    sb_printf(&b, "select f, v from %s", c);
  }
  }
  return sb_arena(&x->a, &b);
}

static const char *pseeded(qcx *x, const qpath *p, const char *src) {
  sbuf b = {0};
  switch (p->kind) {
  case P_PRED:
    sb_printf(&b, "select x.f, q.o as v from %s x join %s q on q.s = x.f and q.p = ", src, x->D);
    cx_const(x, &b, p->term);
    break;
  case P_IPRED:
    sb_printf(&b, "select x.f, q.s as v from %s x join %s q on q.o = x.f and q.p = ", src, x->D);
    cx_const(x, &b, p->term);
    break;
  case P_ALT:
    for (int i = 0; i < p->nk; i++) {
      sb_printf(&b, "%s(%s)", i ? " union " : "", pseeded(x, p->k[i], src));
    }
    if (!p->nk) sb_put(&b, EMPTY2);
    break;
  case P_SEQ: {
    const char *cur = cx_cte(x, pseeded(x, p->k[0], src), 1);
    for (int i = 1; i < p->nk; i++) {
      sbuf m = {0};
      sb_printf(&m, "select distinct v as f from %s", cur);
      const char *mid = cx_cte(x, m.p, 1);
      sb_free(&m);
      const char *nx = cx_cte(x, pseeded(x, p->k[i], mid), 1);
      sb_printf(&m, "select distinct a.f, b.v from %s a join %s b on b.f = a.v", cur, nx);
      cur = cx_cte(x, m.p, 1);
      sb_free(&m);
    }
    sb_printf(&b, "select f, v from %s", cur);
    break;
  }
  case P_ZOO: {
    sb_printf(&b, "select f, f as v from %s union %s", src, pseeded(x, p->k[0], src));
    break;
  }
  default: {
    const char *base;
    if (p->kind == P_ZOM) {
      sbuf t = {0};
      sb_printf(&t, "select f, f as v from %s", src);
      base = sb_arena(&x->a, &t);
    } else {
      base = pseeded(x, p->k[0], src);
    }
    const char *r = cx_name(x);
    sbuf st = {0};
    step_sql(x, &st, p->k[0], r);
    sbuf body = {0};
    sb_printf(&body, "select f, v from (%s) b0 union %s", base, st.p);
    cx_rcte(x, r, "f, v", body.p);
    sb_free(&st);
    sb_free(&body);
    sb_printf(&b, "select f, v from %s", r);
  }
  }
  return sb_arena(&x->a, &b);
}

QI const char *cx_path_sql(qcx *x, const qpath *p, const char *src) { return pseeded(x, norm(x, p, 0), src); }

typedef struct {
  sbuf b;
  int n;
  const char *sep;
} parts;

static void part_add(parts *ps, const char *sql) {
  if (ps->n++) sb_put(&ps->b, ps->sep);
  sb_putc(&ps->b, '(');
  sb_put(&ps->b, sql);
  sb_putc(&ps->b, ')');
}

static int tm_add(qcx *x, qshape *s, qcons *c) {
  if (x->ntm == x->ctm) {
    x->ctm = x->ctm ? x->ctm * 2 : 32;
    x->tm = xrealloc(x->tm, sizeof *x->tm * (size_t)x->ctm);
  }
  x->tm[x->ntm] = (qtmpl){s, c};
  return x->ntm++;
}

static void rt_of(sbuf *b, const char *a) { sb_printf(b, "row(%s.kind, %s.lex, coalesce(%sd.lex, ''), %s.lang)::rt", a, a, a, a); }

static void tjoin(sbuf *b, const char *a, const char *col, int dt) {
  sb_put(b, " left join ");
  T(b);
  sb_printf(b, " %s on %s.id = %s", a, a, col);
  if (dt) {
    sb_put(b, " left join ");
    T(b);
    sb_printf(b, " %sd on %sd.id = %s.dt", a, a, a);
  }
}

static void const_rt(qcx *x, sbuf *b, int term) {
  const rterm *t = &x->g->t[term];
  sb_printf(b, "row(%d, ", t->kind);
  sb_sqlstr(b, t->lex);
  sb_put(b, ", ");
  sb_sqlstr(b, t->kind == TK_LIT ? t->dt : "");
  sb_put(b, ", ");
  sb_sqlstr(b, t->lang);
  sb_put(b, ")::rt");
}

static const char *nonconf(qcx *x, qshape *s, const char *C);
static int emit_shape(qcx *x, qshape *s, const char *F, int mode, parts *ps);

static void wf_sql(sbuf *b, const char *dt) {
  const char *loc = !strncmp(dt, NS_XSD, strlen(NS_XSD)) ? dt + strlen(NS_XSD) : 0;
  const char *intre = "'^[+-]?[0-9]+$'";
  if (!strcmp(dt, NS_RDF "langString")) {
    sb_put(b, "a.lang <> ''");
    return;
  }
  if (!loc) {
    sb_put(b, "true");
    return;
  }
  struct {
    const char *name, *lo, *hi;
  } ints[] = {{"integer", 0, 0},
              {"long", "-9223372036854775808", "9223372036854775807"},
              {"int", "-2147483648", "2147483647"},
              {"short", "-32768", "32767"},
              {"byte", "-128", "127"},
              {"nonNegativeInteger", "0", 0},
              {"positiveInteger", "1", 0},
              {"nonPositiveInteger", 0, "0"},
              {"negativeInteger", 0, "-1"},
              {"unsignedLong", "0", "18446744073709551615"},
              {"unsignedInt", "0", "4294967295"},
              {"unsignedShort", "0", "65535"},
              {"unsignedByte", "0", "255"}};
  for (size_t i = 0; i < sizeof ints / sizeof ints[0]; i++) {
    if (strcmp(loc, ints[i].name)) continue;
    sb_printf(b, "case when a.lex ~ %s then true", intre);
    if (ints[i].lo) sb_printf(b, " and a.lex::numeric >= %s", ints[i].lo);
    if (ints[i].hi) sb_printf(b, " and a.lex::numeric <= %s", ints[i].hi);
    sb_put(b, " else false end");
    return;
  }
  if (!strcmp(loc, "string") || !strcmp(loc, "normalizedString") || !strcmp(loc, "token")) sb_put(b, "a.lang = ''");
  else if (!strcmp(loc, "boolean")) sb_put(b, "a.lex in ('true', 'false', '1', '0')");
  else if (!strcmp(loc, "decimal")) sb_put(b, "a.lex ~ '^[+-]?([0-9]+(\\.[0-9]*)?|\\.[0-9]+)$'");
  else if (!strcmp(loc, "float") || !strcmp(loc, "double"))
    sb_put(b, "a.lex ~ '^([+-]?([0-9]+(\\.[0-9]*)?|\\.[0-9]+)([eE][+-]?[0-9]+)?|[+-]?INF|NaN)$'");
  else if (!strcmp(loc, "dateTime") || !strcmp(loc, "date"))
    sb_printf(b, "sp_ts(row(3, a.lex, '%s', '')::rt) is not null", dt);
  else if (!strcmp(loc, "dateTimeStamp"))
    sb_printf(b, "a.lex ~ '(Z|[+-][0-9]{2}:[0-9]{2})$' and sp_ts(row(3, a.lex, '" NS_XSD "dateTime', '')::rt) is not null");
  else if (!strcmp(loc, "time")) sb_put(b, "a.lex ~ '^([01][0-9]|2[0-3]):[0-5][0-9]:[0-5][0-9](\\.[0-9]+)?(Z|[+-][0-9]{2}:[0-9]{2})?$'");
  else if (!strcmp(loc, "gYear")) sb_put(b, "a.lex ~ '^-?[0-9]{4,}(Z|[+-][0-9]{2}:[0-9]{2})?$'");
  else if (!strcmp(loc, "gYearMonth")) sb_put(b, "a.lex ~ '^-?[0-9]{4,}-(0[1-9]|1[0-2])(Z|[+-][0-9]{2}:[0-9]{2})?$'");
  else if (!strcmp(loc, "anyURI")) sb_put(b, "a.lex !~ '[ <>\"{}|^`\\\\]'");
  else sb_put(b, "true");
}

static const char *cand_of(qcx *x, const char *V) {
  sbuf m = {0};
  sb_printf(&m, "select distinct v as f from %s", V);
  const char *c = cx_cte(x, m.p, 1);
  sb_free(&m);
  return c;
}

static const char *cons_sql(qcx *x, qshape *s, qcons *c, const char *F, const char *V) {
  sbuf b = {0};
  const rdfg *g = x->g;
  switch (c->comp) {
  case C_CLASS:
    sb_printf(&b, "select %s.f as f, %s.v as v, " NB " as p, " NB " as m from %s where not exists (select 1 from %s k where k.s = %s.v and k.p = ", V, V, V, x->D, V);
    cx_const(x, &b, x->S->rdf_type);
    sb_put(&b, " and k.o = any(");
    cx_class(x, &b, c->term);
    sb_put(&b, "))");
    break;
  case C_DATATYPE:
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s", V);
    tjoin(&b, "a", "v", 0);
    sb_put(&b, " where not coalesce(a.kind = 3 and a.dt = ");
    cx_const(x, &b, c->term);
    sb_put(&b, " and (");
    wf_sql(&b, g->t[c->term].lex);
    sb_put(&b, "), false)");
    break;
  case C_NODEKIND: {
    const char *k = g->t[c->term].lex;
    const char *loc = strncmp(k, NS_SH, strlen(NS_SH)) ? "" : k + strlen(NS_SH);
    const char *set = !strcmp(loc, "IRI") ? "1" : !strcmp(loc, "BlankNode") ? "2" : !strcmp(loc, "Literal") ? "3"
                    : !strcmp(loc, "BlankNodeOrIRI") ? "1, 2" : !strcmp(loc, "BlankNodeOrLiteral") ? "2, 3"
                    : !strcmp(loc, "IRIOrLiteral") ? "1, 3" : "-1";
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s", V);
    tjoin(&b, "a", "v", 0);
    sb_printf(&b, " where not coalesce(a.kind in (%s), false)", set);
    break;
  }
  case C_MINCOUNT:
    sb_printf(&b, "select %s.f as f, " NB " as v, " NB " as p, " NB " as m from %s left join (select f, count(distinct v) as n from %s group by f) z on z.f = %s.f where coalesce(z.n, 0) < %lld", F, F, V, F, c->n);
    break;
  case C_MAXCOUNT:
    sb_printf(&b, "select f, " NB " as v, " NB " as p, " NB " as m from %s group by f having count(distinct v) > %lld", V, c->n);
    break;
  case C_MINEXC:
  case C_MININC:
  case C_MAXEXC:
  case C_MAXINC: {
    const char *op = c->comp == C_MINEXC ? "> 0" : c->comp == C_MININC ? ">= 0" : c->comp == C_MAXEXC ? "< 0" : "<= 0";
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s", V);
    tjoin(&b, "a", "v", 1);
    sb_put(&b, " where not coalesce(sp_cmp(");
    rt_of(&b, "a");
    sb_put(&b, ", ");
    const_rt(x, &b, c->term);
    sb_printf(&b, ") %s, false)", op);
    break;
  }
  case C_MINLEN:
  case C_MAXLEN:
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s", V);
    tjoin(&b, "a", "v", 0);
    sb_printf(&b, " where not coalesce(a.kind <> 2 and char_length(a.lex) %s %lld, false)", c->comp == C_MINLEN ? ">=" : "<=", c->n);
    break;
  case C_PATTERN:
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s", V);
    tjoin(&b, "a", "v", 0);
    sb_put(&b, " where not coalesce(a.kind <> 2 and a.lex ~ sp_re(");
    sb_sqlstr(&b, c->pat);
    sb_put(&b, ", ");
    if (c->flags && c->flags[0]) sb_sqlstr(&b, c->flags);
    else sb_put(&b, "null");
    sb_put(&b, "), false)");
    break;
  case C_LANGIN:
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s", V);
    tjoin(&b, "a", "v", 0);
    sb_put(&b, " where not coalesce(a.kind = 3 and a.lang <> '' and (false");
    for (int i = 0; i < c->nlist; i++) {
      const char *r = g->t[c->list[i]].lex;
      if (!strcmp(r, "*")) {
        sb_put(&b, " or true");
        continue;
      }
      char *lr = qa_dup(&x->a, r);
      for (char *q = lr; *q; q++)
        if (*q >= 'A' && *q <= 'Z') *q = (char)(*q - 'A' + 'a');
      sb_put(&b, " or lower(a.lang) = ");
      sb_sqlstr(&b, lr);
      sb_put(&b, " or lower(a.lang) like ");
      sbuf l = {0};
      sb_printf(&l, "%s-%%", lr);
      sb_sqlstr(&b, l.p);
      sb_free(&l);
    }
    sb_put(&b, "), false)");
    break;
  case C_UNIQUELANG:
    sb_printf(&b, "select %s.f as f, " NB " as v, " NB " as p, " NB " as m from %s", V, V);
    tjoin(&b, "a", "v", 0);
    sb_printf(&b, " where a.kind = 3 and a.lang <> '' group by %s.f, lower(a.lang) having count(distinct %s.v) > 1", V, V);
    break;
  case C_EQUALS:
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s where not exists (select 1 from %s q where q.s = %s.f and q.p = ", V, x->D, V);
    cx_const(x, &b, c->term);
    sb_printf(&b, " and q.o = %s.v) union select %s.f, q.o, " NB ", " NB " from %s join %s q on q.s = %s.f and q.p = ", V, F, F, x->D, F);
    cx_const(x, &b, c->term);
    sb_printf(&b, " where not exists (select 1 from %s where %s.f = %s.f and %s.v = q.o)", V, V, F, V);
    break;
  case C_DISJOINT:
    sb_put(&b, "select distinct ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s join %s q on q.s = %s.f and q.o = %s.v and q.p = ", V, x->D, V, V);
    cx_const(x, &b, c->term);
    break;
  case C_LT:
  case C_LTE:
    sb_printf(&b, "select f, v, " NB " as p, " NB " as m from (select distinct %s.f as f, %s.v as v, q.o as w", V, V);
    sb_printf(&b, " from %s join %s q on q.s = %s.f and q.p = ", V, x->D, V);
    cx_const(x, &b, c->term);
    tjoin(&b, "a", "v", 1);
    tjoin(&b, "b", "q.o", 1);
    sb_put(&b, " where not coalesce(sp_cmp(");
    rt_of(&b, "a");
    sb_put(&b, ", ");
    rt_of(&b, "b");
    sb_printf(&b, ") %s, false)) z", c->comp == C_LT ? "< 0" : "<= 0");
    break;
  case C_NOT:
  case C_NODE: {
    const char *C = cand_of(x, V);
    const char *N = nonconf(x, c->sh[0], C);
    if (!N) return sb_free(&b), (const char *)0;
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s where %s.v %sin (select f from %s)", V, V, c->comp == C_NOT ? "not " : "", N);
    break;
  }
  case C_AND:
  case C_OR:
  case C_XONE: {
    const char *C = cand_of(x, V);
    const char **N = qa_alloc(&x->a, sizeof *N * ((size_t)c->nsh + 1));
    for (int i = 0; i < c->nsh; i++)
      if (!(N[i] = nonconf(x, c->sh[i], C))) return sb_free(&b), (const char *)0;
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s where ", V);
    if (c->comp == C_XONE) {
      sb_put(&b, "(0");
      for (int i = 0; i < c->nsh; i++) sb_printf(&b, " + case when %s.v in (select f from %s) then 0 else 1 end", V, N[i]);
      sb_put(&b, ") <> 1");
    } else {
      sb_put(&b, c->comp == C_AND ? "false" : "true");
      for (int i = 0; i < c->nsh; i++) sb_printf(&b, " %s %s.v in (select f from %s)", c->comp == C_AND ? "or" : "and", V, N[i]);
    }
    break;
  }
  case C_QMIN:
  case C_QMAX: {
    const char *C = cand_of(x, V);
    const char *NQ = nonconf(x, c->sh[0], C);
    if (!NQ) return sb_free(&b), (const char *)0;
    sbuf cond = {0};
    sb_printf(&cond, "v not in (select f from %s)", NQ);
    for (int i = 1; i < c->nsh; i++) {
      const char *NS = nonconf(x, c->sh[i], C);
      if (!NS) return sb_free(&cond), sb_free(&b), (const char *)0;
      sb_printf(&cond, " and v in (select f from %s)", NS);
    }
    if (c->comp == C_QMIN)
      sb_printf(&b, "select %s.f as f, " NB " as v, " NB " as p, " NB " as m from %s left join (select f, count(distinct v) as n from %s where %s group by f) z on z.f = %s.f where coalesce(z.n, 0) < %lld", F, F, V, cond.p, F, c->n);
    else
      sb_printf(&b, "select f, " NB " as v, " NB " as p, " NB " as m from %s where %s group by f having count(distinct v) > %lld", V, cond.p, c->n);
    sb_free(&cond);
    break;
  }
  case C_CLOSED:
    sb_printf(&b, "select distinct %s.f as f, q.o as v, q.p as p, " NB " as m from %s join %s q on q.s = %s.v", V, V, x->D, V);
    if (c->nlist) {
      sb_put(&b, " where not (q.p = any(array[");
      for (int i = 0; i < c->nlist; i++) {
        if (i) sb_put(&b, ", ");
        cx_const(x, &b, c->list[i]);
      }
      sb_put(&b, "]::bigint[]))");
    }
    break;
  case C_HASVALUE:
    sb_printf(&b, "select %s.f as f, " NB " as v, " NB " as p, " NB " as m from %s where not exists (select 1 from %s where %s.f = %s.f and %s.v = ", F, F, V, V, F, V);
    cx_const(x, &b, c->term);
    sb_put(&b, ")");
    break;
  case C_IN:
    sb_put(&b, "select ");
    sb_printf(&b, FVPM, V, V);
    sb_printf(&b, " from %s where ", V);
    if (!c->nlist) sb_put(&b, "true");
    else {
      sb_printf(&b, "not (%s.v = any(array[", V);
      for (int i = 0; i < c->nlist; i++) {
        if (i) sb_put(&b, ", ");
        cx_const(x, &b, c->list[i]);
      }
      sb_put(&b, "]::bigint[]))");
    }
    break;
  case C_SPARQL:
  case C_CUSTOM: {
    sb_free(&b);
    return sparql_cons_sql(x, s, c, F, V);
  }
  default: sb_free(&b); cx_fail(x, 500, "unsupported constraint"); return 0;
  }
  return sb_arena(&x->a, &b);
}

static const char *nonconf(qcx *x, qshape *s, const char *C) {
  parts ps = {{0}, 0, " union "};
  if (!emit_shape(x, s, C, M_NONCONF, &ps)) {
    sb_free(&ps.b);
    return 0;
  }
  const char *N = cx_cte(x, ps.n ? ps.b.p : "select " NB " as f where false", 1);
  sb_free(&ps.b);
  return N;
}

static int emit_shape(qcx *x, qshape *s, const char *F, int mode, parts *ps) {
  if (s->deactivated) return 1;
  if (x->visiting[s->idx]) {
    sbuf n = {0};
    rg_nt_buf(&n, x->g, s->node);
    cx_fail(x, 400, "recursive shape %s", n.p);
    sb_free(&n);
    return 0;
  }
  x->visiting[s->idx] = 1;
  const char *V;
  sbuf t = {0};
  if (s->prop) {
    sb_printf(&t, "select distinct f, v from (%s) x", cx_path_sql(x, s->path, F));
    V = cx_cte(x, t.p, 1);
  } else {
    sb_printf(&t, "select f, f as v from %s", F);
    V = cx_cte(x, t.p, 0);
  }
  sb_free(&t);
  int ok = 1;
  for (int i = 0; ok && i < s->nc; i++) {
    qcons *c = &s->c[i];
    const char *q = cons_sql(x, s, c, F, V);
    if (!q) {
      ok = 0;
      break;
    }
    sbuf w = {0};
    if (mode == M_REPORT) sb_printf(&w, "select %d as k, f, v, p, m from (%s) x", tm_add(x, s, c), q);
    else sb_printf(&w, "select f from (%s) x", q);
    part_add(ps, w.p);
    sb_free(&w);
  }
  for (int i = 0; ok && i < s->nprops; i++) {
    qshape *P = s->props[i];
    const char *FP = F;
    if (s->prop) FP = cand_of(x, V);
    if (mode == M_REPORT && s->prop) {
      parts sub = {{0}, 0, "\nunion all\n"};
      ok = emit_shape(x, P, FP, mode, &sub);
      if (ok && sub.n) {
        sbuf w = {0};
        sb_printf(&w, "select r.k, r.f, r.v, r.p, r.m from (%s) r join %s pv on pv.v = r.f", sub.b.p, V);
        part_add(ps, w.p);
        sb_free(&w);
      }
      sb_free(&sub.b);
    } else if (mode == M_REPORT || !s->prop) ok = emit_shape(x, P, FP, mode, ps);
    else {
      const char *N = nonconf(x, P, FP);
      if (!N) ok = 0;
      else {
        sbuf w = {0};
        sb_printf(&w, "select %s.f from %s where %s.v in (select f from %s)", V, V, V, N);
        part_add(ps, w.p);
        sb_free(&w);
      }
    }
  }
  x->visiting[s->idx] = 0;
  return ok && !x->err.status;
}

static const char *focus_sql(qcx *x, qshape *s) {
  sbuf b = {0};
  int n = 0;
  const char *tt = 0;
  if (x->o->focus_sql) {
    sbuf e = {0};
    sb_put(&e, "select id from qshacl_focus");
    if (x->o->focus_neighbors) {
      const char *t0 = cx_cte(x, e.p, 1);
      e.n = 0;
      sb_printf(&e, "select id from %s union select q.s from %s t join %s q on q.o = t.id union select q.o from %s t join %s q on q.s = t.id", t0, t0, x->D, t0, x->D);
    }
    tt = cx_cte(x, e.p, 1);
    sb_free(&e);
  }
  if (tt) {
    sb_printf(&b, "select t.id as f from %s t where false", tt);
    if (s->ntnode) {
      sb_put(&b, " or t.id = any(array[");
      for (int i = 0; i < s->ntnode; i++) {
        if (i) sb_put(&b, ", ");
        cx_const(x, &b, s->tnode[i]);
      }
      sb_put(&b, "]::bigint[])");
    }
    for (int i = 0; i < s->ntclass; i++) {
      sb_printf(&b, " or exists (select 1 from %s q where q.s = t.id and q.p = ", x->D);
      cx_const(x, &b, x->S->rdf_type);
      sb_put(&b, " and q.o = any(");
      cx_class(x, &b, s->tclass[i]);
      sb_put(&b, "))");
    }
    for (int i = 0; i < s->ntsubj; i++) {
      sb_printf(&b, " or exists (select 1 from %s q where q.s = t.id and q.p = ", x->D);
      cx_const(x, &b, s->tsubj[i]);
      sb_put(&b, ")");
    }
    for (int i = 0; i < s->ntobj; i++) {
      sb_printf(&b, " or exists (select 1 from %s q where q.o = t.id and q.p = ", x->D);
      cx_const(x, &b, s->tobj[i]);
      sb_put(&b, ")");
    }
    return sb_arena(&x->a, &b);
  }
  if (s->ntnode) {
    sb_put(&b, "select unnest(array[");
    for (int i = 0; i < s->ntnode; i++) {
      if (i) sb_put(&b, ", ");
      cx_const(x, &b, s->tnode[i]);
    }
    sb_put(&b, "]::bigint[]) as f");
    n++;
  }
  for (int i = 0; i < s->ntclass; i++) {
    sb_printf(&b, "%sselect q.s as f from %s q where q.p = ", n++ ? " union " : "", x->D);
    cx_const(x, &b, x->S->rdf_type);
    sb_put(&b, " and q.o = any(");
    cx_class(x, &b, s->tclass[i]);
    sb_put(&b, ")");
  }
  for (int i = 0; i < s->ntsubj; i++) {
    sb_printf(&b, "%sselect q.s as f from %s q where q.p = ", n++ ? " union " : "", x->D);
    cx_const(x, &b, s->tsubj[i]);
  }
  for (int i = 0; i < s->ntobj; i++) {
    sb_printf(&b, "%sselect q.o as f from %s q where q.p = ", n++ ? " union " : "", x->D);
    cx_const(x, &b, s->tobj[i]);
  }
  if (!n) sb_put(&b, "select " NB " as f where false");
  return sb_arena(&x->a, &b);
}

QI const char *compile_shape_report(qcx *x, qshape *s) {
  sb_free(&x->defs);
  x->ndefs = 0;
  if (s->deactivated || !(s->ntnode + s->ntclass + s->ntsubj + s->ntobj)) return 0;
  const char *fs = focus_sql(x, s);
  sbuf w = {0};
  sb_printf(&w, "select distinct f from (%s) x where f is not null", fs);
  const char *F = cx_cte(x, w.p, 1);
  sb_free(&w);
  parts ps = {{0}, 0, "\nunion all\n"};
  if (!emit_shape(x, s, F, M_REPORT, &ps) || !ps.n) {
    sb_free(&ps.b);
    return 0;
  }
  sbuf out = {0};
  sb_printf(&out, "with recursive %c%s\nselect k, f, v, p, m from (%s) r", MK_TV, x->defs.p, ps.b.p);
  if (x->o->limit > 0) sb_printf(&out, " limit %lld", x->o->limit + 1);
  sb_free(&ps.b);
  return sb_arena(&x->a, &out);
}
