#include "spc.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *d_malloc(size_t n) { return malloc(n); }
static void *d_realloc(void *p, size_t n) { return realloc(p, n); }
static void d_free(void *p) { free(p); }

static sp_alloc al = {d_malloc, d_realloc, d_free};

void spc_set_alloc(const sp_alloc *a) { al = a ? *a : (sp_alloc){d_malloc, d_realloc, d_free}; }
void *spc_malloc(size_t n) { return al.malloc(n ? n : 1); }
void *spc_realloc(void *p, size_t n) { return al.realloc(p, n ? n : 1); }
void spc_free(void *p) {
  if (p) al.free(p);
}

static char *vfmt(const char *fmt, va_list ap) {
  va_list cp;
  va_copy(cp, ap);
  int n = vsnprintf(0, 0, fmt, cp);
  va_end(cp);
  if (n < 0) return 0;
  char *s = spc_malloc((size_t)n + 1);
  if (s) vsnprintf(s, (size_t)n + 1, fmt, ap);
  return s;
}

char *spc_mprintf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  char *s = vfmt(fmt, ap);
  va_end(ap);
  return s;
}

char *spc_strdup(const char *s) { return s ? spc_mprintf("%s", s) : 0; }

struct spc_sb {
  char *p;
  size_t n, cap;
  int err;
};

spc_sb *spc_sb_new(void) {
  spc_sb *b = spc_malloc(sizeof *b);
  if (b) memset(b, 0, sizeof *b);
  return b;
}

static int grow(spc_sb *b, size_t add) {
  if (!b || b->err) return 0;
  if (b->n + add + 1 <= b->cap) return 1;
  size_t cap = b->cap ? b->cap : 256;
  while (cap < b->n + add + 1) cap *= 2;
  char *p = spc_realloc(b->p, cap);
  if (!p) {
    b->err = SPC_NOMEM;
    return 0;
  }
  b->p = p;
  b->cap = cap;
  return 1;
}

void spc_sb_append(spc_sb *b, const char *s, int n) {
  if (n <= 0 || !grow(b, (size_t)n)) return;
  memcpy(b->p + b->n, s, (size_t)n);
  b->n += (size_t)n;
  b->p[b->n] = 0;
}

void spc_sb_appendall(spc_sb *b, const char *s) {
  if (s) spc_sb_append(b, s, (int)strlen(s));
}

void spc_sb_appendf(spc_sb *b, const char *fmt, ...) {
  if (!b || b->err) return;
  va_list ap;
  va_start(ap, fmt);
  char *s = vfmt(fmt, ap);
  va_end(ap);
  if (!s) {
    b->err = SPC_NOMEM;
    return;
  }
  spc_sb_appendall(b, s);
  spc_free(s);
}

void spc_sb_appendchar(spc_sb *b, int n, char ch) {
  if (n <= 0 || !grow(b, (size_t)n)) return;
  memset(b->p + b->n, ch, (size_t)n);
  b->n += (size_t)n;
  b->p[b->n] = 0;
}

int spc_sb_errcode(spc_sb *b) { return b ? b->err : SPC_NOMEM; }

int spc_sb_len(spc_sb *b) { return b ? (int)b->n : 0; }

const char *spc_sb_value(spc_sb *b) { return b && !b->err ? b->p : 0; }

void spc_sb_reset(spc_sb *b) {
  if (!b) return;
  b->n = 0;
  if (b->p) b->p[0] = 0;
}

char *spc_sb_finish(spc_sb *b) {
  if (!b) return 0;
  char *p = b->err ? 0 : b->p;
  if (b->err) spc_free(b->p);
  else if (!p && (p = spc_malloc(1))) p[0] = 0;
  spc_free(b);
  return p;
}

void spc_init(spc *c, const spc_dialect *d, const spc_mapping *m) {
  memset(c, 0, sizeof *c);
  c->d = d;
  c->m = m;
}

void spc_clear(spc *c) {
  for (int i = 0; i < c->np; i++) spc_free(c->params[i]);
  spc_free(c->params);
  spc_free(c->paramn);
  for (int i = 0; i < c->nvn; i++) spc_free(c->vn[i]);
  spc_free(c->vn);
  for (int i = 0; i < c->ntmp; i++) spc_free(c->tmp[i]);
  spc_free(c->tmp);
  spc_free(c->from);
  spc_free(c->named);
  spc_free(c->deferr);
  spc_free(c->err);
  spc_free(c->gfree);
  spc_free(c->gfreen);
  spc_free(c->alias);
  c->alias = 0, c->nalias = 0;
  spc_free(c->vp);
  c->vp = 0, c->nvp = 0;
  c->params = 0, c->paramn = 0, c->np = 0, c->vn = 0, c->nvn = 0, c->tmp = 0, c->ntmp = 0;
  c->from = c->named = 0, c->deferr = 0, c->err = 0, c->gfree = 0, c->gfreen = 0;
}

int spc_oom(spc *c) {
  if (!c->rc) c->rc = SPC_NOMEM;
  return 0;
}

int spc_error(spc *c, char *msg) {
  if (c->rc) {
    spc_free(msg);
    return 0;
  }
  c->err = msg;
  c->rc = msg ? SPC_ERROR : SPC_NOMEM;
  return 0;
}

char *spc_fin(spc *c, spc_sb *b) {
  if (spc_sb_errcode(b)) spc_oom(c);
  char *s = spc_sb_finish(b);
  if (!s) spc_oom(c);
  return s;
}

int spc_param(spc *c, const char *v, int n) {
  if (c->rc) return 0;
  char **np = spc_realloc(c->params, sizeof *np * (size_t)(c->np + 1));
  if (np) c->params = np;
  int *nn = np ? spc_realloc(c->paramn, sizeof *nn * (size_t)(c->np + 1)) : 0;
  if (nn) c->paramn = nn;
  char *s = nn ? spc_malloc((size_t)n + 1) : 0;
  if (!s) return spc_oom(c);
  memcpy(s, v, (size_t)n);
  s[n] = 0;
  c->params[c->np] = s;
  c->paramn[c->np] = n;
  return ++c->np;
}

int spc_var_named(spc *c, char sig, const char *name) {
  for (int i = 0; i < c->nvn; i++)
    if (c->vn[i][0] == sig && !strcmp(c->vn[i] + 1, name)) return i;
  char **nv = spc_realloc(c->vn, sizeof *nv * (size_t)(c->nvn + 1));
  if (!nv) return spc_oom(c), -1;
  c->vn = nv;
  if (!(nv[c->nvn] = spc_mprintf("%c%s", sig, name))) return spc_oom(c), -1;
  return c->nvn++;
}

int spc_var_id(spc *c, const sp_node *n) {
  if (n->type == SP_N_BNODE) return spc_var_named(c, '_', n->s);
  const char *s = n->s;
  if (s[0] != '.') return spc_var_named(c, '?', s);
  if (s[1] == '_') return spc_var_named(c, '_', s + 2);
  if (s[1] == 'p') {
    char b[32];
    snprintf(b, sizeof b, "~%s", s + 2);
    return spc_var_named(c, c->owl ? '?' : '_', b);
  }
  return spc_var_named(c, '#', s + 1);
}

int spc_var_synthetic(spc *c) {
  char b[24];
  snprintf(b, sizeof b, "%d", c->nvn);
  return spc_var_named(c, '#', b);
}

const char *spc_var_name(spc *c, int id) { return id >= 0 && id < c->nvn ? c->vn[id] : 0; }

int spc_is_const(const sp_node *n) { return n && (n->type == SP_N_IRI || n->type == SP_N_LIT); }

int spc_has_call(const sp_node *n, int what) {
  if (!n) return 0;
  if (what == 0 && n->type == SP_N_CALL &&
      (n->op == SP_F_BNODE || n->op == SP_F_RAND || n->op == SP_F_UUID || n->op == SP_F_STRUUID))
    return 1;
  if (what == 1 && n->type == SP_N_AGG) return 1;
  if (what == 2 && (n->type == SP_N_EXISTS || n->type == SP_N_NOTEXISTS)) return 1;
  if (n->type == SP_N_EXISTS || n->type == SP_N_NOTEXISTS) return 0;
  for (int i = 0; i < n->nkids; i++)
    if (spc_has_call(n->kids[i], what)) return 1;
  return 0;
}

int spc_alias_add(spc *c, const char *fn, const sp_node *const *a, int na, int var) {
  if (na < 1 || na > 3) return 1;
  spc_alias *n = spc_realloc(c->alias, sizeof *n * (size_t)(c->nalias + 1));
  if (!n) return spc_oom(c);
  c->alias = n;
  spc_alias *x = &n[c->nalias++];
  memset(x, 0, sizeof *x);
  x->fn = fn, x->na = na, x->var = var;
  for (int i = 0; i < na; i++) x->a[i] = a[i];
  return 1;
}

static const char *nz(const char *s) { return s ? s : ""; }

static int same_arg(spc *c, const sp_node *a, const sp_node *b) {
  if (a->type == SP_N_VAR && b->type == SP_N_VAR) return spc_var_id(c, a) == spc_var_id(c, b);
  if (a->type != b->type || (a->type != SP_N_IRI && a->type != SP_N_LIT)) return 0;
  return !strcmp(nz(a->s), nz(b->s)) && !strcmp(nz(a->lang), nz(b->lang)) && !strcmp(nz(a->dt), nz(b->dt));
}

int spc_alias_find(spc *c, const sp_node *call, const spc_scope *s, int *maybe) {
  int hit = -1;
  for (int i = 0; i < c->nalias; i++) {
    const spc_alias *x = &c->alias[i];
    if (x->na != call->nkids || strcmp(x->fn, nz(call->s)) || spc_scope_form(s, x->var, 0) != 1) continue;
    int ok = 1;
    for (int k = 0; k < x->na && ok; k++) ok = same_arg(c, x->a[k], call->kids[k]);
    if (!ok) continue;
    if (!spc_scope_maybe(s, x->var)) return *maybe = 0, x->var;
    if (hit < 0) hit = x->var;
  }
  if (hit >= 0) *maybe = 1;
  return hit;
}

int spc_tmp_own(spc *c, void *p) {
  void **nt = p ? spc_realloc(c->tmp, sizeof *nt * (size_t)(c->ntmp + 1)) : 0;
  if (!nt) {
    spc_free(p);
    return spc_oom(c);
  }
  c->tmp = nt;
  nt[c->ntmp++] = p;
  return 1;
}

sp_node *spc_tmp_node(spc *c, int type, int nkids, const char *label) {
  size_t ln = label ? strlen(label) + 1 : 0;
  sp_node *n = spc_malloc(sizeof *n + sizeof(sp_node *) * (size_t)nkids + ln);
  if (!n) return spc_oom(c), (sp_node *)0;
  if (!spc_tmp_own(c, n)) return 0;
  memset(n, 0, sizeof *n);
  n->type = type;
  n->offset = n->limit = -1;
  n->kids = (sp_node **)(n + 1);
  n->nkids = nkids;
  if (label) {
    n->s = (char *)(n->kids + nkids);
    memcpy(n->s, label, ln);
    n->sn = (int)ln - 1;
  }
  return n;
}

void spc_lit(spc_sb *b, const char *v) {
  spc_sb_appendchar(b, 1, '\'');
  for (; *v; v++) {
    if (*v == '\'') spc_sb_appendchar(b, 1, '\'');
    spc_sb_appendchar(b, 1, *v);
  }
  spc_sb_appendchar(b, 1, '\'');
}

void spc_fresh(spc *c, char *buf, size_t n, char pre) { snprintf(buf, n, "%c%d", pre, ++c->al); }

void spc_sep(spc_sb *b, int *first) {
  if (!*first) spc_sb_appendall(b, ", ");
  *first = 0;
}
