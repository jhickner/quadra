#define NUL LLONG_MIN

typedef struct {
  int k;
  long long f, v, p, m;
} qrow;

typedef struct {
  long long *keys;
  char **vals;
  int cap, cnt;
} idmap;

static unsigned long long mix(long long k) {
  unsigned long long x = (unsigned long long)k;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  return x;
}

static char **im_slot(idmap *m, long long k, int add) {
  if (add && (m->cnt + 1) * 2 > m->cap) {
    int nc = m->cap ? m->cap * 2 : 1024;
    long long *nk = xmalloc(sizeof *nk * (size_t)nc);
    char **nv = calloc((size_t)nc, sizeof *nv);
    if (!nv) abort();
    for (int i = 0; i < nc; i++) nk[i] = NUL;
    for (int i = 0; i < m->cap; i++)
      if (m->keys[i] != NUL) {
        unsigned h = (unsigned)(mix(m->keys[i]) & (unsigned)(nc - 1));
        while (nk[h] != NUL) h = (h + 1) & (unsigned)(nc - 1);
        nk[h] = m->keys[i];
        nv[h] = m->vals[i];
      }
    free(m->keys);
    free(m->vals);
    m->keys = nk;
    m->vals = nv;
    m->cap = nc;
  }
  if (!m->cap) return 0;
  unsigned h = (unsigned)(mix(k) & (unsigned)(m->cap - 1));
  while (m->keys[h] != NUL) {
    if (m->keys[h] == k) return &m->vals[h];
    h = (h + 1) & (unsigned)(m->cap - 1);
  }
  if (!add) return 0;
  m->keys[h] = k;
  m->cnt++;
  return &m->vals[h];
}

static void im_free(idmap *m) {
  free(m->keys);
  free(m->vals);
}

QI char *nt_str(qarena *a, const rdfg *g, int id) {
  sbuf b = {0};
  rg_nt_buf(&b, g, id);
  return sb_arena(a, &b);
}

void qshacl_check_opts_init(qshacl_check_opts *o) {
  memset(o, 0, sizeof *o);
  o->as_of = -1;
}

int qshacl_shapes_compile(const qshacl_shapes_opts *o, qshacl_shapes **out, qshacl_err *err) {
  *out = 0;
  if (err) err->status = 0, err->msg[0] = 0;
  if (!o || (!o->turtle && !o->path && !o->triples)) return qerr(err, 400, "no shapes source");
  qshacl_shapes *S = calloc(1, sizeof *S);
  if (!S) return qerr(err, 500, "out of memory");
  rg_init(&S->g);
  int rc = 0;
  if (o->triples) {
    for (int i = 0; i < o->ntriples && !rc; i++) {
      int t[3];
      const char *x[3] = {o->triples[i].s, o->triples[i].p, o->triples[i].o};
      for (int k = 0; k < 3 && !rc; k++)
        if (!x[k] || !rg_parse_nt_term(&S->g, x[k], &t[k])) rc = qerr(err, 400, "bad N-Triples term in shapes row %d", i);
      if (!rc) rg_add(&S->g, t[0], t[1], t[2]);
    }
  } else rc = rg_parse(&S->g, o->path, o->turtle, o->turtle ? strlen(o->turtle) : 0, o->base, err);
  if (!rc) rc = shapes_build(S, err);
  if (rc) {
    qshacl_shapes_free(S);
    return -1;
  }
  if (o->log) {
    char m[96];
    snprintf(m, sizeof m, "quadra-shacl: %d shapes, %d with targets", S->nall, qshacl_shapes_count(S));
    o->log(o->log_ctx, QSHACL_LOG_INFO, m);
  }
  *out = S;
  return 0;
}

int qshacl_shapes_count(const qshacl_shapes *s) {
  int n = 0;
  for (int i = 0; i < s->nall; i++) n += s->all[i]->top;
  return n;
}

void qshacl_shapes_free(qshacl_shapes *S) {
  if (!S) return;
  free(S->all);
  iv_free(&S->comps);
  qa_free(&S->a);
  rg_clear(&S->g);
  free(S);
}

static PGresult *q_exec(qcx *x, const char *sql, int n, const char *const *vals) {
  if (x->o->log) cx_log(x, QSHACL_LOG_DEBUG, sql);
  PGresult *r = n ? PQexecParams(x->db, sql, n, 0, vals, 0, 0, 0) : PQexec(x->db, sql);
  ExecStatusType st = PQresultStatus(r);
  if (st != PGRES_TUPLES_OK && st != PGRES_COMMAND_OK) {
    cx_fail(x, 500, "postgres: %s", PQresultErrorMessage(r));
    PQclear(r);
    return 0;
  }
  return r;
}

static void arr_text(sbuf *b, const char *s) {
  sb_putc(b, '"');
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') sb_putc(b, '\\');
    sb_putc(b, *s);
  }
  sb_putc(b, '"');
}

static void scan_markers(const char *s, char *used, char *cls, int nt) {
  for (; *s; s++) {
    if (*s != MK_TERM && *s != MK_CLASS) continue;
    int id = atoi(s + 1);
    if (id < 0 || id >= nt) continue;
    used[id] = 1;
    if (*s == MK_CLASS) cls[id] = 1;
  }
}

typedef struct {
  long long *sid;
  int *vterm;
  int nv;
  const char **clos;
  const char *T;
  const char *tv;
} resolved;

static int resolve(qcx *x, const char **stmts, int ns, resolved *rs) {
  const rdfg *g = x->g;
  qarena *a = &x->a;
  int nt = g->nt, sco = x->S->rdfs_sub;
  char *used = qa_alloc(a, (size_t)nt + 1), *cls = qa_alloc(a, (size_t)nt + 1);
  for (int i = 0; i < ns; i++) scan_markers(stmts[i], used, cls, nt);
  used[sco] = 1;
  for (int i = 0; i < nt; i++)
    if (used[i] && g->t[i].kind == TK_LIT) {
      int d = rg_iri(g, g->t[i].dt);
      if (d >= 0) used[d] = 1;
    }
  rs->sid = qa_alloc(a, sizeof *rs->sid * ((size_t)nt + 1));
  for (int i = 0; i < nt; i++) rs->sid[i] = NUL;
  sbuf ar[5] = {{0}};
  int nq = 0;
  for (int k = 0; k < 5; k++) sb_putc(&ar[k], '{');
  for (int i = 0; i < nt; i++) {
    if (!used[i] || g->t[i].kind == TK_BNODE) continue;
    const rterm *t = &g->t[i];
    if (nq++)
      for (int k = 0; k < 5; k++) sb_putc(&ar[k], ',');
    sb_printf(&ar[0], "%d", i);
    sb_printf(&ar[1], "%d", t->kind);
    arr_text(&ar[2], t->lex);
    arr_text(&ar[3], t->kind == TK_LIT ? t->dt : "");
    arr_text(&ar[4], t->lang);
  }
  for (int k = 0; k < 5; k++) sb_putc(&ar[k], '}');
  const char *vals[5] = {ar[0].p, ar[1].p, ar[2].p, ar[3].p, ar[4].p};
  PGresult *r = q_exec(x,
                       "select x.i, t.id from unnest($1::int[], $2::int2[], $3::text[], $4::text[], $5::text[]) as x(i, k, lex, dt, lang) "
                       "left join term t on t.h = sp_hash(x.k, x.lex, x.dt, x.lang)",
                       5, vals);
  for (int k = 0; k < 5; k++) sb_free(&ar[k]);
  if (!r) return 0;
  for (int i = 0; i < PQntuples(r); i++)
    if (!PQgetisnull(r, i, 1)) {
      int ti = atoi(PQgetvalue(r, i, 0));
      if (ti >= 0 && ti < nt) rs->sid[ti] = atoll(PQgetvalue(r, i, 1));
    }
  PQclear(r);
  rs->vterm = qa_alloc(a, sizeof *rs->vterm * ((size_t)nt + 1));
  for (int i = 0; i < nt; i++)
    if (used[i] && rs->sid[i] == NUL) {
      rs->vterm[rs->nv] = i;
      rs->sid[i] = -(long long)(++rs->nv);
    }
  if (rs->nv) {
    sbuf tv = {0};
    sb_put(&tv, "tv(id, kind, lex, dt, lang) as (values ");
    for (int j = 0; j < rs->nv; j++) {
      const rterm *t = &g->t[rs->vterm[j]];
      sb_printf(&tv, "%s(%lld::bigint, %d::int2, ", j ? ", " : "", -(long long)(j + 1), t->kind);
      sb_sqlstr(&tv, t->lex);
      int d = t->kind == TK_LIT ? rg_iri(g, t->dt) : -1;
      if (d >= 0) sb_printf(&tv, ", %lld::bigint, ", rs->sid[d]);
      else sb_put(&tv, ", null::bigint, ");
      sb_sqlstr(&tv, t->lang);
      sb_put(&tv, "::text)");
    }
    sb_put(&tv, "),\n");
    rs->tv = sb_arena(a, &tv);
    rs->T = "(select id, kind, lex, dt, lang from term union all select id, kind, lex, dt, lang from tv)";
  } else {
    rs->tv = "";
    rs->T = "term";
  }
  rs->clos = qa_alloc(a, sizeof *rs->clos * ((size_t)nt + 1));
  sbuf roots = {0};
  int nr = 0;
  sb_putc(&roots, '{');
  for (int i = 0; i < nt; i++)
    if (cls[i] && rs->sid[i] > 0) sb_printf(&roots, "%s%lld", nr++ ? "," : "", rs->sid[i]);
  sb_putc(&roots, '}');
  sbuf *acc = qa_alloc(a, sizeof *acc * ((size_t)nt + 1));
  if (nr) {
    sbuf q = {0};
    sb_printf(&q, "with recursive sc(root, c) as (select r, r from unnest($1::bigint[]) r union select sc.root, q.s from sc join %s q on q.o = sc.c and q.p = %lld) select root, c from sc", x->D, rs->sid[sco]);
    const char *v1[1] = {roots.p};
    r = q_exec(x, q.p, 1, v1);
    sb_free(&q);
    if (!r) return sb_free(&roots), 0;
    for (int i = 0; i < PQntuples(r); i++) {
      long long root = atoll(PQgetvalue(r, i, 0));
      for (int j = 0; j < nt; j++)
        if (cls[j] && rs->sid[j] == root) sb_printf(&acc[j], "%s%s", acc[j].n ? "," : "", PQgetvalue(r, i, 1));
    }
    PQclear(r);
  }
  sb_free(&roots);
  for (int i = 0; i < nt; i++)
    if (cls[i]) {
      sbuf c = {0};
      if (acc[i].n) sb_printf(&c, "'{%s}'::bigint[]", acc[i].p);
      else sb_printf(&c, "array[%lld]::bigint[]", rs->sid[i]);
      rs->clos[i] = sb_arena(a, &c);
      sb_free(&acc[i]);
    }
  return 1;
}

static char *substitute(const char *s, const resolved *rs) {
  sbuf b = {0};
  for (; *s; s++) {
    if (*s == MK_TERM || *s == MK_CLASS) {
      int isc = *s == MK_CLASS;
      int id = atoi(s + 1);
      while (*s && *s != MK_END) s++;
      if (isc) sb_put(&b, rs->clos[id]);
      else sb_printf(&b, "%lld", rs->sid[id]);
      if (!*s) break;
    } else if (*s == MK_T) sb_put(&b, rs->T);
    else if (*s == MK_TV) sb_put(&b, rs->tv);
    else sb_putc(&b, *s);
  }
  return b.p;
}

static void disp(sbuf *b, const char *nt) {
  if (!nt) return;
  size_t n = strlen(nt);
  if (nt[0] == '<' && n >= 2) {
    sb_putn(b, nt + 1, n - 2);
    return;
  }
  if (nt[0] != '"') {
    sb_put(b, nt);
    return;
  }
  for (const char *p = nt + 1; *p && *p != '"'; p++) {
    if (*p == '\\' && p[1]) {
      p++;
      sb_putc(b, *p == 'n' ? '\n' : *p == 't' ? '\t' : *p == 'r' ? '\r' : *p);
    } else sb_putc(b, *p);
  }
}

static void lit_nt(sbuf *b, const char *text) {
  sb_putc(b, '"');
  for (const char *p = text; *p; p++) {
    if (*p == '\n') sb_put(b, "\\n");
    else if (*p == '\r') sb_put(b, "\\r");
    else {
      if (*p == '"' || *p == '\\') sb_putc(b, '\\');
      sb_putc(b, *p);
    }
  }
  sb_putc(b, '"');
}

static char *fill_template(qcx *x, const qcons *c, const char *msg_nt, const char *focus, const char *value, const char *path) {
  const rdfg *g = x->g;
  sbuf raw = {0};
  disp(&raw, msg_nt);
  if (!raw.p || !strchr(raw.p, '{')) {
    sb_free(&raw);
    return qa_dup(&x->a, msg_nt);
  }
  const char *tail = strrchr(msg_nt, '"');
  sbuf o = {0};
  for (const char *p = raw.p; *p; p++) {
    const char *e = (*p == '{' && (p[1] == '$' || p[1] == '?')) ? strchr(p, '}') : 0;
    if (e) {
      size_t nl = (size_t)(e - p - 2);
      const char *name = p + 2;
      int done = 1;
      if (nl == 4 && !strncmp(name, "this", 4)) disp(&o, focus);
      else if (nl == 5 && !strncmp(name, "value", 5)) disp(&o, value);
      else if (nl == 4 && !strncmp(name, "path", 4)) disp(&o, path);
      else {
        done = 0;
        for (int i = 0; c && i < c->nparams; i++) {
          const char *iri = g->t[c->pnames[i]].lex;
          size_t il = strlen(iri);
          if (il > nl && !strncmp(iri + il - nl, name, nl) && strchr("#/:", iri[il - nl - 1]) && c->pvals[i] >= 0) {
            sbuf v = {0};
            rg_nt_buf(&v, g, c->pvals[i]);
            disp(&o, v.p);
            sb_free(&v);
            done = 1;
            break;
          }
        }
      }
      if (done) {
        p = e;
        continue;
      }
    }
    sb_putc(&o, *p);
  }
  sbuf full = {0};
  lit_nt(&full, o.p ? o.p : "");
  if (tail && tail[1]) sb_put(&full, tail + 1);
  sb_free(&o);
  sb_free(&raw);
  return sb_arena(&x->a, &full);
}

static char *default_msg(qcx *x, const qcons *c) {
  const rdfg *g = x->g;
  sbuf b = {0}, t = {0};
  if (c->term >= 0) rg_nt_buf(&t, g, c->term);
  const char *ts = t.p ? t.p : "";
  switch (c->comp) {
  case C_CLASS: sb_printf(&b, "Value is not an instance of %s", ts); break;
  case C_DATATYPE: sb_printf(&b, "Value does not have datatype %s", ts); break;
  case C_NODEKIND: sb_printf(&b, "Value does not have node kind %s", ts); break;
  case C_MINCOUNT: sb_printf(&b, "Fewer than %lld values", c->n); break;
  case C_MAXCOUNT: sb_printf(&b, "More than %lld values", c->n); break;
  case C_MINEXC: sb_printf(&b, "Value is not greater than %s", ts); break;
  case C_MININC: sb_printf(&b, "Value is less than %s", ts); break;
  case C_MAXEXC: sb_printf(&b, "Value is not less than %s", ts); break;
  case C_MAXINC: sb_printf(&b, "Value is greater than %s", ts); break;
  case C_MINLEN: sb_printf(&b, "Value has fewer than %lld characters", c->n); break;
  case C_MAXLEN: sb_printf(&b, "Value has more than %lld characters", c->n); break;
  case C_PATTERN: sb_printf(&b, "Value does not match pattern %s", ts); break;
  case C_LANGIN: sb_put(&b, "Language tag is not in the allowed list"); break;
  case C_UNIQUELANG: sb_put(&b, "Language tag is used more than once"); break;
  case C_EQUALS: sb_printf(&b, "Values differ from the values of %s", ts); break;
  case C_DISJOINT: sb_printf(&b, "Value is also a value of %s", ts); break;
  case C_LT: sb_printf(&b, "Value is not less than the values of %s", ts); break;
  case C_LTE: sb_printf(&b, "Value is greater than the values of %s", ts); break;
  case C_NOT: sb_printf(&b, "Value conforms to shape %s", ts); break;
  case C_AND: sb_put(&b, "Value does not conform to every shape in sh:and"); break;
  case C_OR: sb_put(&b, "Value does not conform to any shape in sh:or"); break;
  case C_XONE: sb_put(&b, "Value does not conform to exactly one shape in sh:xone"); break;
  case C_NODE: sb_printf(&b, "Value does not conform to shape %s", ts); break;
  case C_QMIN: sb_printf(&b, "Fewer than %lld values conform to shape %s", c->n, ts); break;
  case C_QMAX: sb_printf(&b, "More than %lld values conform to shape %s", c->n, ts); break;
  case C_CLOSED: sb_put(&b, "Predicate is not allowed by the closed shape"); break;
  case C_HASVALUE: sb_printf(&b, "Missing value %s", ts); break;
  case C_IN: sb_put(&b, "Value is not in the allowed list"); break;
  default: break;
  }
  sb_free(&t);
  if (!b.n) return 0;
  sbuf l = {0};
  lit_nt(&l, b.p);
  sb_free(&b);
  return sb_arena(&x->a, &l);
}

static const char *lookup(idmap *m, long long id) {
  if (id == NUL) return 0;
  char **s = im_slot(m, id, 0);
  return s ? *s : 0;
}

static int decode(qcx *x, const qrow *rows, int nrows, const resolved *rs, idmap *m) {
  const rdfg *g = x->g;
  long long *ids = qa_alloc(&x->a, sizeof *ids * ((size_t)nrows * 4 + 1));
  int n = 0;
  for (int i = 0; i < nrows; i++) {
    long long v[4] = {rows[i].f, rows[i].v, rows[i].p, rows[i].m};
    for (int j = 0; j < 4; j++) {
      if (v[j] == NUL || im_slot(m, v[j], 0)) continue;
      char **s = im_slot(m, v[j], 1);
      *s = 0;
      if (v[j] < 0 && -v[j] <= rs->nv) *s = nt_str(&x->a, g, rs->vterm[-v[j] - 1]);
      else if (v[j] > 0) ids[n++] = v[j];
    }
  }
  for (int at = 0; at < n; at += 20000) {
    sbuf a = {0};
    sb_putc(&a, '{');
    for (int i = at; i < n && i < at + 20000; i++) sb_printf(&a, "%s%lld", i > at ? "," : "", ids[i]);
    sb_putc(&a, '}');
    const char *vals[1] = {a.p};
    PGresult *r = q_exec(x, "select x, sp_ntid(x) from unnest($1::bigint[]) x", 1, vals);
    sb_free(&a);
    if (!r) return 0;
    for (int i = 0; i < PQntuples(r); i++) {
      char **s = im_slot(m, atoll(PQgetvalue(r, i, 0)), 0);
      if (s && !PQgetisnull(r, i, 1)) *s = qa_dup(&x->a, PQgetvalue(r, i, 1));
    }
    PQclear(r);
  }
  return 1;
}

typedef struct {
  qshacl_alloc_fn alloc;
  void *arena;
  int oom;
} carena;

static const char *cdup(carena *c, const char *s) {
  if (!s) return 0;
  size_t n = strlen(s);
  char *r = c->alloc(c->arena, n + 1);
  if (!r) {
    c->oom = 1;
    return 0;
  }
  memcpy(r, s, n + 1);
  return r;
}

typedef struct {
  int k;
  qshacl_result r;
} srow;

static int cmp_str(const char *a, const char *b) { return strcmp(a ? a : "", b ? b : ""); }

static int cmp_rows(const void *x, const void *y) {
  const srow *a = x, *b = y;
  if (a->k != b->k) return a->k < b->k ? -1 : 1;
  int c = cmp_str(a->r.focus, b->r.focus);
  if (c) return c;
  c = cmp_str(a->r.path, b->r.path);
  if (c) return c;
  return cmp_str(a->r.value, b->r.value);
}

static qshacl_report *build_report(qcx *x, const qrow *rows, int nrows, idmap *m, carena *ca) {
  const rdfg *g = x->g;
  qarena *a = &x->a;
  srow *sr = qa_alloc(a, sizeof *sr * ((size_t)nrows + 1));
  for (int i = 0; i < nrows; i++) {
    qtmpl *t = &x->tm[rows[i].k];
    qshacl_result *r = &sr[i].r;
    sr[i].k = rows[i].k;
    const char *f = lookup(m, rows[i].f), *p = lookup(m, rows[i].p), *mm = lookup(m, rows[i].m);
    r->focus = f ? f : "";
    r->value = lookup(m, rows[i].v);
    if (p) r->path = r->path_ttl = p;
    else if (t->s->prop) {
      sbuf ps = {0}, pt = {0};
      path_sparql(&ps, g, t->s->path);
      path_turtle(&pt, g, t->s->path);
      r->path = sb_arena(a, &ps);
      r->path_ttl = sb_arena(a, &pt);
    }
    r->shape = nt_str(a, g, t->s->node);
    if (t->c->compiri >= 0) r->component = nt_str(a, g, t->c->compiri);
    else {
      sbuf cs = {0};
      sb_printf(&cs, "<%s>", comp_iri(t->c->comp));
      r->component = sb_arena(a, &cs);
    }
    r->severity = nt_str(a, g, t->s->severity);
    r->constraint = t->c->comp == C_SPARQL ? nt_str(a, g, t->c->node) : 0;
    const char **msgs = 0;
    int nm = 0;
    if (mm) {
      msgs = qa_alloc(a, sizeof *msgs);
      msgs[nm++] = mm;
    } else {
      const int *src = t->c->nmsgs ? t->c->msgs : t->s->msgs;
      int ns = t->c->nmsgs ? t->c->nmsgs : t->s->nmsgs;
      msgs = qa_alloc(a, sizeof *msgs * ((size_t)ns + 1));
      for (int j = 0; j < ns; j++) msgs[nm++] = fill_template(x, t->c, nt_str(a, g, src[j]), r->focus, r->value, r->path);
      if (!ns && (msgs[0] = default_msg(x, t->c))) nm = 1;
    }
    r->messages = msgs;
    r->nmessages = nm;
  }
  qsort(sr, (size_t)nrows, sizeof *sr, cmp_rows);
  qshacl_report *rep = ca->alloc(ca->arena, sizeof *rep);
  qshacl_result *out = ca->alloc(ca->arena, sizeof *out * ((size_t)nrows + 1));
  if (!rep || !out) return 0;
  memset(rep, 0, sizeof *rep);
  for (int i = 0; i < nrows; i++) {
    const qshacl_result *s = &sr[i].r;
    qshacl_result *d = &out[i];
    d->focus = cdup(ca, s->focus);
    d->path = cdup(ca, s->path);
    d->path_ttl = cdup(ca, s->path_ttl);
    d->value = cdup(ca, s->value);
    d->shape = cdup(ca, s->shape);
    d->component = cdup(ca, s->component);
    d->severity = cdup(ca, s->severity);
    d->constraint = cdup(ca, s->constraint);
    const char **ms = ca->alloc(ca->arena, sizeof *ms * ((size_t)s->nmessages + 1));
    if (!ms) return 0;
    for (int j = 0; j < s->nmessages; j++) ms[j] = cdup(ca, s->messages[j]);
    d->messages = ms;
    d->nmessages = s->nmessages;
  }
  if (ca->oom) return 0;
  rep->results = out;
  rep->n = nrows;
  rep->conforms = nrows == 0;
  return rep;
}

static int graph_scope(qcx *x, sbuf *D) {
  const qshacl_check_opts *o = x->o;
  sbuf ids = {0};
  int n = 0;
  sb_putc(&ids, '{');
  if (o->graphs) {
    for (int i = 0; i < o->ngraphs; i++) {
      if (!strcmp(o->graphs[i], "default")) {
        sb_printf(&ids, "%s0", n++ ? "," : "");
        continue;
      }
      const char *vals[1] = {o->graphs[i]};
      PGresult *r = q_exec(x, "select id from term where h = sp_hash(1, $1, '', '')", 1, vals);
      if (!r) return sb_free(&ids), 0;
      if (PQntuples(r)) sb_printf(&ids, "%s%s", n++ ? "," : "", PQgetvalue(r, 0, 0));
      PQclear(r);
    }
  } else {
    char q[200];
    if (o->as_of >= 0) snprintf(q, sizeof q, "select id from graph where added_in <= %lld and retired_in > %lld order by id", o->as_of, o->as_of);
    else snprintf(q, sizeof q, "select id from graph where retired_in = 9223372036854775807 order by id");
    PGresult *r = q_exec(x, q, 0, 0);
    if (!r) return sb_free(&ids), 0;
    for (int i = 0; i < PQntuples(r); i++) sb_printf(&ids, "%s%s", n++ ? "," : "", PQgetvalue(r, i, 0));
    PQclear(r);
  }
  sb_putc(&ids, '}');
  if (o->as_of >= 0)
    sb_printf(D, "(select s, p, o from quad_head where g = any('%s'::bigint[]) and added_in <= %lld union all select s, p, o from quad_hist where g = any('%s'::bigint[]) and added_in <= %lld and retired_in > %lld)",
              ids.p, o->as_of, ids.p, o->as_of, o->as_of);
  else sb_printf(D, "(select s, p, o from quad_head where g = any('%s'::bigint[]))", ids.p);
  sb_free(&ids);
  return 1;
}

static int load_focus(qcx *x) {
  sbuf q = {0};
  sb_printf(&q,
            "create temp table if not exists qshacl_focus (id bigint primary key) on commit drop;"
            "truncate qshacl_focus;"
            "insert into qshacl_focus select distinct id from (%s) t0(id) where id is not null;"
            "analyze qshacl_focus",
            x->o->focus_sql);
  PGresult *r = q_exec(x, q.p, 0, 0);
  sb_free(&q);
  if (!r) return 0;
  PQclear(r);
  return 1;
}

static int run(qcx *x, carena *ca, qshacl_report **out) {
  if (x->o->focus_sql && !load_focus(x)) return 0;
  sbuf D = {0};
  if (!graph_scope(x, &D)) return 0;
  x->D = sb_arena(&x->a, &D);
  const qshacl_shapes *S = x->S;
  x->visiting = qa_alloc(&x->a, (size_t)S->nall + 1);
  const char **stmts = qa_alloc(&x->a, sizeof *stmts * ((size_t)S->nall + 1));
  int ns = 0;
  for (int i = 0; i < S->nall; i++) {
    if (!S->all[i]->top) continue;
    const char *q = compile_shape_report(x, S->all[i]);
    if (x->err.status) return 0;
    if (q) stmts[ns++] = q;
  }
  resolved rs;
  memset(&rs, 0, sizeof rs);
  if (ns && !resolve(x, stmts, ns, &rs)) return 0;
  qrow *rows = 0;
  int nrows = 0, crows = 0, trunc = 0;
  for (int i = 0; i < ns && !trunc; i++) {
    char *sql = substitute(stmts[i], &rs);
    PGresult *r = q_exec(x, sql, 0, 0);
    free(sql);
    if (!r) return free(rows), 0;
    for (int j = 0; j < PQntuples(r); j++) {
      if (x->o->limit > 0 && nrows >= x->o->limit) {
        trunc = 1;
        break;
      }
      if (nrows == crows) rows = xrealloc(rows, sizeof *rows * (size_t)(crows = crows ? crows * 2 : 256));
      qrow *w = &rows[nrows++];
      w->k = atoi(PQgetvalue(r, j, 0));
      w->f = PQgetisnull(r, j, 1) ? NUL : atoll(PQgetvalue(r, j, 1));
      w->v = PQgetisnull(r, j, 2) ? NUL : atoll(PQgetvalue(r, j, 2));
      w->p = PQgetisnull(r, j, 3) ? NUL : atoll(PQgetvalue(r, j, 3));
      w->m = PQgetisnull(r, j, 4) ? NUL : atoll(PQgetvalue(r, j, 4));
      if (w->k < 0 || w->k >= x->ntm) {
        int k = w->k;
        PQclear(r);
        free(rows);
        return cx_fail(x, 500, "result row with unknown template %d", k);
      }
    }
    PQclear(r);
  }
  idmap m = {0};
  qshacl_report *rep = decode(x, rows, nrows, &rs, &m) ? build_report(x, rows, nrows, &m, ca) : 0;
  im_free(&m);
  free(rows);
  if (!rep) return x->err.status ? 0 : cx_fail(x, 500, "out of memory in result arena");
  rep->truncated = trunc;
  *out = rep;
  return 1;
}

int qshacl_check(const qshacl_shapes *S, PGconn *db, const qshacl_check_opts *opts, qshacl_alloc_fn alloc, void *arena,
                 qshacl_report **out, qshacl_err *err) {
  qshacl_check_opts dflt;
  if (!opts) qshacl_check_opts_init(&dflt), opts = &dflt;
  if (err) err->status = 0, err->msg[0] = 0;
  *out = 0;
  if (!S || !db || !alloc) return qerr(err, 400, "shapes, connection and allocator are required");
  qcx x;
  memset(&x, 0, sizeof x);
  x.S = S;
  x.g = &S->g;
  x.o = opts;
  x.db = db;
  x.sp = spg_open(db);
  if (!x.sp) return qerr(err, 500, "out of memory");
  carena ca = {alloc, arena, 0};
  int own = PQtransactionStatus(db) == PQTRANS_IDLE;
  int ok = 1;
  if (own) {
    PGresult *r = q_exec(&x, "begin isolation level repeatable read", 0, 0);
    if (r) PQclear(r);
    else ok = 0;
  }
  if (ok) ok = run(&x, &ca, out);
  if (own) PQclear(PQexec(db, ok ? "commit" : "rollback"));
  spg_close(x.sp);
  sb_free(&x.defs);
  free(x.tm);
  qa_free(&x.a);
  if (!ok) {
    if (err) *err = x.err;
    return -1;
  }
  if (!(*out)->conforms) {
    char m[96];
    snprintf(m, sizeof m, "%d%s SHACL violations", (*out)->n, (*out)->truncated ? "+" : "");
    cx_log(&x, QSHACL_LOG_INFO, m);
    return qerr(err, 422, "%s", m);
  }
  return 0;
}
