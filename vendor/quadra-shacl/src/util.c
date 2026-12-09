struct qa_blk {
  qa_blk *next;
  size_t cap, used;
};

QI void *xmalloc(size_t n) {
  void *p = malloc(n ? n : 1);
  if (!p) {
    fputs("quadra-shacl: out of memory\n", stderr);
    abort();
  }
  return p;
}

QI void *xrealloc(void *p, size_t n) {
  void *r = realloc(p, n ? n : 1);
  if (!r) {
    fputs("quadra-shacl: out of memory\n", stderr);
    abort();
  }
  return r;
}

QI void *qa_alloc(qarena *a, size_t n) {
  n = (n + 15) & ~(size_t)15;
  qa_blk *b = a->head;
  if (!b || b->cap - b->used < n) {
    size_t cap = n > 65536 ? n : 65536;
    b = xmalloc(sizeof *b + 16 + cap);
    b->next = a->head;
    b->cap = cap;
    b->used = 0;
    a->head = b;
  }
  char *base = (char *)(b + 1);
  base += (16 - ((size_t)base & 15)) & 15;
  void *r = base + b->used;
  b->used += n;
  memset(r, 0, n);
  return r;
}

QI char *qa_dupn(qarena *a, const char *s, size_t n) {
  char *r = qa_alloc(a, n + 1);
  memcpy(r, s, n);
  r[n] = 0;
  return r;
}

QI char *qa_dup(qarena *a, const char *s) { return qa_dupn(a, s, strlen(s)); }

QI int *qa_ints(qarena *a, const int *src, int n) {
  int *r = qa_alloc(a, sizeof *r * (size_t)(n + 1));
  if (n) memcpy(r, src, sizeof *r * (size_t)n);
  return r;
}

QI void qa_free(qarena *a) {
  while (a->head) {
    qa_blk *n = a->head->next;
    free(a->head);
    a->head = n;
  }
}

QI void sb_putn(sbuf *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap * 2 : 256;
    while (cap < b->n + n + 1) cap *= 2;
    b->p = xrealloc(b->p, cap);
    b->cap = cap;
  }
  memcpy(b->p + b->n, s, n);
  b->n += n;
  b->p[b->n] = 0;
}

QI void sb_put(sbuf *b, const char *s) { sb_putn(b, s, strlen(s)); }

QI void sb_putc(sbuf *b, char c) { sb_putn(b, &c, 1); }

QI void sb_printf(sbuf *b, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(0, 0, fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  if (b->n + (size_t)n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap * 2 : 256;
    while (cap < b->n + (size_t)n + 1) cap *= 2;
    b->p = xrealloc(b->p, cap);
    b->cap = cap;
  }
  va_start(ap, fmt);
  vsnprintf(b->p + b->n, (size_t)n + 1, fmt, ap);
  va_end(ap);
  b->n += (size_t)n;
}

QI void sb_sqlstr(sbuf *b, const char *s) {
  sb_putc(b, '\'');
  for (; *s; s++) {
    if (*s == '\'') sb_putc(b, '\'');
    sb_putc(b, *s);
  }
  sb_putc(b, '\'');
}

QI void sb_free(sbuf *b) {
  free(b->p);
  b->p = 0;
  b->n = b->cap = 0;
}

QI char *sb_arena(qarena *a, sbuf *b) {
  char *r = qa_dupn(a, b->p ? b->p : "", b->n);
  sb_free(b);
  return r;
}

QI void iv_push(ivec *v, int x) {
  if (v->n == v->cap) {
    v->cap = v->cap ? v->cap * 2 : 16;
    v->v = xrealloc(v->v, sizeof *v->v * (size_t)v->cap);
  }
  v->v[v->n++] = x;
}

QI void iv_free(ivec *v) {
  free(v->v);
  v->v = 0;
  v->n = v->cap = 0;
}

QI int qerr(qshacl_err *e, int status, const char *fmt, ...) {
  if (!e || e->status) return -1;
  e->status = status;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(e->msg, sizeof e->msg, fmt, ap);
  va_end(ap);
  return -1;
}
