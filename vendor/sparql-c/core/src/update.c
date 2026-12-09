#include "spc.h"

#include <stdio.h>
#include <string.h>

static void tterm(spc *c, spc_sb *b, const sp_node *n, const spc_rel *sol, const char *bnpfx) {
  int ns = c->d->nslots;
  if (n->type == SP_N_VAR) {
    int id = spc_var_id(c, n);
    if (sol && id >= 0 && spc_rel_find(sol, id) >= 0) spc_var_cols(c, b, "sol", id, 0, 0);
    else
      for (int k = 0; k < ns; k++) spc_sb_appendf(b, "%s%s", k ? ", " : "", c->d->null_slot[k]);
    return;
  }
  if (n->type == SP_N_BNODE) {
    char *l = spc_mprintf("%s%s", bnpfx ? bnpfx : "", n->s);
    if (!l) {
      spc_oom(c);
      return;
    }
    c->d->bnode_slots(c, b, "sol._rn", l);
    spc_free(l);
    return;
  }
  c->d->const_slots(c, b, n);
}

static void walk(spc *c, spc_sb *b, const sp_node *q, const sp_node *g, const spc_rel *sol, const char *solsrc, const char *bnpfx, int *n) {
  static const char *const pos[] = {"g", "s", "p", "o"};
  for (int i = 0; i < q->nkids && !c->rc; i++) {
    const sp_node *k = q->kids[i];
    if (k->type == SP_N_GRAPH) {
      walk(c, b, k->kids[1], k->kids[0], sol, solsrc, bnpfx, n);
      continue;
    }
    if (k->type != SP_N_TRIPLE) continue;
    spc_sb_appendall(b, (*n)++ ? " UNION ALL SELECT " : "SELECT ");
    for (int p = 0; p < 4; p++) {
      spc_sb *t = spc_sb_new();
      if (p == 0 && !g) spc_sb_appendall(t, c->m->gdefault);
      else tterm(c, t, p ? k->kids[p - 1] : g, sol, bnpfx);
      char *x = spc_fin(c, t);
      if (!x) return;
      if (p) spc_sb_appendall(b, ", ");
      if (c->d->nslots == 1) spc_sb_appendf(b, "%s AS %s", x, pos[p]);
      else {
        char *comma = strstr(x, ", ");
        if (comma) *comma = 0;
        spc_sb_appendf(b, "%s AS %s%s, %s AS %s%s", x, pos[p], c->d->sfx[0], comma ? comma + 2 : "NULL", pos[p], c->d->sfx[1]);
      }
      spc_free(x);
    }
    if (solsrc) spc_sb_appendf(b, " FROM %s sol", solsrc);
    else spc_sb_appendall(b, " FROM (SELECT 1 AS _rn) sol");
  }
}

char *spc_template_sql(spc *c, const sp_node *quads, const sp_node *g, const spc_rel *sol, const char *solsrc, const char *bnpfx) {
  if (!quads) return 0;
  spc_sb *b = spc_sb_new();
  int n = 0;
  walk(c, b, quads, g, sol, solsrc, bnpfx, &n);
  char *s = spc_fin(c, b);
  if (!n || c->rc) {
    spc_free(s);
    return 0;
  }
  return s;
}
