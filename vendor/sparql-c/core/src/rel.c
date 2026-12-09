#include "spc.h"

#include <string.h>

spc_rel *spc_rel_new(spc *c) {
  spc_rel *r = spc_malloc(sizeof *r);
  if (!r) {
    spc_oom(c);
    return 0;
  }
  memset(r, 0, sizeof *r);
  return r;
}

void spc_rel_free(spc_rel *r) {
  if (!r) return;
  spc_free(r->sql);
  spc_free(r->v);
  spc_free(r->m);
  spc_free(r);
}

int spc_rel_find(const spc_rel *r, int id) {
  for (int i = 0; i < r->nv; i++)
    if (r->v[i] == id) return i;
  return -1;
}

int spc_rel_add(spc *c, spc_rel *r, int id, int maybe) {
  int *nv = spc_realloc(r->v, sizeof *nv * (size_t)(r->nv + 1));
  if (nv) r->v = nv;
  unsigned char *nm = nv ? spc_realloc(r->m, (size_t)(r->nv + 1)) : 0;
  if (!nm) return spc_oom(c);
  r->m = nm;
  r->v[r->nv] = id;
  r->m[r->nv++] = (unsigned char)maybe;
  return 1;
}

spc_rel *spc_rel_done(spc *c, spc_rel *r, spc_sb *b) {
  if (spc_sb_errcode(b)) spc_oom(c);
  char *s = spc_fin(c, b);
  if (c->rc || !s) {
    if (!s) spc_oom(c);
    spc_free(s);
    spc_rel_free(r);
    return 0;
  }
  spc_free(r->sql);
  r->sql = s;
  return r;
}

char *spc_col(spc *c, const char *al, int id, int slot) {
  char *s = al ? spc_mprintf("%s.v%d%s", al, id, c->d->sfx[slot]) : spc_mprintf("v%d%s", id, c->d->sfx[slot]);
  if (!s) spc_oom(c);
  return s;
}

void spc_var_cols(spc *c, spc_sb *b, const char *al, int id, const char *pre, int as) {
  for (int k = 0; k < c->d->nslots; k++) {
    if (k) spc_sb_appendall(b, ", ");
    if (al) spc_sb_appendf(b, "%s.", al);
    spc_sb_appendf(b, "%sv%d%s", pre ? pre : "", id, c->d->sfx[k]);
    if (as) spc_sb_appendf(b, " AS v%d%s", id, c->d->sfx[k]);
  }
}

void spc_null_cols(spc *c, spc_sb *b, int id) {
  for (int k = 0; k < c->d->nslots; k++) spc_sb_appendf(b, "%s%s AS v%d%s", k ? ", " : "", c->d->null_slot[k], id, c->d->sfx[k]);
}

void spc_rel_cols(spc *c, spc_sb *b, const spc_rel *r, const char *al, int rn, int *first) {
  if (r->g) spc_sep(b, first), spc_sb_appendf(b, "%s.gv_ AS gv_", al);
  if (rn && r->rn) spc_sep(b, first), spc_sb_appendf(b, "%s.rn_ AS rn_", al);
  for (int i = 0; i < r->nv; i++) spc_sep(b, first), spc_var_cols(c, b, al, r->v[i], 0, 1);
}

void spc_no_cols(spc_sb *b, int first) {
  if (first) spc_sb_appendall(b, "1 AS u_");
}

void spc_scope_free(spc_scope *s) {
  for (int i = 0; s->x && i < s->n * 2; i++) spc_free(s->x[i]);
  spc_free(s->id);
  spc_free(s->m);
  spc_free(s->x);
  spc_free(s->rn);
  spc_free(s->gv);
  memset(s, 0, sizeof *s);
}

int spc_scope_put(spc *c, spc_scope *s, int id, char **slots, int maybe) {
  int ns = c->d->nslots;
  int *ni = spc_realloc(s->id, sizeof *ni * (size_t)(s->n + 1));
  if (ni) s->id = ni;
  unsigned char *nm = ni ? spc_realloc(s->m, (size_t)(s->n + 1)) : 0;
  if (nm) s->m = nm;
  char **nx = nm ? spc_realloc(s->x, sizeof *nx * (size_t)(s->n + 1) * 2) : 0;
  if (nx) s->x = nx;
  int ok = nx != 0;
  for (int k = 0; k < ns; k++) ok &= slots[k] != 0;
  if (!ok) {
    for (int k = 0; k < ns; k++) spc_free(slots[k]);
    return spc_oom(c);
  }
  s->id[s->n] = id;
  s->m[s->n] = (unsigned char)(maybe != 0);
  s->x[s->n * 2] = slots[0];
  s->x[s->n * 2 + 1] = ns > 1 ? slots[1] : 0;
  s->n++;
  return 1;
}

int spc_scope_rel(spc *c, spc_scope *s, const spc_rel *r, const char *al) {
  memset(s, 0, sizeof *s);
  for (int i = 0; i < r->nv; i++) {
    char *x[2] = {spc_col(c, al, r->v[i], 0), c->d->nslots > 1 ? spc_col(c, al, r->v[i], 1) : 0};
    if (!spc_scope_put(c, s, r->v[i], x, r->m[i])) return 0;
  }
  if (r->rn && !(s->rn = spc_mprintf("%s.rn_", al))) return spc_oom(c);
  if (r->g && !(s->gv = spc_mprintf("%s.gv_", al))) return spc_oom(c);
  return 1;
}

const char *spc_scope_slot(const spc_scope *s, int id, int slot) {
  for (int i = 0; i < s->n; i++)
    if (s->id[i] == id) return s->x[i * 2 + slot];
  return 0;
}

int spc_scope_maybe(const spc_scope *s, int id) {
  for (int i = 0; i < s->n; i++)
    if (s->id[i] == id) return s->m[i];
  return 1;
}

int spc_var_slots(spc *c, const spc_scope *s, int id, char **out) {
  int ns = c->d->nslots;
  const char *k[2] = {spc_scope_slot(s, id, 0), ns > 1 ? spc_scope_slot(s, id, 1) : 0}, *o[2] = {0, 0};
  for (spc_ex *e = c->ex; e && !o[0]; e = e->up) o[0] = spc_scope_slot(e->s, id, 0), o[1] = ns > 1 ? spc_scope_slot(e->s, id, 1) : 0;
  out[0] = out[1] = 0;
  if (!k[0] && !o[0]) return 0;
  for (int i = 0; i < ns; i++) {
    if (o[0] && k[0]) out[i] = spc_mprintf("coalesce(%s, %s)", o[i], k[i]);
    else out[i] = spc_mprintf("%s", o[0] ? o[i] : k[i]);
    if (!out[i]) spc_oom(c);
  }
  return !c->rc;
}

void spc_var_slots_free(spc *c, char **out) {
  for (int i = 0; i < c->d->nslots; i++) spc_free(out[i]);
}
