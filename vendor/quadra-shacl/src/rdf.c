static unsigned hkey(int kind, const char *lex, const char *dt, const char *lang) {
  unsigned h = 2166136261u ^ (unsigned)kind;
  for (const char *s = lex; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
  h = (h ^ 1) * 16777619u;
  for (const char *s = dt; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
  h = (h ^ 2) * 16777619u;
  for (const char *s = lang; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
  return h;
}

QI void rg_init(rdfg *g) { memset(g, 0, sizeof *g); }

QI void rg_clear(rdfg *g) {
  qa_free(&g->a);
  free(g->t);
  free(g->h);
  free(g->tr);
  free(g->spo);
  free(g->pos);
  free(g->osp);
  free(g->blabels);
  memset(g, 0, sizeof *g);
}

static int same(const rterm *t, int kind, const char *lex, const char *dt, const char *lang) {
  return t->kind == kind && !strcmp(t->lex, lex) && !strcmp(t->dt, dt) && !strcmp(t->lang, lang);
}

QI int rg_find(const rdfg *g, int kind, const char *lex, const char *dt, const char *lang) {
  if (!g->hcap) return -1;
  dt = dt ? dt : "";
  lang = lang ? lang : "";
  unsigned h = hkey(kind, lex, dt, lang) & (unsigned)(g->hcap - 1);
  while (g->h[h] >= 0) {
    if (same(&g->t[g->h[h]], kind, lex, dt, lang)) return g->h[h];
    h = (h + 1) & (unsigned)(g->hcap - 1);
  }
  return -1;
}

QI int rg_iri(const rdfg *g, const char *iri) { return rg_find(g, TK_IRI, iri, "", ""); }

QI int rg_term(rdfg *g, int kind, const char *lex, const char *dt, const char *lang) {
  dt = dt ? dt : "";
  lang = lang ? lang : "";
  int f = rg_find(g, kind, lex, dt, lang);
  if (f >= 0) return f;
  if ((g->nt + 1) * 2 > g->hcap) {
    int nc = g->hcap ? g->hcap * 2 : 256;
    int *nh = xmalloc(sizeof *nh * (size_t)nc);
    for (int i = 0; i < nc; i++) nh[i] = -1;
    for (int i = 0; i < g->nt; i++) {
      unsigned h = hkey(g->t[i].kind, g->t[i].lex, g->t[i].dt, g->t[i].lang) & (unsigned)(nc - 1);
      while (nh[h] >= 0) h = (h + 1) & (unsigned)(nc - 1);
      nh[h] = i;
    }
    free(g->h);
    g->h = nh;
    g->hcap = nc;
  }
  if (g->nt == g->ct) {
    g->ct = g->ct ? g->ct * 2 : 64;
    g->t = xrealloc(g->t, sizeof *g->t * (size_t)g->ct);
  }
  int id = g->nt++;
  g->t[id] = (rterm){kind, qa_dup(&g->a, lex), qa_dup(&g->a, dt), qa_dup(&g->a, lang)};
  unsigned h = hkey(kind, lex, dt, lang) & (unsigned)(g->hcap - 1);
  while (g->h[h] >= 0) h = (h + 1) & (unsigned)(g->hcap - 1);
  g->h[h] = id;
  return id;
}

QI void rg_add(rdfg *g, int s, int p, int o) {
  if (g->ntr == g->ctr) {
    g->ctr = g->ctr ? g->ctr * 2 : 256;
    g->tr = xrealloc(g->tr, sizeof *g->tr * (size_t)g->ctr);
  }
  g->tr[g->ntr++] = (rtriple){s, p, o};
  g->indexed = 0;
}

static void key3(const rtriple *t, int which, int k[3]) {
  if (which == 0) k[0] = t->s, k[1] = t->p, k[2] = t->o;
  else if (which == 1) k[0] = t->p, k[1] = t->o, k[2] = t->s;
  else k[0] = t->o, k[1] = t->s, k[2] = t->p;
}

static int tcmp(const rtriple *tr, int which, int a, int b) {
  int x[3], y[3];
  key3(&tr[a], which, x);
  key3(&tr[b], which, y);
  for (int i = 0; i < 3; i++)
    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

static void msort(const rtriple *tr, int which, int *ix, int *tmp, int n) {
  for (int w = 1; w < n; w *= 2) {
    for (int lo = 0; lo < n; lo += 2 * w) {
      int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
      int i = lo, j = mid, k = lo;
      while (i < mid && j < hi) tmp[k++] = tcmp(tr, which, ix[i], ix[j]) <= 0 ? ix[i++] : ix[j++];
      while (i < mid) tmp[k++] = ix[i++];
      while (j < hi) tmp[k++] = ix[j++];
    }
    memcpy(ix, tmp, sizeof *ix * (size_t)n);
  }
}

QI void rg_index(rdfg *g) {
  if (g->indexed) return;
  size_t n = (size_t)g->ntr;
  int *ix = xmalloc(sizeof(int) * (n + 1)), *tmp = xmalloc(sizeof(int) * (n + 1));
  for (size_t i = 0; i < n; i++) ix[i] = (int)i;
  msort(g->tr, 0, ix, tmp, (int)n);
  rtriple *nt = xmalloc(sizeof *nt * (n + 1));
  int m = 0;
  for (size_t i = 0; i < n; i++) {
    rtriple t = g->tr[ix[i]];
    if (m && nt[m - 1].s == t.s && nt[m - 1].p == t.p && nt[m - 1].o == t.o) continue;
    nt[m++] = t;
  }
  free(g->tr);
  g->tr = nt;
  g->ntr = g->ctr = m;
  free(g->spo);
  free(g->pos);
  free(g->osp);
  g->spo = xmalloc(sizeof(int) * ((size_t)m + 1));
  g->pos = xmalloc(sizeof(int) * ((size_t)m + 1));
  g->osp = xmalloc(sizeof(int) * ((size_t)m + 1));
  for (int i = 0; i < m; i++) g->spo[i] = g->pos[i] = g->osp[i] = i;
  msort(g->tr, 1, g->pos, tmp, m);
  msort(g->tr, 2, g->osp, tmp, m);
  free(ix);
  free(tmp);
  g->indexed = 1;
}

static int prefix_cmp(const rdfg *g, const int *ix, int i, int which, int a, int b, int nb) {
  int k[3];
  key3(&g->tr[ix[i]], which, k);
  if (k[0] != a) return k[0] < a ? -1 : 1;
  if (nb && k[1] != b) return k[1] < b ? -1 : 1;
  return 0;
}

QI void rg_match(const rdfg *g, int s, int p, int o, ivec *out) {
  out->n = 0;
  if (!g->indexed) {
    for (int i = 0; i < g->ntr; i++) {
      const rtriple *t = &g->tr[i];
      if ((s < 0 || t->s == s) && (p < 0 || t->p == p) && (o < 0 || t->o == o)) iv_push(out, i);
    }
    return;
  }
  const int *ix;
  int which, a, b, nb;
  if (s >= 0) ix = g->spo, which = 0, a = s, b = p, nb = p >= 0;
  else if (p >= 0) ix = g->pos, which = 1, a = p, b = o, nb = o >= 0;
  else if (o >= 0) ix = g->osp, which = 2, a = o, b = 0, nb = 0;
  else {
    for (int i = 0; i < g->ntr; i++) iv_push(out, i);
    return;
  }
  int lo = 0, hi = g->ntr;
  while (lo < hi) {
    int mid = lo + (hi - lo) / 2;
    if (prefix_cmp(g, ix, mid, which, a, b, nb) < 0) lo = mid + 1;
    else hi = mid;
  }
  for (int i = lo; i < g->ntr && !prefix_cmp(g, ix, i, which, a, b, nb); i++) {
    const rtriple *t = &g->tr[ix[i]];
    if ((s < 0 || t->s == s) && (p < 0 || t->p == p) && (o < 0 || t->o == o)) iv_push(out, ix[i]);
  }
}

QI void rg_objs(const rdfg *g, int s, int p, ivec *out) {
  out->n = 0;
  if (s < 0 || p < 0) return;
  rg_match(g, s, p, -1, out);
  for (int i = 0; i < out->n; i++) out->v[i] = g->tr[out->v[i]].o;
}

QI void rg_subjs(const rdfg *g, int p, int o, ivec *out) {
  out->n = 0;
  if (p < 0) return;
  rg_match(g, -1, p, o, out);
  for (int i = 0; i < out->n; i++) out->v[i] = g->tr[out->v[i]].s;
}

QI int rg_obj(const rdfg *g, int s, int p) {
  ivec m = {0};
  rg_objs(g, s, p, &m);
  int r = m.n ? m.v[0] : -1;
  iv_free(&m);
  return r;
}

QI void rg_list(const rdfg *g, int head, ivec *out) {
  int first = rg_iri(g, NS_RDF "first"), rest = rg_iri(g, NS_RDF "rest"), nil = rg_iri(g, NS_RDF "nil");
  out->n = 0;
  int cur = head;
  while (cur >= 0 && cur != nil && out->n <= g->ntr) {
    int f = rg_obj(g, cur, first);
    if (f < 0) break;
    iv_push(out, f);
    cur = rg_obj(g, cur, rest);
  }
}

QI int rg_instance(const rdfg *g, int node, int cls) {
  int type = rg_iri(g, NS_RDF "type"), sub = rg_iri(g, NS_RDFS "subClassOf");
  if (type < 0 || cls < 0 || node < 0) return 0;
  ivec stack = {0}, seen = {0}, sup = {0};
  rg_objs(g, node, type, &stack);
  int found = 0;
  while (stack.n && !found) {
    int c = stack.v[--stack.n];
    int dup = 0;
    for (int i = 0; i < seen.n && !dup; i++) dup = seen.v[i] == c;
    if (dup) continue;
    if (c == cls) {
      found = 1;
      break;
    }
    iv_push(&seen, c);
    rg_objs(g, c, sub, &sup);
    for (int i = 0; i < sup.n; i++) iv_push(&stack, sup.v[i]);
  }
  iv_free(&stack);
  iv_free(&seen);
  iv_free(&sup);
  return found;
}

static void nt_esc(sbuf *b, const char *s) {
  for (; *s; s++) {
    switch (*s) {
    case '\\': sb_put(b, "\\\\"); break;
    case '"': sb_put(b, "\\\""); break;
    case '\n': sb_put(b, "\\n"); break;
    case '\r': sb_put(b, "\\r"); break;
    case '\t': sb_put(b, "\\t"); break;
    default: sb_putc(b, *s);
    }
  }
}

QI void rg_nt_buf(sbuf *b, const rdfg *g, int id) {
  const rterm *t = &g->t[id];
  if (t->kind == TK_IRI) {
    sb_putc(b, '<');
    sb_put(b, t->lex);
    sb_putc(b, '>');
  } else if (t->kind == TK_BNODE) {
    sb_put(b, "_:");
    sb_put(b, t->lex);
  } else {
    sb_putc(b, '"');
    nt_esc(b, t->lex);
    sb_putc(b, '"');
    if (t->lang[0]) {
      sb_putc(b, '@');
      sb_put(b, t->lang);
    } else if (t->dt[0] && strcmp(t->dt, NS_XSD "string")) {
      sb_put(b, "^^<");
      sb_put(b, t->dt);
      sb_putc(b, '>');
    }
  }
}

QI int rg_bool(const rdfg *g, int s, int p, int dflt) {
  int o = rg_obj(g, s, p);
  if (o < 0 || g->t[o].kind != TK_LIT) return dflt;
  return !strcmp(g->t[o].lex, "true") && !strcmp(g->t[o].dt, NS_XSD "boolean");
}

QI int rg_intval(const rdfg *g, int s, int p, long long *out) {
  int o = rg_obj(g, s, p);
  if (o < 0 || g->t[o].kind != TK_LIT) return 0;
  char *end;
  long long v = strtoll(g->t[o].lex, &end, 10);
  if (end == g->t[o].lex) return 0;
  *out = v;
  return 1;
}

QI int rg_blank_index(const rdfg *g, const char *label) {
  for (int i = 0; i < g->nblabels; i++)
    if (!strcmp(g->blabels[i], label)) return i;
  return -1;
}

static void note_blank(rdfg *g, const char *label) {
  if (rg_blank_index(g, label) >= 0) return;
  if (g->nblabels == g->cblabels) {
    g->cblabels = g->cblabels ? g->cblabels * 2 : 32;
    g->blabels = xrealloc(g->blabels, sizeof *g->blabels * (size_t)g->cblabels);
  }
  g->blabels[g->nblabels++] = qa_dup(&g->a, label);
}

static void utf8(sbuf *b, unsigned long c) {
  char o[4];
  if (c < 0x80) o[0] = (char)c, sb_putn(b, o, 1);
  else if (c < 0x800) o[0] = (char)(0xC0 | (c >> 6)), o[1] = (char)(0x80 | (c & 0x3F)), sb_putn(b, o, 2);
  else if (c < 0x10000)
    o[0] = (char)(0xE0 | (c >> 12)), o[1] = (char)(0x80 | ((c >> 6) & 0x3F)), o[2] = (char)(0x80 | (c & 0x3F)), sb_putn(b, o, 3);
  else
    o[0] = (char)(0xF0 | (c >> 18)), o[1] = (char)(0x80 | ((c >> 12) & 0x3F)), o[2] = (char)(0x80 | ((c >> 6) & 0x3F)),
    o[3] = (char)(0x80 | (c & 0x3F)), sb_putn(b, o, 4);
}

QI int rg_parse_nt_term(rdfg *g, const char *s, int *out) {
  size_t n = strlen(s);
  if (n >= 2 && s[0] == '<' && s[n - 1] == '>') {
    char *iri = qa_dupn(&g->a, s + 1, n - 2);
    *out = rg_term(g, TK_IRI, iri, "", "");
    return 1;
  }
  if (n > 2 && s[0] == '_' && s[1] == ':') {
    note_blank(g, s + 2);
    *out = rg_term(g, TK_BNODE, s + 2, "", "");
    return 1;
  }
  if (!n || s[0] != '"') return 0;
  sbuf lex = {0};
  size_t i = 1;
  for (; i < n && s[i] != '"'; i++) {
    if (s[i] != '\\') {
      sb_putc(&lex, s[i]);
      continue;
    }
    if (++i >= n) break;
    char c = s[i];
    if (c == 'u' || c == 'U') {
      size_t len = c == 'u' ? 4 : 8;
      if (i + len >= n) break;
      char hex[9];
      memcpy(hex, s + i + 1, len);
      hex[len] = 0;
      utf8(&lex, strtoul(hex, 0, 16));
      i += len;
    } else sb_putc(&lex, c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c);
  }
  if (i >= n) {
    sb_free(&lex);
    return 0;
  }
  const char *rest = s + i + 1;
  const char *lx = lex.p ? lex.p : "";
  if (rest[0] == '@') *out = rg_term(g, TK_LIT, lx, NS_RDF "langString", rest + 1);
  else if (rest[0] == '^' && rest[1] == '^' && rest[2] == '<' && strlen(rest) > 3 && rest[strlen(rest) - 1] == '>') {
    char *dt = qa_dupn(&g->a, rest + 3, strlen(rest) - 4);
    *out = rg_term(g, TK_LIT, lx, dt, "");
  } else if (!rest[0]) *out = rg_term(g, TK_LIT, lx, NS_XSD "string", "");
  else {
    sb_free(&lex);
    return 0;
  }
  sb_free(&lex);
  return 1;
}

typedef struct {
  rdfg *g;
  SerdEnv *env;
  char err[512];
} pctx;

static int absolute(const char *s) {
  if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return 0;
  for (s++; *s; s++) {
    if (*s == ':') return 1;
    if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '+' || *s == '-' || *s == '.')) return 0;
  }
  return 0;
}

static int node_term(pctx *c, const SerdNode *nd) {
  if (nd->type == SERD_BLANK) {
    note_blank(c->g, (const char *)nd->buf);
    return rg_term(c->g, TK_BNODE, (const char *)nd->buf, "", "");
  }
  if (nd->type == SERD_URI && absolute((const char *)nd->buf)) return rg_term(c->g, TK_IRI, (const char *)nd->buf, "", "");
  SerdNode e = serd_env_expand_node(c->env, nd);
  if (!e.buf) {
    if (!c->err[0]) snprintf(c->err, sizeof c->err, "cannot expand %s", (const char *)nd->buf);
    return -1;
  }
  int id = rg_term(c->g, TK_IRI, (const char *)e.buf, "", "");
  serd_node_free(&e);
  return id;
}

static SerdStatus on_base(void *h, const SerdNode *uri) {
  pctx *c = h;
  return serd_env_set_base_uri(c->env, uri);
}

static SerdStatus on_prefix(void *h, const SerdNode *name, const SerdNode *uri) {
  pctx *c = h;
  return serd_env_set_prefix(c->env, name, uri);
}

static SerdStatus on_error(void *h, const SerdError *e) {
  pctx *c = h;
  if (c->err[0]) return SERD_SUCCESS;
  char m[400];
  va_list ap;
  va_copy(ap, *e->args);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
  vsnprintf(m, sizeof m, e->fmt, ap);
#pragma GCC diagnostic pop
  va_end(ap);
  size_t n = strlen(m);
  while (n && (m[n - 1] == '\n' || m[n - 1] == '\r')) m[--n] = 0;
  snprintf(c->err, sizeof c->err, "%s:%u:%u: %s", e->filename ? (const char *)e->filename : "<turtle>", e->line, e->col, m);
  return SERD_SUCCESS;
}

static SerdStatus on_statement(void *h, SerdStatementFlags flags, const SerdNode *gr, const SerdNode *s, const SerdNode *p,
                               const SerdNode *o, const SerdNode *dt, const SerdNode *lang) {
  (void)flags;
  (void)gr;
  pctx *c = h;
  int ts = node_term(c, s), tp = node_term(c, p), to;
  if (ts < 0 || tp < 0) return SERD_ERR_UNKNOWN;
  if (o->type == SERD_LITERAL) {
    if (lang) to = rg_term(c->g, TK_LIT, (const char *)o->buf, NS_RDF "langString", (const char *)lang->buf);
    else if (dt) {
      SerdNode e = serd_env_expand_node(c->env, dt);
      if (!e.buf) {
        if (!c->err[0]) snprintf(c->err, sizeof c->err, "cannot expand datatype %s", (const char *)dt->buf);
        return SERD_ERR_UNKNOWN;
      }
      to = rg_term(c->g, TK_LIT, (const char *)o->buf, (const char *)e.buf, "");
      serd_node_free(&e);
    } else to = rg_term(c->g, TK_LIT, (const char *)o->buf, NS_XSD "string", "");
  } else if ((to = node_term(c, o)) < 0) return SERD_ERR_UNKNOWN;
  rg_add(c->g, ts, tp, to);
  return SERD_SUCCESS;
}

static void shapes_file_uri(sbuf *b, const char *path) {
  char cwd[4096];
  sb_put(b, "file://");
  if (path[0] != '/' && getcwd(cwd, sizeof cwd)) {
    sb_put(b, cwd);
    sb_putc(b, '/');
  }
  for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
    if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("-._~/!$&'()*+,;=:@", *p))
      sb_putc(b, (char)*p);
    else
      sb_printf(b, "%%%02X", *p);
  }
}

QI int rg_parse(rdfg *g, const char *path, const char *text, size_t textn, const char *base, qshacl_err *err) {
  pctx c;
  memset(&c, 0, sizeof c);
  c.g = g;
  sbuf fu = {0};
  if (!base && path) shapes_file_uri(&fu, path);
  SerdNode bn = serd_node_from_string(SERD_URI, (const uint8_t *)(base ? base : fu.p ? fu.p : "urn:x-quadra-shacl:base"));
  c.env = serd_env_new(&bn);
  SerdReader *rd = serd_reader_new(SERD_TURTLE, &c, 0, on_base, on_prefix, on_statement, 0);
  serd_reader_set_strict(rd, 1);
  serd_reader_set_error_sink(rd, on_error, &c);
  SerdStatus st;
  if (path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
      serd_reader_free(rd);
      serd_env_free(c.env);
      sb_free(&fu);
      return qerr(err, 404, "cannot open %s", path);
    }
    st = serd_reader_read_file_handle(rd, f, (const uint8_t *)path);
    fclose(f);
  } else {
    char *t = xmalloc(textn + 8);
    memcpy(t, text, textn);
    memset(t + textn, 0, 8);
    st = serd_reader_read_string(rd, (const uint8_t *)t);
    free(t);
  }
  serd_reader_free(rd);
  serd_env_free(c.env);
  sb_free(&fu);
  if (c.err[0] || st > SERD_FAILURE) return qerr(err, 400, "%s", c.err[0] ? c.err : (const char *)serd_strerror(st));
  return 0;
}
