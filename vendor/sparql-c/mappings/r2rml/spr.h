#ifndef SPR_H
#define SPR_H

#include "spc.h"

#define SPR_K_HASHED ((long long)1 << 62)
#define SPR_K_LANG ((long long)1 << 61)

enum { SPR_TM_NONE, SPR_TM_CONST, SPR_TM_COLUMN, SPR_TM_TEMPLATE };
enum { SPR_TT_IRI = 1, SPR_TT_BNODE = 2, SPR_TT_LITERAL = 3 };

typedef struct {
  int kind, type;
  long long k;
  char *v;
} spr_tm;

typedef struct {
  char *src;
  spr_tm t[4];
} spr_assert;

enum {
  SPR_CONS_MEMBER = 10, SPR_CONS_DISJOINT, SPR_CONS_ROLES, SPR_CONS_DATA, SPR_CONS_RANGE, SPR_CONS_NOTHING, SPR_CONS_GEN,
  SPR_CONS_TWCHILD, SPR_CONS_TWCLASS, SPR_CONS_TWROLE
};
enum { SPR_CM_CLASS, SPR_CM_SUBJ, SPR_CM_OBJ, SPR_CM_DATA, SPR_CM_DATAQ };

typedef struct {
  int kind, inv;
  char *a, *b;
} spr_cons;

enum { SPR_D_CLASS = 1, SPR_D_OBJP = 2, SPR_D_DATAP = 4, SPR_D_ANNP = 8, SPR_D_DTYPE = 16 };

typedef struct {
  char *iri;
  int n;
  unsigned k;
} spr_decl;

typedef struct {
  char **k;
  unsigned *h;
  signed char *v;
  int n;
  char *ver;
} spr_ktcache;

typedef struct {
  long long k;
  const char *t;
  int tn;
  const char *v;
  int vn;
} spr_term;

typedef struct {
  int n, ncols;
  char **cell;
  int *type;
} spr_rows;

enum { SPR_NULL = 0, SPR_INT = 1, SPR_FLOAT = 2, SPR_TEXT = 3, SPR_BLOB = 4 };

typedef struct {
  void *conn;
  void *db;
  const char *(*type_name)(void *conn, long long k, int *tn);
  int (*type_note)(void *conn, long long k, const char *t, int tn);
  int (*owl_canon)(const spr_term *t, spr_term *out, char **own);
  int (*owl_dt_find)(const char *iri, int n);
  int (*owl_member)(const spr_term *t, int dt);
  int (*rows)(void *db, const char *sql, int maxrows, spr_rows *out);
  int (*decl_int)(void *db, const char *sql);
  char *(*iri_safe)(const char *s, int n, int *outn);
} spr_host;

typedef struct {
  const char *triples;
  const char *base;
  const spr_assert *a;
  int na;
  int owl2ql;
  const spr_cons *cons;
  int ncons;
  int all_graphs;
  const spr_decl *decl;
  int ndecl;
  int strict;
  spr_ktcache *ktc;
  const char *ver;
  int drop;
  const spr_host *host;
} spr_env;

typedef struct spr spr;

extern const spc_mapping spr_mapping;

spr *spr_new(spc *c, const spr_env *env);
void spr_free(spr *m);
int spr_datadep(const spr *m);
int spr_kjused(const spr *m);
char *spr_consistency_sql(spr *m);
void spr_rows_free(spr_rows *r);
void spr_ktcache_clear(spr_ktcache *k);
char *spr_tm_key_sql(const spr_tm *t);
char *spr_tm_value_sql(const spr_tm *t, const char *base);
char *spr_tpl_part(const char *s, int sn, const char *spec, int want, int *outn, char *(*iri_safe)(const char *, int, int *));
int spr_tpl_int(const char *d, int dn, long long *v);

#endif
