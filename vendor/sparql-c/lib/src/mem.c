#include "internal.h"

#include <stdlib.h>
#include <string.h>

static void *d_malloc(size_t n) { return malloc(n); }
static void *d_realloc(void *p, size_t n) { return realloc(p, n); }
static void d_free(void *p) { free(p); }

const sp_alloc sp_default_alloc = {d_malloc, d_realloc, d_free};

void *sp_ar_alloc(sp_arena *a, size_t n) {
  if (a->oom) return 0;
  n = (n + 7) & ~(size_t)7;
  sp_chunk *c = a->head;
  if (!c || c->cap - c->used < n) {
    size_t cap = n > 16384 ? n : 16384;
    if (cap > (size_t)INT64_MAX / 2 || !(c = a->al->malloc(sizeof *c + cap))) {
      a->oom = 1;
      return 0;
    }
    c->next = a->head;
    c->cap = cap;
    c->used = 0;
    a->head = c;
  }
  void *r = (char *)c + sizeof *c + c->used;
  c->used += n;
  memset(r, 0, n);
  return r;
}

char *sp_ar_dup(sp_arena *a, const char *s, int n) {
  char *d = sp_ar_alloc(a, (size_t)n + 1);
  if (d && n > 0) memcpy(d, s, (size_t)n);
  return d;
}

void sp_arena_free(sp_arena *a) {
  if (!a) return;
  const sp_alloc *al = a->al;
  for (sp_chunk *c = a->head; c;) {
    sp_chunk *n = c->next;
    al->free(c);
    c = n;
  }
  al->free(a);
}

sp_node *sp_ar_node(sp_arena *a, int type, int line, int col) {
  sp_node *n = sp_ar_alloc(a, sizeof *n);
  if (!n) return 0;
  n->type = type;
  n->line = line;
  n->col = col;
  n->offset = n->limit = -1;
  return n;
}

int sp_ar_add(sp_arena *a, sp_node *parent, sp_node *kid) {
  if (!parent || !kid) return 0;
  int n = parent->nkids;
  if (n == 0 || (n >= 4 && (n & (n - 1)) == 0)) {
    int cap = n == 0 ? 4 : 2 * n;
    sp_node **k = sp_ar_alloc(a, sizeof *k * (size_t)cap);
    if (!k) return 0;
    if (n) memcpy(k, parent->kids, sizeof *k * (size_t)n);
    parent->kids = k;
  }
  parent->kids[parent->nkids++] = kid;
  return 1;
}

SP_PUBLIC void sp_free(void *p, const sp_alloc *a) {
  if (p) (a ? a : &sp_default_alloc)->free(p);
}
