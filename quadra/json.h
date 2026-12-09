#ifndef QUADRA_JSON_H
#define QUADRA_JSON_H

#include "base.h"

enum { QJ_NULL, QJ_BOOL, QJ_INT, QJ_NUM, QJ_STR, QJ_ARR, QJ_OBJ };

struct qj {
  int t;
  int n, cap;
  union {
    int b;
    long long i;
    double d;
    struct {
      const char *s;
      size_t len;
    } str;
    qj **v;
  };
  const char **k;
  quadra_arena *a;
  int *hx;
  int hcap;
};

qj *qj_null(quadra_arena *a);
qj *qj_bool(quadra_arena *a, int b);
qj *qj_int(quadra_arena *a, long long i);
qj *qj_num(quadra_arena *a, double d);
qj *qj_str(quadra_arena *a, const char *s);
qj *qj_strn(quadra_arena *a, const char *s, size_t n);
qj *qj_strf(quadra_arena *a, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
qj *qj_sorn(quadra_arena *a, const char *s);
qj *qj_arr(quadra_arena *a);
qj *qj_obj(quadra_arena *a);

qj *qj_set(qj *o, const char *k, qj *v);
qj *qj_del(qj *o, const char *k);
qj *qj_get(const qj *o, const char *k);
qj *qj_path(const qj *o, const char *dotted);
const char *qj_gs(const qj *o, const char *k);
long long qj_gi(const qj *o, const char *k, long long def);
int qj_gb(const qj *o, const char *k);
qj *qj_push(qj *a, qj *v);
qj *qj_at(const qj *a, int i);
int qj_len(const qj *a);
int qj_truthy(const qj *v);
int qj_is(const qj *v, int t);
const char *qj_s(const qj *v);
long long qj_i(const qj *v);
double qj_d(const qj *v);
int qj_eq(const qj *a, const qj *b);
int qj_has_str(const qj *arr, const char *s);
qj *qj_copy(quadra_arena *a, const qj *v);
qj *qj_merge(qj *dst, const qj *src);
const char *qj_key(const qj *o, int i);
void qj_sort(qj *arr, int (*cmp)(const void *, const void *));
int qj_cmp_str(const void *a, const void *b);
qj *qj_slice(quadra_arena *a, const qj *arr, int from, int to);

qj *qj_parse(quadra_arena *a, const char *s, size_t n, quadra_err *e);
void qj_emit(quadra_buf *b, const qj *v);
void qj_emit_str(quadra_buf *b, const char *s, size_t n);
char *qj_text(quadra_arena *a, const qj *v);
char *qj_num_text(char *buf, double d);

#define QJ_EACH(i, x, arr)                                                          \
  for (qj *qj_each_##i = (qj *)(arr), *qj_once_##i = (qj *)1; qj_once_##i; qj_once_##i = 0) \
    for (int i = 0; qj_each_##i && i < qj_each_##i->n && (((x) = qj_each_##i->v[i]), 1); i++)

#endif
