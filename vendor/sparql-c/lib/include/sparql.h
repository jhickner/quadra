#ifndef SPARQL_H
#define SPARQL_H

#include <stddef.h>

#define SP_VERSION "0.1.0"

enum { SP_OK = 0, SP_ERROR = 1, SP_NOMEM = 7 };

typedef struct {
  void *(*malloc)(size_t n);
  void *(*realloc)(void *p, size_t n);
  void (*free)(void *p);
} sp_alloc;

typedef struct {
  const char *name;
  const char *iri;
  const char *note;
} sp_prefix;

enum { SP_ACCEPT_QUERY = 1, SP_ACCEPT_UPDATE = 2, SP_ACCEPT_ANY = 3 };

typedef struct {
  const char *base;
  const sp_prefix *prefixes;
  int nprefixes;
  const sp_alloc *alloc;
  int accept;
} sp_options;

typedef struct {
  int code;
  int line, col, offset;
  char msg[512];
} sp_error;

enum {
  SP_N_IRI = 1,
  SP_N_LIT,
  SP_N_VAR,
  SP_N_BNODE,
  SP_N_UNDEF,
  SP_N_LIST,
  SP_N_PATH_SEQ,
  SP_N_PATH_ALT,
  SP_N_PATH_INV,
  SP_N_PATH_ZOM,
  SP_N_PATH_OOM,
  SP_N_PATH_ZOO,
  SP_N_PATH_NPS,
  SP_N_GROUP,
  SP_N_TRIPLE,
  SP_N_OPTIONAL,
  SP_N_MINUS,
  SP_N_UNION,
  SP_N_GRAPH,
  SP_N_SERVICE,
  SP_N_FILTER,
  SP_N_BIND,
  SP_N_VALUES,
  SP_N_SUBSELECT,
  SP_N_OR,
  SP_N_AND,
  SP_N_EQ,
  SP_N_NE,
  SP_N_LT,
  SP_N_GT,
  SP_N_LE,
  SP_N_GE,
  SP_N_IN,
  SP_N_NOTIN,
  SP_N_ADD,
  SP_N_SUB,
  SP_N_MUL,
  SP_N_DIV,
  SP_N_NOT,
  SP_N_NEG,
  SP_N_POS,
  SP_N_CALL,
  SP_N_FUNC,
  SP_N_AGG,
  SP_N_EXISTS,
  SP_N_NOTEXISTS,
  SP_N_AS,
  SP_N_ASC,
  SP_N_DESC,
  SP_N_QUADS,
  SP_A_BGP = 100,
  SP_A_PATH,
  SP_A_JOIN,
  SP_A_LEFTJOIN,
  SP_A_FILTER,
  SP_A_UNION,
  SP_A_GRAPH,
  SP_A_EXTEND,
  SP_A_MINUS,
  SP_A_TABLE,
  SP_A_SERVICE,
  SP_A_GROUP,
  SP_A_ORDER,
  SP_A_PROJECT,
  SP_A_DISTINCT,
  SP_A_REDUCED,
  SP_A_SLICE
};

enum {
  SP_F_STR = 1, SP_F_LANG, SP_F_LANGMATCHES, SP_F_DATATYPE, SP_F_BOUND, SP_F_IRI, SP_F_URI,
  SP_F_BNODE, SP_F_RAND, SP_F_ABS, SP_F_CEIL, SP_F_FLOOR, SP_F_ROUND, SP_F_CONCAT, SP_F_STRLEN,
  SP_F_UCASE, SP_F_LCASE, SP_F_ENCODE_FOR_URI, SP_F_CONTAINS, SP_F_STRSTARTS, SP_F_STRENDS,
  SP_F_STRBEFORE, SP_F_STRAFTER, SP_F_YEAR, SP_F_MONTH, SP_F_DAY, SP_F_HOURS, SP_F_MINUTES,
  SP_F_SECONDS, SP_F_TIMEZONE, SP_F_TZ, SP_F_NOW, SP_F_UUID, SP_F_STRUUID, SP_F_MD5, SP_F_SHA1,
  SP_F_SHA256, SP_F_SHA384, SP_F_SHA512, SP_F_COALESCE, SP_F_IF, SP_F_STRLANG, SP_F_STRDT,
  SP_F_SAMETERM, SP_F_ISIRI, SP_F_ISURI, SP_F_ISBLANK, SP_F_ISLITERAL, SP_F_ISNUMERIC, SP_F_REGEX,
  SP_F_SUBSTR, SP_F_REPLACE
};

enum { SP_AGG_COUNT = 1, SP_AGG_SUM, SP_AGG_MIN, SP_AGG_MAX, SP_AGG_AVG, SP_AGG_SAMPLE, SP_AGG_GROUP_CONCAT };

enum { SP_Q_SELECT = 1, SP_Q_CONSTRUCT, SP_Q_DESCRIBE, SP_Q_ASK };

enum { SP_NF_DISTINCT = 1, SP_NF_SILENT = 2, SP_NF_GENERATED = 4, SP_NF_STAR = 8, SP_NF_HIDDEN = 16 };

typedef struct sp_node sp_node;
typedef struct sp_query sp_query;

struct sp_node {
  int type;
  int op;
  int flags;
  int line, col;
  char *s;
  int sn;
  char *dt;
  char *lang;
  sp_query *sub;
  sp_node **kids;
  int nkids;
  long long offset;
  long long limit;
};

struct sp_query {
  int form;
  int distinct;
  int star;
  sp_node *proj;
  sp_node *construct;
  sp_node *describe;
  sp_node *from;
  sp_node *from_named;
  sp_node *where;
  sp_node *group_by;
  sp_node *having;
  sp_node *order_by;
  long long limit;
  long long offset;
  sp_node *values;
  sp_node *prefixes;
  char *base;
  void *arena;
  sp_node *algebra;
};

enum {
  SP_U_LOAD = 1,
  SP_U_CLEAR,
  SP_U_DROP,
  SP_U_CREATE,
  SP_U_ADD,
  SP_U_MOVE,
  SP_U_COPY,
  SP_U_INSERT_DATA,
  SP_U_DELETE_DATA,
  SP_U_DELETE_WHERE,
  SP_U_MODIFY
};

enum { SP_G_NONE = 0, SP_G_DEFAULT, SP_G_NAMED, SP_G_ALL, SP_G_IRI };

typedef struct {
  int kind;
  char *iri;
} sp_graphref;

typedef struct {
  int kind;
  int silent;
  int line, col;
  char *iri;
  sp_graphref target;
  sp_graphref source;
  char *with;
  sp_node *del;
  sp_node *ins;
  sp_node *using_default;
  sp_node *using_named;
  sp_node *where;
  sp_node *algebra;
  char *base;
} sp_op;

enum { SP_REQ_QUERY = 1, SP_REQ_UPDATE };

typedef struct {
  int kind;
  sp_query *query;
  sp_op *ops;
  int nops;
  void *arena;
} sp_request;

int sp_parse(const char *text, int len, const sp_options *opt, sp_request **out, sp_error *err);
void sp_request_free(sp_request *r);

int sp_parse_query(const char *text, int len, const sp_options *opt, sp_query **out, sp_error *err);
void sp_query_free(sp_query *q);

const char *sp_node_name(int type);
const char *sp_func_name(int op);
const char *sp_agg_name(int op);
const char *sp_op_name(int kind);

typedef int (*sp_visit_fn)(const sp_node *n, const sp_node *parent, int depth, void *ctx);
int sp_walk(const sp_node *n, sp_visit_fn pre, sp_visit_fn post, void *ctx);

char *sp_sse(const sp_node *n, const sp_alloc *a);
char *sp_request_sse(const sp_request *r, int algebra, const sp_alloc *a);
void sp_free(void *p, const sp_alloc *a);

int sp_vars(const sp_node *alg, const char ***names, int **maybe, int *n, const sp_alloc *a);

#endif
