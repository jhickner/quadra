#ifndef QUADRA_SHACL_H
#define QUADRA_SHACL_H

#include <stddef.h>

#include <libpq-fe.h>

#define QSHACL_VERSION "0.1.0"

typedef struct {
  int status;
  char msg[512];
} qshacl_err;

typedef void *(*qshacl_alloc_fn)(void *arena, size_t n);
typedef void (*qshacl_log_fn)(void *ctx, int level, const char *msg);

enum { QSHACL_LOG_ERROR = 0, QSHACL_LOG_WARN, QSHACL_LOG_INFO, QSHACL_LOG_DEBUG };

typedef struct {
  const char *s, *p, *o;
} qshacl_triple;

typedef struct {
  const char *turtle;
  const char *path;
  const qshacl_triple *triples;
  int ntriples;
  const char *base;
  qshacl_log_fn log;
  void *log_ctx;
} qshacl_shapes_opts;

typedef struct qshacl_shapes qshacl_shapes;

int qshacl_shapes_compile(const qshacl_shapes_opts *o, qshacl_shapes **out, qshacl_err *err);
int qshacl_shapes_count(const qshacl_shapes *s);
void qshacl_shapes_free(qshacl_shapes *s);

typedef struct {
  const char *focus_sql;
  int focus_neighbors;
  const char *const *graphs;
  int ngraphs;
  long long as_of;
  const char *shapes_graph;
  long long limit;
  qshacl_log_fn log;
  void *log_ctx;
} qshacl_check_opts;

void qshacl_check_opts_init(qshacl_check_opts *o);

typedef struct {
  const char *focus;
  const char *path;
  const char *path_ttl;
  const char *value;
  const char *shape;
  const char *component;
  const char *severity;
  const char *constraint;
  const char *const *messages;
  int nmessages;
} qshacl_result;

typedef struct {
  int conforms;
  int truncated;
  int n;
  const qshacl_result *results;
} qshacl_report;

int qshacl_check(const qshacl_shapes *s, PGconn *db, const qshacl_check_opts *o, qshacl_alloc_fn alloc, void *arena,
                 qshacl_report **out, qshacl_err *err);
char *qshacl_report_json(const qshacl_report *r, qshacl_alloc_fn alloc, void *arena);
char *qshacl_report_turtle(const qshacl_report *r, qshacl_alloc_fn alloc, void *arena);

#endif
