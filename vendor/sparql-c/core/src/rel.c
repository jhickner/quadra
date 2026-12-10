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
  spc_free(r->f);
  spc_free(r);
}

int spc_rel_find(const spc_rel *r, int id) {
  for (int i = 0; i < r->nv; i++)
    if (r->v[i] == id) return i;
  return -1;
}

int spc_rel_add(spc *c, spc_rel *r, int id, int maybe) { return spc_rel_addf(c, r, id, maybe, 0); }

int spc_rel_addf(spc *c, spc_rel *r, int id, int maybe, int form) {
  int *nv = spc_realloc(r->v, sizeof *nv * (size_t)(r->nv + 1));
  if (nv) r->v = nv;
  unsigned char *nm = nv ? spc_realloc(r->m, (size_t)(r->nv + 1)) : 0;
  if (nm) r->m = nm;
  unsigned char *nf = nm ? spc_realloc(r->f, (size_t)(r->nv + 1)) : 0;
  if (!nf) return spc_oom(c);
  r->f = nf;
  r->v[r->nv] = id;
  r->f[r->nv] = (unsigned char)form;
  r->m[r->nv++] = (unsigned char)maybe;
  return 1;
}

int spc_rel_form(const spc_rel *r, int id) {
  int i = spc_rel_find(r, id);
  return i >= 0 && r->f ? r->f[i] : 0;
}

spc_rel *spc_rel_ids(spc *c, spc_rel *r, const spc_rel *shared) {
  if (!r) return 0;
  int any = 0;
  for (int i = 0; i < r->nv; i++)
    if (r->f[i] && (!shared || spc_rel_find(shared, r->v[i]) >= 0)) any = 1;
  if (!any || !c->d->to_id) return r;
  spc_sb *b = spc_sb_new();
  spc_sb_appendall(b, "SELECT ");
  int first = 1;
  if (r->g) spc_sep(b, &first), spc_sb_appendall(b, "x.gv_ AS gv_");
  if (r->rn) spc_sep(b, &first), spc_sb_appendall(b, "x.rn_ AS rn_");
  for (int i = 0; i < r->nv; i++) {
    spc_sep(b, &first);
    if (r->f[i] && (!shared || spc_rel_find(shared, r->v[i]) >= 0)) {
      char *col = spc_col(c, "x", r->v[i], 0);
      if (col) c->d->to_id(c, b, col, r->f[i]);
      spc_free(col);
      spc_sb_appendf(b, " AS v%d", r->v[i]);
      r->f[i] = 0;
    } else {
      spc_var_cols(c, b, "x", r->v[i], 0, 1);
    }
  }
  spc_no_cols(b, first);
  spc_sb_appendf(b, " FROM (%s) AS x", r->sql);
  return spc_rel_done(c, r, b);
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
  for (int i = 0; s->nx && i < s->n; i++) spc_free(s->nx[i]);
  spc_free(s->id);
  spc_free(s->m);
  spc_free(s->f);
  spc_free(s->x);
  spc_free(s->nx);
  spc_free(s->rn);
  spc_free(s->gv);
  memset(s, 0, sizeof *s);
}

int spc_scope_put(spc *c, spc_scope *s, int id, char **slots, int maybe) { return spc_scope_putf(c, s, id, slots, maybe, 0, 0); }

int spc_scope_putf(spc *c, spc_scope *s, int id, char **slots, int maybe, int form, const char *nat) {
  int ns = c->d->nslots;
  char *nc = 0;
  if (form && nat && c->d->to_id) {
    spc_sb *t = spc_sb_new();
    c->d->to_id(c, t, nat, form);
    spc_free(slots[0]);
    slots[0] = spc_fin(c, t);
    nc = spc_mprintf("%s", nat);
  } else form = 0;
  int *ni = spc_realloc(s->id, sizeof *ni * (size_t)(s->n + 1));
  if (ni) s->id = ni;
  unsigned char *nm = ni ? spc_realloc(s->m, (size_t)(s->n + 1)) : 0;
  if (nm) s->m = nm;
  unsigned char *nf = nm ? spc_realloc(s->f, (size_t)(s->n + 1)) : 0;
  if (nf) s->f = nf;
  char **nx = nf ? spc_realloc(s->x, sizeof *nx * (size_t)(s->n + 1) * 2) : 0;
  if (nx) s->x = nx;
  char **nn = nx ? spc_realloc(s->nx, sizeof *nn * (size_t)(s->n + 1)) : 0;
  if (nn) s->nx = nn;
  int ok = nn != 0 && (!form || nc);
  for (int k = 0; k < ns; k++) ok &= slots[k] != 0;
  if (!ok) {
    for (int k = 0; k < ns; k++) spc_free(slots[k]);
    spc_free(nc);
    return spc_oom(c);
  }
  s->id[s->n] = id;
  s->f[s->n] = (unsigned char)form;
  s->nx[s->n] = nc;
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
    int f = r->f ? r->f[i] : 0;
    char *nat = f ? spc_col(c, al, r->v[i], 0) : 0;
    int ok = spc_scope_putf(c, s, r->v[i], x, r->m[i], f, nat);
    spc_free(nat);
    if (!ok) return 0;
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

int spc_scope_form(const spc_scope *s, int id, const char **nat) {
  for (int i = 0; i < s->n; i++)
    if (s->id[i] == id) {
      if (nat) *nat = s->nx[i];
      return s->f[i];
    }
  return 0;
}

void spc_xj_init(spc *c, spc_xj *x) {
  memset(x, 0, sizeof *x);
  x->b = spc_sb_new();
  x->u = ++c->al;
}

char *spc_xj_fin(spc *c, spc_xj *x) {
  spc_free(x->ids);
  spc_free(x->dt);
  char *s = spc_fin(c, x->b);
  memset(x, 0, sizeof *x);
  return s;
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
