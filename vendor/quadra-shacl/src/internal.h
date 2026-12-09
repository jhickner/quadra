#ifndef QSHACL_INTERNAL_H
#define QSHACL_INTERNAL_H

#include <stddef.h>

#include "quadra_shacl.h"

#define QI static

#define NS_SH "http://www.w3.org/ns/shacl#"
#define NS_RDF "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
#define NS_RDFS "http://www.w3.org/2000/01/rdf-schema#"
#define NS_XSD "http://www.w3.org/2001/XMLSchema#"

typedef struct qa_blk qa_blk;
typedef struct {
  qa_blk *head;
} qarena;

QI void *qa_alloc(qarena *a, size_t n);
QI char *qa_dupn(qarena *a, const char *s, size_t n);
QI char *qa_dup(qarena *a, const char *s);
QI int *qa_ints(qarena *a, const int *src, int n);
QI void qa_free(qarena *a);

typedef struct {
  char *p;
  size_t n, cap;
} sbuf;

QI void sb_putn(sbuf *b, const char *s, size_t n);
QI void sb_put(sbuf *b, const char *s);
QI void sb_putc(sbuf *b, char c);
QI void sb_printf(sbuf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
QI void sb_sqlstr(sbuf *b, const char *s);
QI void sb_free(sbuf *b);
QI char *sb_arena(qarena *a, sbuf *b);
QI void *xmalloc(size_t n);
QI void *xrealloc(void *p, size_t n);

typedef struct {
  int *v;
  int n, cap;
} ivec;

QI void iv_push(ivec *v, int x);
QI void iv_free(ivec *v);

enum { TK_IRI = 1, TK_BNODE = 2, TK_LIT = 3 };

typedef struct {
  int kind;
  const char *lex, *dt, *lang;
} rterm;

typedef struct {
  int s, p, o;
} rtriple;

typedef struct {
  qarena a;
  rterm *t;
  int nt, ct;
  int *h;
  int hcap;
  rtriple *tr;
  int ntr, ctr;
  int *spo, *pos, *osp;
  int indexed;
  const char **blabels;
  int nblabels, cblabels;
} rdfg;

QI void rg_init(rdfg *g);
QI void rg_clear(rdfg *g);
QI int rg_term(rdfg *g, int kind, const char *lex, const char *dt, const char *lang);
QI int rg_find(const rdfg *g, int kind, const char *lex, const char *dt, const char *lang);
QI int rg_iri(const rdfg *g, const char *iri);
QI void rg_add(rdfg *g, int s, int p, int o);
QI void rg_index(rdfg *g);
QI int rg_parse(rdfg *g, const char *path, const char *text, size_t textn, const char *base, qshacl_err *err);
QI int rg_parse_nt_term(rdfg *g, const char *s, int *out);
QI void rg_match(const rdfg *g, int s, int p, int o, ivec *out);
QI void rg_objs(const rdfg *g, int s, int p, ivec *out);
QI void rg_subjs(const rdfg *g, int p, int o, ivec *out);
QI int rg_obj(const rdfg *g, int s, int p);
QI void rg_list(const rdfg *g, int head, ivec *out);
QI int rg_instance(const rdfg *g, int node, int cls);
QI void rg_nt_buf(sbuf *b, const rdfg *g, int id);
QI int rg_bool(const rdfg *g, int s, int p, int dflt);
QI int rg_intval(const rdfg *g, int s, int p, long long *out);
QI int rg_blank_index(const rdfg *g, const char *label);

typedef struct qpath qpath;
enum { P_PRED = 1, P_INV, P_SEQ, P_ALT, P_ZOM, P_OOM, P_ZOO, P_IPRED };
struct qpath {
  int kind;
  int term;
  qpath **k;
  int nk;
};

typedef struct qshape qshape;

enum {
  C_CLASS = 1, C_DATATYPE, C_NODEKIND, C_MINCOUNT, C_MAXCOUNT, C_MINEXC, C_MININC, C_MAXEXC, C_MAXINC,
  C_MINLEN, C_MAXLEN, C_PATTERN, C_LANGIN, C_UNIQUELANG, C_EQUALS, C_DISJOINT, C_LT, C_LTE, C_NOT, C_AND,
  C_OR, C_XONE, C_NODE, C_QMIN, C_QMAX, C_CLOSED, C_HASVALUE, C_IN, C_SPARQL, C_CUSTOM
};

typedef struct {
  int comp;
  int term;
  long long n;
  const int *list;
  int nlist;
  qshape **sh;
  int nsh;
  const char *pat, *flags;
  int flag;
  int node;
  const char *query;
  int ask;
  const int *msgs;
  int nmsgs;
  const int *pnames, *pvals;
  int nparams;
  int compiri;
} qcons;

struct qshape {
  int idx;
  int node;
  int prop;
  qpath *path;
  int deactivated;
  int severity;
  const int *msgs;
  int nmsgs;
  const int *tnode, *tclass, *tsubj, *tobj;
  int ntnode, ntclass, ntsubj, ntobj;
  qcons *c;
  int nc;
  qshape **props;
  int nprops;
  int top;
};

struct qshacl_shapes {
  rdfg g;
  qarena a;
  qshape **all;
  int nall, call;
  int sh_violation;
  int rdf_type, rdfs_sub;
  ivec comps;
  int comps_done;
};

QI qshape *shape_get(qshacl_shapes *S, int node, qshacl_err *err);
QI int shapes_build(qshacl_shapes *S, qshacl_err *err);
QI const char *comp_iri(int comp);
QI void path_sparql(sbuf *b, const rdfg *g, const qpath *p);
QI void path_turtle(sbuf *b, const rdfg *g, const qpath *p);
QI int qerr(qshacl_err *e, int status, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

typedef struct {
  qshape *s;
  qcons *c;
} qtmpl;

enum { M_REPORT = 0, M_NONCONF = 1 };

struct spg;

typedef struct {
  const qshacl_shapes *S;
  const rdfg *g;
  const qshacl_check_opts *o;
  struct spg *sp;
  PGconn *db;
  qarena a;
  const char *D;
  sbuf defs;
  int ndefs;
  int nname;
  qtmpl *tm;
  int ntm, ctm;
  char *visiting;
  int sp_ready;
  qshacl_err err;
} qcx;

QI const char *cx_name(qcx *x);
QI const char *cx_cte(qcx *x, const char *sql, int mat);
QI void cx_rcte(qcx *x, const char *name, const char *cols, const char *sql);
QI void cx_const(qcx *x, sbuf *b, int term);
QI int cx_fail(qcx *x, int status, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
QI const char *compile_shape_report(qcx *x, qshape *s);
QI const char *cx_path_sql(qcx *x, const qpath *p, const char *src);
QI const char *sparql_cons_sql(qcx *x, qshape *s, qcons *c, const char *F, const char *V);
QI void cx_log(qcx *x, int level, const char *msg);

#define MK_TERM '\x01'
#define MK_END '\x02'
#define MK_CLASS '\x03'
#define MK_T '\x05'
#define MK_TV '\x06'

#endif
