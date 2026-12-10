#ifndef SPC_H
#define SPC_H

#include <stddef.h>

#include "sparql.h"

enum { SPC_OK = 0, SPC_ERROR = 1, SPC_NOMEM = 7 };

void spc_set_alloc(const sp_alloc *a);
void *spc_malloc(size_t n);
void *spc_realloc(void *p, size_t n);
void spc_free(void *p);
char *spc_mprintf(const char *fmt, ...);
char *spc_strdup(const char *s);

typedef struct spc_sb spc_sb;
spc_sb *spc_sb_new(void);
void spc_sb_append(spc_sb *b, const char *s, int n);
void spc_sb_appendall(spc_sb *b, const char *s);
void spc_sb_appendf(spc_sb *b, const char *fmt, ...);
void spc_sb_appendchar(spc_sb *b, int n, char ch);
int spc_sb_errcode(spc_sb *b);
int spc_sb_len(spc_sb *b);
const char *spc_sb_value(spc_sb *b);
void spc_sb_reset(spc_sb *b);
char *spc_sb_finish(spc_sb *b);

typedef struct {
  char *sql;
  int *v;
  unsigned char *m, *f;
  int nv;
  int g, rn, kj;
} spc_rel;

typedef struct {
  spc_sb *b;
  int u, n;
  int *ids;
  unsigned char *dt;
} spc_xj;

typedef struct {
  int n;
  int *id;
  unsigned char *m, *f;
  char **x, **nx;
  char *rn, *gv;
  spc_xj *xj;
} spc_scope;

typedef struct spc spc;
typedef struct spc_ex spc_ex;

typedef struct {
  const sp_node *bgp, *tab;
} spc_vpair;

typedef struct {
  const char *fn;
  const sp_node *a[3];
  int na, var;
} spc_alias;

struct spc_ex {
  const spc_scope *s;
  spc_ex *up;
  spc_sb *cte;
  char **src;
  int nsrc;
};

enum { SPC_SQLITE = 1, SPC_PG = 2 };

typedef struct {
  const char *name;
  int flavor;
  int nslots;
  const char *sfx[2];
  const char *t, *f;
  const char *null_slot[2];
  void (*expr)(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s);
  void (*cond)(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s);
  void (*term)(spc *c, spc_sb *b, const char *const *slots);
  void (*slot_of)(spc *c, spc_sb *b, const char *term, int slot);
  int (*const_slots)(spc *c, spc_sb *b, const sp_node *t);
  void (*graph_slots)(spc *c, spc_sb *b, const char *gv, int id);
  void (*graph_match)(spc *c, spc_sb *b, const char *const *slots, const char *gv);
  void (*bnode_slots)(spc *c, spc_sb *b, const char *rn, const char *label);
  void (*bool_term)(spc *c, spc_sb *b, const char *cond);
  void (*agg)(spc *c, spc_sb *b, const sp_node *agg, const spc_scope *s, const spc_rel *r, const char *G, const char *filt,
              int graphwise);
  void (*sample)(spc *c, spc_sb *b, const char *const *slots, const char *filt);
  void (*order_key)(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s, int desc);
  void (*order_key_slots)(spc *c, spc_sb *b, const char *const *slots);
  void (*corr)(spc *c, spc_sb *w, int id, const char *const *inner, const char *const *outer, int maybe, int site);
  void (*construct_valid)(spc *c, spc_sb *b);
  void (*limit)(spc *c, spc_sb *b, long long limit, long long offset);
  int (*val)(spc *c, spc_sb *b, const sp_node *e, const spc_scope *s);
  int (*agg_form)(spc *c, const sp_node *agg);
  int (*sample_val)(spc *c, spc_sb *b, const char *col, int form, const char *filt);
  void (*to_id)(spc *c, spc_sb *b, const char *col, int form);
} spc_dialect;

typedef struct {
  const char *name;
  const char *gdefault;
  int read_only;
  spc_rel *(*bgp)(spc *c, const sp_node *bgp, const sp_node *g);
  void (*names)(spc *c, spc_sb *b, const sp_node *g);
  void (*pairs)(spc *c, spc_sb *b, const sp_node *p, const sp_node *ss, const sp_node *so, const sp_node *g);
  void (*nodes)(spc *c, spc_sb *b, const sp_node *g);
  void (*nps)(spc *c, spc_sb *b, sp_node **iris, int n, const sp_node *ss, const sp_node *so, const sp_node *g, int inv);
  int (*closure)(spc *c, spc_sb *b, const sp_node *p, const sp_node *ss, const sp_node *so, const sp_node *g, int zero);
  int (*path_check)(spc *c, const sp_node *s, const sp_node *p, const sp_node *o);
  int (*path_const)(spc *c, spc_sb *b, const sp_node *n, const char *col);
  char *(*join_subst)(spc *c, const char *sql, const spc_rel *a, const char *jn);
  int (*bgp_vars)(spc *c, const sp_node *bgp);
  void (*describe)(spc *c, spc_sb *b, const char *sol, const spc_rel *r, const int *ids, int nids, const sp_node *list);
} spc_mapping;

typedef struct {
  const sp_node *target;
  const sp_node **f;
  int n, used;
} spc_push;

struct spc {
  const spc_dialect *d;
  const spc_mapping *m;
  void *mctx, *dctx, *host;
  int rc;
  char *err;
  char **params;
  int *paramn;
  int np;
  char **vn;
  int nvn;
  int sites, wraps, al, nfresh;
  const sp_node **from, **named;
  int nfrom, nnamed;
  spc_ex *ex;
  const sp_node *curg;
  char *deferr;
  int rep;
  int nokj;
  spc_push push;
  int strict_exists;
  int owl;
  long long seed;
  int now;
  void **tmp;
  int ntmp;
  const sp_node **gfree;
  int *gfreen;
  int ngfree;
  const sp_query *q;
  spc_alias *alias;
  int nalias;
  spc_vpair *vp;
  int nvp;
};

typedef struct {
  char *sql;
  int form;
  int *ids;
  int nids;
  unsigned char *forms;
} spc_plan;

void spc_init(spc *c, const spc_dialect *d, const spc_mapping *m);
void spc_clear(spc *c);
int spc_oom(spc *c);
int spc_error(spc *c, char *msg);
char *spc_fin(spc *c, spc_sb *b);
int spc_param(spc *c, const char *v, int n);
int spc_var_id(spc *c, const sp_node *n);
int spc_var_named(spc *c, char sig, const char *name);
int spc_var_synthetic(spc *c);
const char *spc_var_name(spc *c, int id);
int spc_is_const(const sp_node *n);
int spc_has_call(const sp_node *n, int what);
int spc_alias_add(spc *c, const char *fn, const sp_node *const *a, int na, int var);
int spc_alias_find(spc *c, const sp_node *call, const spc_scope *s, int *maybe);
sp_node *spc_tmp_node(spc *c, int type, int nkids, const char *label);
int spc_tmp_own(spc *c, void *p);
void spc_lit(spc_sb *b, const char *v);
void spc_fresh(spc *c, char *buf, size_t n, char pre);
void spc_sep(spc_sb *b, int *first);

spc_rel *spc_rel_new(spc *c);
void spc_rel_free(spc_rel *r);
int spc_rel_find(const spc_rel *r, int id);
int spc_rel_add(spc *c, spc_rel *r, int id, int maybe);
int spc_rel_addf(spc *c, spc_rel *r, int id, int maybe, int form);
int spc_rel_form(const spc_rel *r, int id);
spc_rel *spc_rel_ids(spc *c, spc_rel *r, const spc_rel *shared);
spc_rel *spc_rel_done(spc *c, spc_rel *r, spc_sb *b);
void spc_rel_cols(spc *c, spc_sb *b, const spc_rel *r, const char *al, int rn, int *first);
void spc_var_cols(spc *c, spc_sb *b, const char *al, int id, const char *pre, int as);
void spc_null_cols(spc *c, spc_sb *b, int id);
void spc_no_cols(spc_sb *b, int first);
char *spc_col(spc *c, const char *al, int id, int slot);

void spc_scope_free(spc_scope *s);
int spc_scope_put(spc *c, spc_scope *s, int id, char **slots, int maybe);
int spc_scope_putf(spc *c, spc_scope *s, int id, char **slots, int maybe, int form, const char *nat);
int spc_scope_form(const spc_scope *s, int id, const char **nat);
void spc_xj_init(spc *c, spc_xj *x);
char *spc_xj_fin(spc *c, spc_xj *x);
int spc_scope_rel(spc *c, spc_scope *s, const spc_rel *r, const char *al);
const char *spc_scope_slot(const spc_scope *s, int id, int slot);
int spc_scope_maybe(const spc_scope *s, int id);
int spc_var_slots(spc *c, const spc_scope *s, int id, char **out);
void spc_var_slots_free(spc *c, char **out);

spc_rel *spc_unit(spc *c, const sp_node *g);
spc_rel *spc_graft(spc *c, spc_rel *r, const sp_node *g);
spc_rel *spc_with_rn(spc *c, spc_rel *r);
spc_rel *spc_join(spc *c, spc_rel *a, spc_rel *b, int left, const sp_node *const *fx, int nfx);
spc_rel *spc_union(spc *c, spc_rel *a, spc_rel *b);
spc_rel *spc_filter(spc *c, spc_rel *a, const sp_node *const *fx, int nfx);
spc_rel *spc_compile(spc *c, const sp_node *x, const sp_node *g);
void spc_exists(spc *c, spc_sb *b, const sp_node *n, const spc_scope *s);
void spc_src_ref(spc *c, spc_sb *b, char *sql);
void spc_conds(spc *c, spc_sb *b, const sp_node *const *x, int nx, const spc_scope *s);
void spc_corr(spc *c, spc_sb *w, int id, const char *const *inner, int site);
int spc_outer_has(spc *c, const spc_scope *s, int id);
int spc_vals(spc *c, const sp_node *bgp, int id, int k, const sp_node **tab, int *col);

int spc_plan_query(spc *c, const sp_query *q, spc_plan *out);
char *spc_template_sql(spc *c, const sp_node *quads, const sp_node *g, const spc_rel *sol, const char *solsrc, const char *bnpfx);
void spc_plan_free(spc_plan *p);

#endif
